#include "public.hpp"

namespace osea {
Json bandTable() {
  Json table = Json::array();
  unsigned n = 0;
  for (auto &b : bands)
    table.push_back({{"band", ++n}, {"name", b.name}, {"grid", b.step},
                     {"compilationScale", b.scale}, {"above", b.floor},
                     {"surface", b.surface}});
  return table;
}
std::string packUrl(Bounds b, const std::string &pack) {
  auto origin = [](double v, char negative, char positive) {
    int n = 15 * int(std::floor(v / 15));
    return std::string(1, n < 0 ? negative : positive) +
           std::to_string(std::abs(n));
  };
  return "https://github.com/bareboat-necessities/osm-chart-tiles/releases/"
         "download/tiles-europe-v3-" +
         origin(b[1], 's', 'n') + "-" + origin(b[0], 'w', 'e') + "/" + pack;
}
Tile tileIdentity(const std::string &id) {
  require(id.size() >= 11 && id.starts_with("b") && id[1] >= '1' &&
              id[1] <= '6' && id[2] == '_' && id.ends_with(".osea"),
          "invalid chart id");
  Tile t;
  t.id = id;
  t.band = id[1] - '0';
  auto step = bands[t.band - 1].step;
  const char *p = id.data() + 3, *end = id.data() + id.size() - 5;
  for (unsigned i = 0; i < 2; ++i) {
    int32_t n = 0;
    auto r = std::from_chars(p, end, n);
    require(r.ec == std::errc{} && std::string(p, r.ptr) == std::to_string(n) &&
                n % int(step * 1e7) == 0 &&
                (i ? r.ptr == end : r.ptr < end && *r.ptr == '_'),
            "invalid band grid coordinate");
    t.bounds[i] = n / 1e7;
    t.bounds[i + 2] = t.bounds[i] + step;
    if (!i) p = r.ptr + 1;
  }
  require(valid(t.bounds), "invalid chart bounds");
  t.display = t.bounds;
  return t;
}
Catalog Catalog::open(const std::filesystem::path &path, Limits limits) {
  require(std::filesystem::file_size(path) <= limits.catalogBytes,
          "catalog limit");
  std::ifstream f(path);
  require(f.good(), "cannot read catalog");
  auto j = Json::parse(f, [](int depth, Json::parse_event_t, Json &) {
    require(depth <= 40, "catalog too deep");
    return true;
  });
  require(j.at("format") == 3 && j.at("schema") == 3 &&
              j.at("bands") == bandTable() && j.at("tiles").is_array() &&
              j.at("assets").is_object(), "unsupported scale catalog");
  Catalog c;
  std::set<std::string> ids;
  std::map<std::string, uint64_t> used;
  auto digest = [](const std::string &s) {
    return s.size() == 64 &&
           s.find_first_not_of("0123456789abcdef") == std::string::npos;
  };
  for (auto &row : j.at("tiles")) {
    auto t = tileIdentity(row.at("id"));
    const auto name = row.at("pack").get<std::string>();
    auto &a = j.at("assets").at(name);
    auto length = a.at("bytes").get<uint64_t>();
    require(name.size() == 69 && name.ends_with(".pack") &&
                digest(name.substr(0,64)) && a.at("sha256") == name.substr(0,64) &&
                length <= (128ull << 20) && a.at("band") == t.band &&
                a.at("url") == packUrl(t.bounds, name), "invalid chart pack");
    t.file = path.parent_path() / name;
    t.offset = row.at("offset").get<uint64_t>();
    t.length = row.at("length").get<uint64_t>();
    require(row.at("features").is_number_unsigned(), "missing feature count");
    t.featureCount = row.at("features").get<uint64_t>();
    t.sha256 = row.at("sha256");
    t.display = row.at("display").get<Bounds>();
    require(ids.insert(t.id).second && digest(t.sha256) && valid(t.display) &&
                t.display[0] <= t.bounds[0] && t.display[1] <= t.bounds[1] &&
                t.display[2] >= t.bounds[2] && t.display[3] >= t.bounds[3],
            "invalid chart identity");
    auto &end = used[name];
    require(t.offset == end && t.length >= 64 && t.length <= limits.tileBytes &&
                t.length <= length - end, "bad chart interval");
    end += t.length;
    c.tiles.push_back(std::move(t));
  }
  require(!used.empty() && used.size() == j.at("assets").size(),
          "missing or unused packs");
  for (auto &[key, end] : used)
    require(j.at("assets").at(key).at("bytes") == end, "unused pack bytes");
  j.erase("tiles");
  c.metadata = std::move(j);
  return c;
}
std::vector<Tile> Catalog::query(Bounds b, unsigned scale, bool display) const {
  require(valid(b), "invalid query");
  std::vector<Tile> hits;
  auto band = bandForScale(scale);
  for (const auto &t : tiles)
    if (t.band == band && intersects(b, display ? t.display : t.bounds))
      hits.push_back(t);
  return hits;
}
Stats read(const Tile &t, const Query &q, Visitor visit, Limits limits,
           std::stop_token cancel) {
  require(t.band && t.band <= bands.size() &&
              (!q.scale || t.band == bandForScale(q.scale)), "invalid band");
  return readFrames(decodePublic, 3, 1, 0, t, q, visit, limits, cancel);
}
void verify(const Tile &t, Limits l, std::stop_token stop) {
  poll(stop);
  Input in(t, l);
  if (!t.sha256.empty())
    require(sha(in.get(0, in.size)) == t.sha256, "tile digest mismatch");
  read(t, {}, [](Feature &&) {}, l, stop);
}
} // namespace osea
