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
         "download/tiles-europe-v4-" +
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
  require(j.at("format") == 4 && j.at("schema") == 4 &&
              j.at("bands") == bandTable() && j.at("tiles").is_array() &&
              j.at("assets").is_object(),
          "unsupported scale catalog");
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
    require(a.at("bytes").is_number_unsigned() &&
                a.at("band").is_number_unsigned() &&
                row.at("length").is_number_unsigned() &&
                row.at("offset").is_number_unsigned(),
            "invalid pack numbers");
    auto length = a.at("bytes").get<uint64_t>();
    require(name.size() == 69 && name.ends_with(".pack") &&
                digest(name.substr(0,64)) && a.at("sha256") == name.substr(0,64) &&
                length <= (128ull << 20) && a.at("band") == t.band &&
                a.at("url") == packUrl(t.bounds, name), "invalid chart pack");
    t.file = path.parent_path() / name;
    t.offset = row.at("offset").get<uint64_t>();
    t.length = row.at("length").get<uint64_t>();
    const auto &counts = row.at("features");
    require(counts.is_array() && std::is_sorted(counts.begin(), counts.end()) &&
                (t.band <= 3 ? counts.size() == 1
                             : t.band == 4 &&
                                   (counts.size() == 2 || counts.size() == 3)),
            "invalid chart views");
    t.sha256 = row.at("sha256");
    require(row.at("display").is_array() && row.at("display").size() == 4,
            "invalid chart display");
    t.display = row.at("display").get<Bounds>();
    require(ids.insert(t.id).second && digest(t.sha256) && valid(t.display) &&
                t.display[0] <= t.bounds[0] && t.display[1] <= t.bounds[1] &&
                t.display[2] >= t.bounds[2] && t.display[3] >= t.bounds[3],
            "invalid chart identity");
    auto &end = used[name];
    require(t.offset == end && t.length >= 64 && t.length <= limits.tileBytes &&
                t.length <= length - end, "bad chart interval");
    end += t.length;
    auto base = t.band;
    t.viewMask = base < 4 ? bandBit(base)
                          : detailViews | (counts.size() == 3 ? bandBit(6) : 0);
    for (const auto &n : counts) {
      require(n.is_number_unsigned() &&
                  n.get<uint64_t>() <= uint64_t(limits.maxBlocks) * 64,
              "invalid feature count");
      t.featureCount = n.get<uint64_t>();
      t.id[1] = char('0' + t.band);
      c.tiles.push_back(t);
      ++t.band;
    }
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
    if (selects(t.band, t.viewMask, band) &&
        intersects(b, display ? t.display : t.bounds))
      hits.push_back(t);
  return hits;
}
namespace {
Stats readFrames(const Tile &t, const Query &q, const Visitor &visit, Limits limits,
                 std::stop_token cancel, bool verifySlice) {
  poll(cancel);
  require(t.band && t.band <= 6 && valid(q.bounds), "invalid chart query");
  Input in(t, limits);
  if (verifySlice && !t.sha256.empty())
    require(sha(in.get(0, in.size)) == t.sha256, "tile digest mismatch");
  auto header = in.get(0, 28);
  auto views = le(header.data() + 6, 2), selected = bandBit(t.band);
  require(le(header.data()) == 0x4145534f && le(header.data() + 4, 2) == 4 &&
              (views == selected || views == detailViews ||
               views == (detailViews | bandBit(6))) &&
              (views & selected) && (!t.viewMask || t.viewMask == views) &&
              (!q.scale || selects(t.band, views, bandForScale(q.scale))),
          "invalid OSEA 4 view");
  auto box = bbox(header.data() + 8);
  require(box == t.bounds, "catalog tile mismatch");
  auto count = le(header.data() + 24);
  require(count && count <= limits.maxBlocks, "block count exceeds bounds");
  auto directory = in.get(28, 48ull * count);
  uint64_t next = 28 + directory.size(), thematic = 0;
  Stats stats;
  std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> ctx(ZSTD_createDCtx(),
                                                           ZSTD_freeDCtx);
  require(ctx && !ZSTD_isError(ZSTD_DCtx_setParameter(
                     ctx.get(), ZSTD_d_windowLogMax, limits.windowLog)),
          "invalid decoder limits");
  for (unsigned i = 0; i < count; ++i) {
    poll(cancel);
    auto p = directory.data() + 48ull * i;
    unsigned kind = p[0], mask = p[1], n = le(p + 2, 2), scale = le(p + 4),
             local = le(p + 44);
    auto bounds = bbox(p + 8);
    unsigned offset = le(p + 24), length = le(p + 28), raw = le(p + 32),
             core = le(p + 36), decoded = le(p + 40);
    require(mask && mask == blockViews(views, scale) && n &&
                (i == 0
                     ? kind == 0 && mask == views && !scale && !local && n <= 2
                     : kind == 1 && scale && local && local <= scale &&
                           (t.band >= 4 || local == scale) && n <= 64),
            "bad view directory");
    require(offset == next && core && core < length && decoded &&
                decoded < raw && length <= limits.blockBytes &&
                raw <= (kind ? limits.blockBytes : limits.surfaceBytes) &&
                next + length <= in.size,
            "invalid frame extent");
    next += length;
    // Counts describe the requested view. Cache admission must also check
    // both streams of blocks only used at finer scales.
    if (!(mask & selected) && !verifySlice)
      continue;
    if (kind && (mask & selected))
      thematic += n;
    scale = (mask & selected) ? viewScale(t.band, scale, local) : local;
    if (!intersects(bounds, q.bounds) ||
        (kind ? !q.features || q.scale > scale : !q.surfaces))
      continue;
    auto charge = q.inspection ? raw : decoded;
    require(charge <= limits.totalBytes - stats.decoded,
            "decompression budget exceeded");
    auto bytes = inflate(in, ctx.get(), offset, core, decoded, cancel);
    std::vector<Feature> features(n);
    // Verification checks the mask but keeps every original vertex for
    // featureBounds, including vertices hidden by the Approach projection.
    auto remaining = decodePublic(bytes, features, kind, scale, cancel, limits,
                                  !verifySlice && t.band == 4);
    if (q.inspection) {
      auto extra = inflate(in, ctx.get(), uint64_t(offset) + core,
                           length - core, raw - decoded, cancel);
      decodeInspection(extra, features, cancel, remaining);
      if (scale != local)
        for (auto &f : features)
          f.visibilityReason += " passage visibility";
    }
    ++stats.blocks;
    stats.compressed += q.inspection ? length : core;
    stats.decoded += charge;
    for (auto &f : features) {
      if (!q.id.empty() && q.id != f.id)
        continue;
      require(!f.geometry.empty(), "empty geometry");
      if (!intersects(featureBounds(f, box), q.bounds))
        continue;
      ++stats.features;
      visit(std::move(f));
    }
  }
  require(next == in.size, "inconsistent tile length");
  require(!t.featureCount || *t.featureCount == thematic,
          "chart feature count mismatch");
  return stats;
}
} // namespace
Stats read(const Tile &t, const Query &q, Visitor visit, Limits limits,
           std::stop_token cancel) {
  return readFrames(t, q, visit, limits, cancel, false);
}
void verify(const Tile &t, Limits l, std::stop_token stop) {
  readFrames(t, {}, [](Feature &&) {}, l, stop, true);
}
} // namespace osea
