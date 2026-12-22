#include "public.hpp"
#include <osea/hydro.hpp>

namespace osea {
namespace {
constexpr uint64_t modeledDepthLimit = 4ull << 20;
struct DepthRule {
  std::string_view id, datum;
  unsigned bands;
  std::string_view region{}, sha{};
};
const DepthRule& depthRule(std::string_view id) {
  static constexpr DepthRule rules[]{
    {"RWS","",8},
    {"PANGAEA.972152","MSL",8},
    {"PANGAEA.972153","MSL",8},
    {"PANGAEA.898407","Normal Null, EGG97, geoid separation 40.17 m",8},
    // BEGIN generated bathymetry rules
    {"nied-nankaiTrough-2020","GtTM native (unspecified)",4,"japan","ef67ea90fcf8baea2a098db81e37515f75fcaea9c054c65e2a89b723fd1b72e3"},
    {"nied-eastJapan-2020","GtTM native (unspecified)",4,"japan","c7fc32f52d002eac159be5495cd54c2d0d835916dd591612a7bbb0579a7c8b25"},
    {"nied-japanSea-2020","GtTM native (unspecified)",4,"japan","7b06e3523a7c620e3ff89de344c83f7b4ee92df28542e55dcbbebb4578cfa3b9"},
    {"ga-perth-2026","MSL",12,"australia","a8d2b62d9d530042c00d7520e09e57defe6109d00300fa34cf6dbcc40843aeb9"},
    {"ga-australia-2026","MSL",6,"australia","4f1409ce9edcd451a850611791c300eeb383d905ce48fa1823a9b8ca5e6ddec6"},
    {"gebco-2026-japan","MSL",7,"japan","0806f3c91426fc9f8cf4ae73bd64511f02f4964c494aa3160a8101ff99e4cc8a"},
    {"gebco-2026-australia","MSL",7,"australia","145618156590f79021fb179084c5f03a958cf09ee3e5843dc30977ea87b8e7d2"},
    // END generated bathymetry rules
  };
  for(const auto& rule:rules) if(rule.id==id) return rule;
  throw std::runtime_error("unknown hydrographic source");
}
}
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
  // Catalogs own disjoint 15-degree pack squares at every scale.
  const std::string region =
      b[0] >= 90 && b[0] < 180 && b[1] >= -60 && b[1] < 0 ? "australia" :
      b[0] >= 120 && b[0] < 165 && b[1] >= 15 && b[1] < 60 ? "japan" :
      "europe";
  return "https://github.com/bareboat-necessities/osm-chart-tiles/releases/"
         "download/tiles-" + region + "-v6-" +
         origin(b[1], 's', 'n') + "-" + origin(b[0], 'w', 'e') + "/" + pack;
}
Tile tileIdentity(const std::string &id) {
  require(id.size() >= 11 && id.starts_with("b") && id[1] >= '1' &&
              id[1] <= '5' && id[2] == '_' && id.ends_with(".osea"),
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
  require(j.at("format") == 6 && j.at("schema") == 6 &&
              j.at("coveragePolicy") == 3 && j.at("bands") == bandTable() &&
              j.at("tiles").is_array() && j.at("assets").is_object(),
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
    if (row.contains("depth")) {
      const auto &depth = row.at("depth");
      t.depthSha256 = depth.at("sha256").get<std::string>();
      require(digest(t.depthSha256) &&
                  depth.at("bytes").is_number_unsigned(),
              "invalid depth reference");
      t.depthBytes = depth.at("bytes").get<uint64_t>();
      require(t.depthBytes > 0 && t.depthBytes <= (128ull << 20),
              "invalid depth size");
      Json origins;
      if (depth.contains("sources")) {
        origins=depth.at("sources");
        require(origins.is_object() && origins.size()>=2 && origins.size()<=16 &&
                !depth.contains("source") && !depth.contains("datum"),"ambiguous depth sources");
      } else {
        origins[depth.at("source").get<std::string>()]=depth.at("datum");
      }
      for (const auto &[id,value]:origins.items()) {
        auto datum=value.get<std::string>();
        const auto &rule=depthRule(id);
        require((rule.bands & bandBit(t.band)) && !datum.empty() && datum.size()<=48 &&
                (rule.datum.empty() || datum==rule.datum),"invalid depth source band or datum");
        if (!rule.region.empty()) {
          require(t.depthBytes <= modeledDepthLimit, "modeled depth size limit");
          const auto &meta=j.at("hydrography").at(id);
          require(a.at("url").get<std::string>().find("/tiles-"+std::string(rule.region)+"-v6-")!=std::string::npos &&
                  meta.at("dataset")==id && meta.at("datum")==datum &&
                  meta.at("sha256")==std::string(rule.sha) && meta.at("navigationSuitable")==false &&
                  meta.at("kind")=="modeled" && meta.at("units")=="m" &&
                  digest(meta.at("processingSha256").get<std::string>()),"invalid modeled depth metadata");
        } else require(origins.size()==1,"private sources cannot be mixed");
        if(!t.depthSource.empty()) t.depthSource+=",";
        t.depthSource+=id;
        if(t.depthDatum.empty()) t.depthDatum=datum;
        else if(t.depthDatum!=datum) t.depthDatum="mixed";
      }
    }
    const auto &counts = row.at("features");
    require(counts.is_array() && std::is_sorted(counts.begin(), counts.end()) &&
                (t.band <= 3 ? counts.size() == 1
                             : t.band == 4 && counts.size() == 2),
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
    t.viewMask = base < 4 ? bandBit(base) : detailViews;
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
  c.rebuildIndex();
  return c;
}
void Catalog::rebuildIndex() {
  // Build one balanced bounding-volume hierarchy per requested band for
  // nominal and display extents. Unlike a bin-per-cell display index this
  // uses O(n) memory even if a sector light spans hundreds of grid cells.
  indexedSize_ = 0;
  spatial_ = {};
  for (unsigned display = 0; display < 2; ++display) {
    auto extent = [&](size_t i) -> const Bounds & {
      return display ? tiles[i].display : tiles[i].bounds;
    };
    for (size_t i = 0; i < tiles.size(); ++i) {
      const auto &tile = tiles[i];
      require(tile.band >= 1 && tile.band <= bands.size() && valid(extent(i)),
              "invalid indexed tile");
      spatial_[display][tile.band - 1].order.push_back(i);
    }
    for (auto &index : spatial_[display]) {
      auto &order = index.order;
      auto &nodes = index.nodes;
      auto build = [&](auto &self, size_t begin, size_t end) -> void {
        auto box = extent(order[begin]);
        for (size_t i = begin + 1; i < end; ++i) {
          const auto &b = extent(order[i]);
          for (int axis = 0; axis < 2; ++axis) {
            box[axis] = std::min(box[axis], b[axis]);
            box[axis + 2] = std::max(box[axis + 2], b[axis + 2]);
          }
        }
        size_t node = nodes.size();
        nodes.push_back({box, begin, end, 0});
        if (end - begin <= 8) return;
        int axis = (box[3] - box[1] > box[2] - box[0]) ? 1 : 0;
        size_t middle = begin + (end - begin) / 2;
        std::nth_element(order.begin() + begin, order.begin() + middle,
                         order.begin() + end, [&](size_t a, size_t b) {
          const auto &x = extent(a), &y = extent(b);
          return x[axis] + x[axis + 2] < y[axis] + y[axis + 2];
        });
        self(self, begin, middle);
        nodes[node].right = nodes.size();
        self(self, middle, end);
      };
      if (!order.empty()) build(build, 0, order.size());
    }
  }
  indexedSize_ = tiles.size();
}
std::vector<Tile> Catalog::query(Bounds b, unsigned scale, bool display) const {
  require(valid(b), "invalid query");
  std::vector<Tile> hits;
  auto band = bandForScale(scale);
  if (indexedSize_ != tiles.size()) {
    // Preserve caller-constructed catalogs without an explicit rebuild.
    for (const auto &t : tiles)
      if (t.band == band &&
          intersects(b, display ? t.display : t.bounds))
        hits.push_back(t);
    return hits;
  }
  const auto &index = spatial_[display][band - 1];
  std::vector<size_t> selected;
  auto visit = [&](auto &self, size_t n) -> void {
    const auto &node = index.nodes[n];
    if (!intersects(b, node.bounds)) return;
    if (node.right) {
      self(self, n + 1);
      self(self, node.right);
    } else {
      for (size_t j = node.begin; j < node.end; ++j) {
        size_t i = index.order[j];
        if (intersects(b, display ? tiles[i].display : tiles[i].bounds))
          selected.push_back(i);
      }
    }
  };
  if (!index.nodes.empty()) visit(visit, 0);
  // Preserve the original catalog ordering (including boundary-touching tiles).
  std::sort(selected.begin(), selected.end());
  hits.reserve(selected.size());
  for (auto i : selected) hits.push_back(tiles[i]);
  return hits;
}
void verifyModeledDepth(const Tile &tile, const std::filesystem::path &path,
                        const Json &hydrography, std::stop_token stop) {
  auto first = tile.depthSource.substr(0, tile.depthSource.find(','));
  if (depthRule(first).region.empty()) return;
  Tile file;
  file.file = path;
  Limits limits;
  limits.tileBytes = modeledDepthLimit;
  Input input(file, limits);
  require(input.size == tile.depthBytes, "depth length mismatch");
  const auto data = input.get(0, input.size);
  require(sha(data) == tile.depthSha256, "depth digest mismatch");
  hydro::Cursor cursor{data};
  std::string sources, prior;
  while (cursor.pos < data.size()) {
    poll(stop);
    auto n = cursor.number(34u << 20);
    require(n <= data.size() - cursor.pos, "short depth block");
    auto begin = data.begin() + cursor.pos;
    auto block = hydro::decode(Bytes(begin, begin + n));
    cursor.pos += n;
    const auto id = block.source.at("dataset").get<std::string>();
    require(id > prior && block.source == hydrography.at(id) &&
            block.points.empty() && !block.shapes.empty(), "invalid depth attribution");
    if (!sources.empty()) sources += ',';
    sources += id;
    prior = id;
    for (const auto &shape : block.shapes) {
      require(shape.attributes.at("layer") == (shape.polygon ? "DEPARE" : "DEPCNT"),
              "invalid modeled feature");
      for (const auto &path : shape.paths)
        for (auto [x, y] : path)
          require(x / 1e7 >= tile.bounds[0] && x / 1e7 <= tile.bounds[2] &&
                  y / 1e7 >= tile.bounds[1] && y / 1e7 <= tile.bounds[3],
                  "depth geometry outside tile");
    }
  }
  require(sources == tile.depthSource, "depth source list mismatch");
}
void Catalog::verifyModeledDepths(std::stop_token stop) const {
  const Json empty;
  const auto &registry = metadata.contains("hydrography") ? metadata.at("hydrography") : empty;
  for (const auto &tile : tiles) {
    poll(stop);
    if (tile.depthSha256.empty() || tile.band == 5) continue; // shared with approach
    verifyModeledDepth(tile, tile.file.parent_path() / (tile.depthSha256 + ".depth.pack"), registry, stop);
  }
}
namespace {
Stats readFrames(const Tile &t, const Query &q, const Visitor &visit, Limits limits,
                 std::stop_token cancel, bool verifySlice) {
  poll(cancel);
  require(t.band && t.band <= bands.size() && valid(q.bounds), "invalid chart query");
  Input in(t, limits);
  if (verifySlice && !t.sha256.empty())
    require(sha(in.get(0, in.size)) == t.sha256, "tile digest mismatch");
  auto header = in.get(0, 28);
  auto views = le(header.data() + 6, 2), selected = bandBit(t.band);
  const bool shared = views & 256u;
  views &= ~256u;
  std::vector<Point> shore;
  require(le(header.data()) == 0x4145534f && le(header.data() + 4, 2) == 6 &&
              views == (t.band < 4 ? selected : detailViews) &&
              (views & selected) && (!t.viewMask || t.viewMask == views) &&
              (!q.scale || t.band == bandForScale(q.scale)),
          "invalid OSEA 6 view");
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
    bool wanted = intersects(bounds, q.bounds) &&
                  (kind ? q.features && q.scale <= scale : q.surfaces);
    if (!wanted && !(!kind && shared && q.features))
      continue;
    bool inspection = wanted && q.inspection;
    auto charge = inspection ? raw : decoded;
    require(charge <= limits.totalBytes - stats.decoded,
            "decompression budget exceeded");
    auto bytes = inflate(in, ctx.get(), offset, core, decoded, cancel);
    std::vector<Feature> features(n);
    // Verification checks the mask but keeps every original vertex for
    // featureBounds, including vertices hidden by the Approach projection.
    auto remaining =
        decodePublic(bytes, features, kind, scale, cancel, limits,
                     !verifySlice && t.band == 4, shared ? &shore : nullptr);
    if (inspection) {
      auto extra = inflate(in, ctx.get(), uint64_t(offset) + core,
                           length - core, raw - decoded, cancel);
      decodeInspection(extra, features, cancel, remaining);
    }
    ++stats.blocks;
    stats.compressed += inspection ? length : core;
    stats.decoded += charge;
    if (!wanted)
      continue;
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
