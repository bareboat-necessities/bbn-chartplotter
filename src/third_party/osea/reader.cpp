#include "columns.hpp"
#include <osea/hydro.hpp>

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
std::string packSquare(Bounds b) {
  auto origin = [](double v, char negative, char positive) {
    int n = 15 * int(std::floor(v / 15));
    return std::string(1, n < 0 ? negative : positive) +
           std::to_string(std::abs(n));
  };
  // Catalogs own disjoint 15-degree pack squares at every scale.
  return origin(b[1], 's', 'n') + "-" + origin(b[0], 'w', 'e');
}
namespace {
// The southwest corner of a square name, the inverse of packSquare.
Bounds squareBounds(const std::string &name) {
  const auto dash = name.find('-');
  require(dash != name.npos, "invalid release square");
  Bounds b;
  auto part = [&](std::string_view s, char negative, char positive) {
    int n = 0;
    require(s.size() > 1 && (s[0] == negative || s[0] == positive), "invalid release square");
    const auto end = std::from_chars(s.data() + 1, s.data() + s.size(), n);
    require(end.ec == std::errc{} && end.ptr == s.data() + s.size() && n >= 0 && n <= 180, "invalid release square");
    return s[0] == negative ? -n : n;
  };
  b[1] = part(std::string_view(name).substr(0, dash), 's', 'n');
  b[0] = part(std::string_view(name).substr(dash + 1), 'w', 'e');
  b[2] = b[0] + 15;
  b[3] = b[1] + 15;
  require(valid(b) && packSquare(b) == name, "invalid release square");
  return b;
}
} // namespace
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
namespace {
bool isDigest(std::string_view s) {
  return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == s.npos;
}
Json parseCatalog(const std::filesystem::path &path, const Limits &limits) {
  Tile whole;
  whole.file = path;
  Limits file;
  file.tileBytes = limits.catalogBytes;
  Input in(whole, file);
  auto data = in.get(0, in.size);
  if (le(data.data()) == ZSTD_MAGICNUMBER) {
    const auto raw = ZSTD_getFrameContentSize(data.data(), data.size());
    const auto end = ZSTD_findFrameCompressedSize(data.data(), data.size());
    require(raw <= limits.catalogBytes && !ZSTD_isError(end), "catalog limit");
    // Only skippable frames may follow. One of them can hold a signature,
    // see osea/signature.hpp.
    for (uint64_t at = end; at < data.size();) {
      require(data.size() - at >= 8 && (le(&data[at]) & 0xfffffff0u) == ZSTD_MAGIC_SKIPPABLE_START &&
                  le(&data[at + 4]) <= data.size() - at - 8, "trailing catalog data");
      at += 8 + le(&data[at + 4]);
    }
    data = inflate(in, decoder(limits.windowLog, false).get(), 0, unsigned(end), unsigned(raw), {});
  }
  return Json::parse(data, [](int depth, Json::parse_event_t, Json &) {
    require(depth <= 40, "catalog too deep");
    return true;
  });
}
// Interpolated depths of one cell are small. A larger file means a mistake.
constexpr uint64_t modeledDepthLimit = 4u << 20;
// One row may be served from a shared pack or from a file of its own.
void readDepth(Tile &t, const Json &depth, const Json &headers, const Json &assets,
               const std::filesystem::path &dir, bool local) {
  t.depthSha256 = depth.at("sha256").get<std::string>();
  require(isDigest(t.depthSha256) && depth.at("bytes").is_number_unsigned(),
          "invalid depth reference");
  t.depthBytes = depth.at("bytes").get<uint64_t>();
  require(t.depthBytes > 0 && t.depthBytes <= (128ull << 20), "invalid depth size");
  if (depth.contains("pack")) {
    const auto pack = depth.at("pack").get<std::string>();
    const auto &a = assets.at(pack);
    require(a.at("kind") == "depth" && depth.at("offset").is_number_unsigned(), "invalid depth pack");
    t.depthOffset = depth.at("offset").get<uint64_t>();
    const auto size = a.at("bytes").get<uint64_t>();
    require(t.depthOffset <= size && t.depthBytes <= size - t.depthOffset, "bad depth interval");
    t.depthFile = dir / pack;
  } else {
    t.depthFile = dir / (t.depthSha256 + ".depth.pack");
  }
  // A published chart lists its source IDs and takes everything else from
  // their headers. While charts are being prepared, each reference repeats
  // its datum, and a private survey may not have a header at all.
  std::map<std::string, std::string> sources;
  auto datumOf = [&](const std::string &id) { return headers.at(id).at("datum").get<std::string>(); };
  if (!depth.contains("sources")) {
    sources[depth.at("source")] = depth.at("datum");
  } else if (depth.at("sources").is_array()) {
    for (const auto &id : depth.at("sources"))
      require(sources.emplace(id, datumOf(id)).second, "repeated depth source");
  } else {
    sources = depth.at("sources").get<std::map<std::string, std::string>>();
  }
  require(!sources.empty() && sources.size() <= 16, "invalid depth sources");
  bool surveyed = false;
  for (const auto &[id, datum] : sources) {
    if (headers.contains(id)) {
      const auto &header = headers.at(id);
      // The key names the source. Survey headers do not repeat it.
      require(header.value("dataset", id) == id && header.at("units") == "m" && header.at("datum") == datum,
              "invalid depth source");
      surveyed |= header.at("kind") != "modeled";
    } else {
      require(local, "missing depth source header");
      surveyed = true;
    }
    require(!id.empty() && !datum.empty(), "missing depth datum");
    if (!t.depthSource.empty()) t.depthSource += ',';
    t.depthSource += id;
    if (t.depthDatum.empty()) t.depthDatum = datum;
    else if (t.depthDatum != datum) t.depthDatum = "mixed";
  }
  require(!surveyed || sources.size() == 1, "surveys cannot be mixed with models");
  require(surveyed || t.depthBytes <= modeledDepthLimit, "modeled depth is too large");
}
} // namespace
Catalog Catalog::open(const std::filesystem::path &path, Limits limits) {
  auto j = parseCatalog(path, limits);
  require(j.at("format") == 7 && j.at("schema") == 7 &&
              j.at("coveragePolicy") == 3 && j.at("bands") == bandTable() &&
              j.at("tiles").is_array() && j.at("assets").is_object(),
          "unsupported scale catalog");
  Catalog c;
  std::set<std::string> ids;
  std::map<std::string, uint64_t> used;
  const auto &releases = j.at("releases");
  const auto charts = releases.at("charts").get<std::string>(),
             common = releases.at("catalog").get<std::string>();
  require(charts.starts_with("https://") && common.starts_with("https://") && common.ends_with('/'),
          "invalid release address");
  auto &assets = j.at("assets");
  for (auto &[name, a] : assets.items()) {
    const auto kind = a.value("kind", "charts");
    require(name.size() > 65 && name[64] == '.' && isDigest(name.substr(0, 64)) &&
                name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.", 65) == name.npos && a.at("sha256") == name.substr(0, 64) &&
                a.at("bytes").is_number_unsigned() &&
                a.at("bytes").get<uint64_t>() <= (128ull << 20) &&
                a.contains("band") == (kind == "charts") && (kind == "charts" || a.contains("square")),
            "invalid chart pack");
    a["kind"] = kind;
  }
  auto locate = [&](Json &a, const std::string &name, const std::string &square) {
    const auto url = charts + square + "/" + name;
    require(a.value("url", url) == url && a.value("square", square) == square, "invalid pack address");
    a["url"] = url;
    a["square"] = square;
  };
  const auto headers = j.value("hydrography", Json::object());
  const bool local = j.value("localEvaluation", false);
  std::set<std::string> companions;
  for (auto &row : j.at("tiles")) {
    auto t = tileIdentity(row.at("id"));
    const auto name = row.at("pack").get<std::string>();
    auto &a = assets.at(name);
    require(a.at("kind") == "charts" && a.at("band") == t.band && row.at("length").is_number_unsigned(),
            "invalid pack numbers");
    const auto square = packSquare(t.bounds);
    locate(a, name, square);
    const auto length = a.at("bytes").get<uint64_t>();
    // Slices lie back to back in row order, so an offset only repeats
    // what the lengths already say.
    auto &end = used[name];
    t.file = path.parent_path() / name;
    t.offset = end;
    t.length = row.at("length").get<uint64_t>();
    require((!row.contains("offset") || row.at("offset") == end) && t.length >= 64 &&
                t.length <= limits.tileBytes && t.length <= length - end, "bad chart interval");
    end += t.length;
    if (row.contains("depth")) {
      const auto &depth = row.at("depth");
      readDepth(t, depth, headers, assets, path.parent_path(), local);
      if (depth.contains("pack")) {
        const auto pack = depth.at("pack").get<std::string>();
        locate(assets.at(pack), pack, square);
        companions.insert(pack);
      }
    }
    const auto &counts = row.at("features");
    require(counts.is_array() && std::is_sorted(counts.begin(), counts.end()) &&
                (t.band <= 3 ? counts.size() == 1
                             : t.band == 4 && counts.size() == 2),
            "invalid chart views");
    t.sha256 = row.at("sha256");
    if (row.contains("display")) {
      require(row.at("display").is_array() && row.at("display").size() == 4,
              "invalid chart display");
      t.display = row.at("display").get<Bounds>();
    }
    require(ids.insert(t.id).second && isDigest(t.sha256) && validReach(t.display) &&
                t.display[0] <= t.bounds[0] && t.display[1] <= t.bounds[1] &&
                t.display[2] >= t.bounds[2] && t.display[3] >= t.bounds[3],
            "invalid chart identity");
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
  require(!used.empty(), "empty catalog");
  for (auto &[name, a] : assets.items()) {
    const auto kind = a.at("kind").get<std::string>();
    if (kind == "charts") {
      const auto it = used.find(name);
      require(it != used.end() && a.at("bytes") == it->second, "unused pack bytes");
    } else if (kind == "depth") {
      require(companions.contains(name), "unused depth pack");
    } else {
      // Indexes, and kinds this reader does not know yet.
      const auto square = a.at("square").get<std::string>();
      squareBounds(square);
      locate(a, name, square);
    }
  }
  j.erase("tiles");
  c.metadata = std::move(j);
  c.directory_ = path.parent_path();
  c.rebuildIndex();
  return c;
}
std::vector<Asset> Catalog::assets(std::string_view kind, Bounds area) const {
  require(validQuery(area), "invalid query");
  const auto query = windows(area, false);
  std::vector<Asset> result;
  for (const auto &[name, a] : metadata.at("assets").items())
    if (a.at("kind").get_ref<const std::string &>() == kind && reaches(squareBounds(a.at("square")), query))
      result.push_back({directory_ / name, a.at("url"), a.at("sha256"), a.at("bytes")});
  return result;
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
      require(tile.band >= 1 && tile.band <= bands.size() && validReach(extent(i)),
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
  require(validQuery(b), "invalid query");
  std::vector<Tile> hits;
  auto band = bandForScale(scale);
  const auto query = windows(b, display);
  if (indexedSize_ != tiles.size()) {
    // Preserve caller-constructed catalogs without an explicit rebuild.
    for (const auto &t : tiles)
      if (t.band == band && reaches(display ? t.display : t.bounds, query))
        hits.push_back(t);
    return hits;
  }
  const auto &index = spatial_[display][band - 1];
  std::vector<size_t> selected;
  auto visit = [&](auto &self, size_t n) -> void {
    const auto &node = index.nodes[n];
    if (!reaches(node.bounds, query)) return;
    if (node.right) {
      self(self, n + 1);
      self(self, node.right);
    } else {
      for (size_t j = node.begin; j < node.end; ++j) {
        size_t i = index.order[j];
        if (reaches(display ? tiles[i].display : tiles[i].bounds, query))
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
void verifyDepth(const Tile &tile, const Json &hydrography, std::stop_token stop) {
  Tile part;
  part.file = tile.depthFile;
  part.offset = tile.depthOffset;
  part.length = tile.depthBytes;
  Input input(part, {});
  const auto data = input.get(0, input.size);
  require(sha(data) == tile.depthSha256, "depth digest mismatch");
  // Surveys follow their own rules and can hold several blocks per source.
  const auto first = tile.depthSource.substr(0, tile.depthSource.find(','));
  const bool modeled = hydrography.contains(first) && hydrography.at(first).at("kind") == "modeled";
  hydro::Cursor cursor{data};
  std::string sources, prior;
  while (cursor.pos < data.size()) {
    poll(stop);
    auto n = cursor.number(34u << 20);
    require(n <= data.size() - cursor.pos, "short depth block");
    auto begin = data.begin() + cursor.pos;
    auto block = hydro::decode(Bytes(begin, begin + n));
    cursor.pos += n;
    require(modeled || !hydrography.contains(first) || block.source.at("datum") == hydrography.at(first).at("datum"),
            "depth datum differs from its header");
    if (modeled) {
      const auto id = block.source.at("dataset").get<std::string>();
      require(id > prior && block.source == hydrography.at(id) &&
              block.points.empty() && !block.shapes.empty(), "invalid depth attribution");
      if (!sources.empty()) sources += ',';
      sources += id;
      prior = id;
    }
    auto inside = [&](auto x, auto y) {
      return x / 1e7 >= tile.bounds[0] && x / 1e7 <= tile.bounds[2] &&
             y / 1e7 >= tile.bounds[1] && y / 1e7 <= tile.bounds[3];
    };
    for (const auto &shape : block.shapes) {
      require(!modeled || shape.attributes.at("layer") == (shape.polygon ? "DEPARE" : "DEPCNT"),
              "invalid modeled feature");
      for (const auto &path : shape.paths)
        for (auto [x, y] : path)
          require(inside(x, y), "depth geometry outside tile");
    }
    for (auto p : block.points)
      require(inside(p[0], p[1]), "depth geometry outside tile");
  }
  require(!modeled || sources == tile.depthSource, "depth source list mismatch");
}
void Catalog::verifyDepths(std::stop_token stop) const {
  const Json empty;
  const auto &registry = metadata.contains("hydrography") ? metadata.at("hydrography") : empty;
  for (const auto &tile : tiles) {
    poll(stop);
    if (tile.depthSha256.empty() || tile.band == 5) continue; // shared with approach
    verifyDepth(tile, registry, stop);
  }
}
namespace {
struct Entry {
  unsigned count{}, scale{}, local{}, layers{}, coreBytes{}, coreRaw{}, infoBytes{}, infoRaw{};
  std::array<int64_t, 4> bounds{};
};
constexpr uint64_t headerBytes = 36;
std::vector<Entry> readDirectory(Input &in, const Bytes &header, const Limits &limits,
                                 std::stop_token cancel, uint64_t &next) {
  const auto count = le(&header[24]), length = le(&header[28]), raw = le(&header[32]);
  require(count && count <= limits.maxBlocks && raw <= 60ull * count && length <= raw + 64,
          "block count exceeds bounds");
  auto bytes = inflate(in, decoder(limits.windowLog, true).get(), headerBytes, length, raw, cancel);
  next = headerBytes + length;
  Stream s{bytes};
  std::vector<Entry> blocks(count);
  auto each = [&](unsigned Entry::*field, uint64_t limit) {
    for (auto &b : blocks) b.*field = unsigned(s.number(limit));
  };
  each(&Entry::count, 64);
  each(&Entry::scale, UINT32_MAX);
  each(&Entry::local, UINT32_MAX);
  each(&Entry::layers, UINT32_MAX);
  for (int side = 0; side < 4; ++side)
    for (auto &b : blocks) b.bounds[side] = std::bit_cast<int32_t>(le(&header[8 + 4 * side])) + s.delta();
  each(&Entry::coreBytes, limits.blockBytes);
  each(&Entry::coreRaw, limits.surfaceBytes);
  each(&Entry::infoBytes, limits.blockBytes);
  each(&Entry::infoRaw, limits.surfaceBytes);
  require(s.data.empty(), "trailing directory data");
  return blocks;
}
Stats readFrames(const Tile &t, const Query &q, const Visitor &visit, Limits limits,
                 std::stop_token cancel, bool verifySlice) {
  using namespace vocabulary;
  poll(cancel);
  require(t.band && t.band <= bands.size() && validQuery(q.bounds), "invalid chart query");
  Input in(t, limits);
  if (verifySlice && !t.sha256.empty())
    require(sha(in.get(0, in.size)) == t.sha256, "tile digest mismatch");
  auto header = in.get(0, headerBytes);
  auto views = le(header.data() + 6, 2), selected = bandBit(t.band);
  const bool shared = views & 256u;
  views &= ~256u;
  std::vector<Point> shore;
  require(le(header.data()) == 0x4145534f && le(header.data() + 4, 2) == 7 &&
              views == (t.band < 4 ? selected : detailViews) &&
              (views & selected) && (!t.viewMask || t.viewMask == views) &&
              (!q.scale || t.band == bandForScale(q.scale)),
          "invalid OSEA 7 view");
  auto box = bbox(header.data() + 8);
  require(box == t.bounds, "catalog tile mismatch");
  uint64_t next = 0, thematic = 0;
  const auto directory = readDirectory(in, header, limits, cancel, next);
  const auto query = windows(q.bounds, true);
  const auto &spec = bands[t.band - 1];
  const Point origin{std::bit_cast<int32_t>(le(&header[8])), std::bit_cast<int32_t>(le(&header[12]))};
  Stats stats;
  auto ctx = decoder(limits.windowLog, true);
  for (size_t i = 0; i < directory.size(); ++i) {
    poll(cancel);
    const auto &b = directory[i];
    const unsigned kind = i > 0, local = b.scale - b.local;
    const auto mask = blockViews(views, b.scale);
    const Bounds bounds{b.bounds[0] / 1e7, b.bounds[1] / 1e7, b.bounds[2] / 1e7, b.bounds[3] / 1e7};
    require(validReach(bounds) && mask && b.count && b.layers && b.local <= b.scale &&
                (!kind ? !b.scale && b.count <= 2
                       : b.scale && local && (t.band >= 4 || !b.local)),
            "bad view directory");
    const uint64_t length = uint64_t(b.coreBytes) + b.infoBytes, raw = uint64_t(b.coreRaw) + b.infoRaw;
    require(b.coreBytes && b.coreRaw && b.infoBytes && b.infoRaw && length <= limits.blockBytes &&
                raw <= (kind ? limits.blockBytes : limits.surfaceBytes) && next + length <= in.size,
            "invalid frame extent");
    const auto offset = next;
    next += length;
    // Counts describe the requested view. Cache admission must also check
    // both streams of blocks only used at finer scales.
    if (!(mask & selected) && !verifySlice)
      continue;
    if (kind && (mask & selected))
      thematic += b.count;
    const auto scale = (mask & selected) ? viewScale(t.band, b.scale, local) : local;
    bool wanted = reaches(bounds, query) && (b.layers & q.layers) &&
                  (kind ? q.features && q.scale <= scale : q.surfaces);
    if (!wanted && !(!kind && shared && q.features && q.layers))
      continue;
    bool inspection = wanted && q.inspection;
    auto charge = inspection ? raw : b.coreRaw;
    require(charge <= limits.totalBytes - stats.decoded,
            "decompression budget exceeded");
    auto bytes = inflate(in, ctx.get(), offset, b.coreBytes, b.coreRaw, cancel);
    std::vector<Feature> features(b.count);
    // Verification checks the mask but keeps every original vertex for
    // featureBounds, including vertices hidden by the Approach projection.
    const FrameContext context{kind, scale, spec.grid, origin, !verifySlice && t.band == 4,
                               shared || !kind ? &shore : nullptr};
    auto remaining = decodeCore(bytes, features, context, limits, cancel, &stats.unknown);
    if (inspection) {
      auto extra = inflate(in, ctx.get(), offset + b.coreBytes, b.infoBytes, b.infoRaw, cancel);
      decodeInspection(extra, features, cancel, remaining, &stats.unknown);
    }
    ++stats.blocks;
    stats.compressed += inspection ? length : b.coreBytes;
    stats.decoded += charge;
    if (!wanted)
      continue;
    for (auto &f : features) {
      // Without a known class, the block is all that says where a row belongs.
      const auto layer = f.classCode == Class::Literal ? b.layers : layerBit(layerOf(f.classCode));
      if (verifySlice)
        require(b.layers & layer, "unlisted layer");
      if (!(layer & q.layers) || (!q.id.empty() && q.id != f.id))
        continue;
      require(!f.geometry.empty(), "empty geometry");
      if (!reaches(featureBounds(f, box), query))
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
