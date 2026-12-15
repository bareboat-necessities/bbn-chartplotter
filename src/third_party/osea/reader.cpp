#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <fstream>
#include <memory>
#include <numbers>
#include <openssl/evp.h>
#include <osea/reader.hpp>
#include <set>
#include <stdexcept>
#include <zstd.h>
namespace osea {
namespace {
using Bytes = std::vector<uint8_t>;
void require(bool ok, const char *why) {
  if (!ok)
    throw std::runtime_error(why);
}
void poll(std::stop_token t) { require(!t.stop_requested(), "read cancelled"); }
bool valid(Bounds b) {
  return b[0] >= -180 && b[1] >= -90 && b[2] <= 180 && b[3] <= 90 &&
         b[0] <= b[2] && b[1] <= b[3];
}
bool intersects(Bounds a, Bounds b) {
  return a[0] <= b[2] && a[1] <= b[3] && b[0] <= a[2] && b[1] <= a[3];
}
struct Input {
  std::ifstream stream;
  uint64_t base, size;
  Input(const Tile &t, Limits l)
      : stream(t.file, std::ios::binary), base(t.offset), size(t.length) {
    require(stream.good(), "cannot open tile pack");
    auto n = std::filesystem::file_size(t.file);
    require(base <= n, "bad offset");
    if (!size)
      size = n - base;
    require(size >= 28 && size <= n - base && size <= l.tileBytes,
            "tile length exceeds bounds");
  }
  Bytes get(uint64_t off, uint64_t len) {
    require(off <= size && len <= size - off, "truncated tile");
    Bytes b(len);
    stream.seekg(base + off);
    require(bool(stream.read(reinterpret_cast<char *>(b.data()), len)),
            "short read");
    return b;
  }
};
uint32_t le(const uint8_t *p, int n = 4) {
  uint32_t v = 0;
  for (int i = 0; i < n; i++)
    v |= uint32_t(p[i]) << (i * 8);
  return v;
}
Bounds bbox(const uint8_t *p) {
  Bounds b;
  for (int i = 0; i < 4; i++)
    b[i] = std::bit_cast<int32_t>(le(p + 4 * i)) / 1e7;
  require(valid(b), "invalid bounds");
  return b;
}
std::string sha(const Bytes &b) {
  unsigned char out[32];
  unsigned len{};
  require(EVP_Digest(b.data(), b.size(), out, &len, EVP_sha256(), nullptr) ==
                  1 &&
              len == 32,
          "SHA256 failed");
  std::string result;
  for (auto x : out) {
    result += "0123456789abcdef"[x >> 4];
    result += "0123456789abcdef"[x & 15];
  }
  return result;
}
// Limit definite-length CBOR nesting and item count before building the DOM.
struct Cursor {
  const Bytes &b;
  size_t pos = 0, budget = 1000000, extra = 2000000;
  void skip(unsigned depth, bool surface = false) {
    require(depth < 32 && pos < b.size(), "CBOR resource limit");
    unsigned h = b[pos++], kind = h >> 5, ad = h & 31;
    // The land, water and real shore paths repeat the same vertices.
    // Extend only their flat integer arrays, never metadata or containers.
    auto &remaining =
        surface && depth == 5 && kind < 2 && extra ? extra : budget;
    require(remaining != 0, "CBOR resource limit");
    --remaining;
    require(ad < 28 && kind != 6 && kind != 2, "unsupported CBOR");
    uint64_t count = ad;
    if (ad >= 24) {
      unsigned len = 1u << (ad - 24);
      require(len <= b.size() - pos, "short CBOR integer");
      count = 0;
      while (len--)
        count = count * 256 + b[pos++];
    }
    if (kind == 3) {
      require(count <= b.size() - pos, "bad CBOR text");
      pos += count;
    }
    if (kind == 4 || kind == 5) {
      const bool array = surface && kind == 4;
      require(count <= budget + (array && depth == 4 ? extra : 0),
              "CBOR container limit");
      for (uint64_t i = 0; i < count; i++) {
        // [strings, rows] -> row -> geometry (8) or real edges (9) -> path.
        skip(depth + 1, array && (depth != 0 || i == 1) &&
                            (depth != 2 || i == 8 || i == 9));
        if (kind == 5)
          skip(depth + 1);
      }
    }
  }
};
int64_t integer(const Json &v) {
  require(v.is_number_integer(), "integer required");
  if (v.is_number_unsigned())
    require(v.get<uint64_t>() <= UINT32_MAX, "integer too large");
  auto x = v.get<int64_t>();
  require(x >= INT32_MIN && x <= INT32_MAX, "integer overflow");
  return x;
}
Point point(int64_t x, int64_t y) {
  require(x >= -1800000000 && x <= 1800000000 && y >= -900000000 &&
              y <= 900000000,
          "invalid coordinate");
  return {int32_t(x), int32_t(y)};
}
std::vector<Path> parsePaths(const Json &arr, bool edges) {
  require(arr.is_array(), "expected paths");
  std::vector<Path> result;
  bool exterior = false;
  for (auto &p : arr) {
    require(p.is_array() && p.size() >= 3 && p.size() % 2 == 1,
            "malformed path");
    auto k = integer(p.at(0));
    require(k >= 0 && k <= 3 && (!edges || k == 1) && (k != 3 || exterior),
            "bad geometry type");
    exterior = k >= 2;
    Path path{Path::Kind(k), {}};
    int64_t x = 0, y = 0;
    for (size_t i = 1; i < p.size(); i += 2) {
      x += integer(p.at(i));
      y += integer(p.at(i + 1));
      path.points.push_back(point(x, y));
    }
    auto &v = path.points;
    require((k == 0 && v.size() == 1) || (k == 1 && v.size() >= 2) ||
                (k >= 2 && v.size() >= 4 && v.front().lonE7 == v.back().lonE7 &&
                 v.front().latE7 == v.back().latE7),
            "invalid path size or closure");
    result.push_back(std::move(path));
  }
  return result;
}
bool expectedTile(const Tile &t) {
  const auto &b = t.bounds;
  auto w = std::llround(b[0] * 1e7), s = std::llround(b[1] * 1e7);
  return w % 2500000 == 0 && s % 2500000 == 0 && b[0] == w / 1e7 &&
         b[1] == s / 1e7 && b[2] == b[0] + 0.25 && b[3] == b[1] + 0.25 &&
         t.id == std::to_string(w) + "_" + std::to_string(s) + ".osea";
}
Bounds featureBounds(const Feature &f, const Bounds &tile) {
  Bounds b{180, 90, -180, -90};
  for (const auto &path : f.geometry)
    for (auto p : path.points) {
      auto x = p.lonE7 / 1e7, y = p.latE7 / 1e7;
      b[0] = std::min(x, b[0]);
      b[1] = std::min(y, b[1]);
      b[2] = std::max(x, b[2]);
      b[3] = std::max(y, b[3]);
    }
  require(b[0] >= tile[0] && b[1] >= tile[1] && b[2] <= tile[2] &&
              b[3] <= tile[3],
          "geometry exceeds tile");
  if (!f.anchor)
    return b;
  auto x = f.anchor->lonE7 / 1e7, y = f.anchor->latE7 / 1e7;
  if (f.ownsSymbol)
    require(x >= tile[0] && y >= tile[1] && x < tile[2] && y < tile[3],
            "invalid symbol owner");
  double nauticalMiles = 0.12;
  if (f.type.starts_with("Light")) {
    nauticalMiles = 1;
    for (auto &[key, value] : f.source.items()) {
      if (!key.starts_with("seamark:light:") || !key.ends_with(":range"))
        continue;
      auto &str = value.get_ref<const std::string &>();
      double distance = 0;
      auto end = str.data() + str.size();
      auto res = std::from_chars(str.data(), end, distance);
      if (res.ec == std::errc() && res.ptr == end && distance < 1e6)
        nauticalMiles = std::max(nauticalMiles, distance);
    }
  }
  double dy = nauticalMiles / 60.0,
         dx = dy / std::max(0.1, std::cos(y * std::numbers::pi / 180.));
  return {b[0] - dx, b[1] - dy, b[2] + dx, b[3] + dy};
}
unsigned detail(unsigned s) {
  return s >= 10000000  ? 0
         : s >= 1500000 ? 1
         : s >= 350000  ? 2
         : s >= 90000   ? 3
                        : 4;
}
} // namespace
Catalog Catalog::open(const std::filesystem::path &path, Limits limits) {
  require(std::filesystem::file_size(path) <= limits.catalogBytes,
          "catalog limit");
  std::ifstream f(path);
  require(f.good(), "cannot read catalog");
  auto j = Json::parse(f, [](int depth, Json::parse_event_t, Json &) {
    require(depth <= 40, "catalog too deep");
    return true;
  });
  require(j.at("format") == 1 && j.at("schema") == 1 && j.at("extensions") == 1,
          "unsupported catalog");
  require(j.at("grid") == 0.25 && j.at("tiles").is_array(),
          "unsupported catalog grid");
  Catalog c;
  std::set<std::string> ids;
  std::map<std::string, std::vector<std::pair<uint64_t, uint64_t>>> slices;
  for (auto &t : j.at("tiles")) {
    auto name = t.at("pack").get<std::string>();
    require(name.size() == 69 && name.ends_with(".pack") &&
                name.find_first_not_of("0123456789abcdef") == 64,
            "invalid pack name");
    Tile r{path.parent_path() / name,
           t.at("offset").get<uint64_t>(),
           t.at("length").get<uint64_t>(),
           t.at("sha256"),
           t.at("id"),
           t.at("bounds").get<Bounds>(),
           t.at("display").get<Bounds>()};
    require(ids.insert(r.id).second && valid(r.bounds) && valid(r.display) &&
                r.sha256.size() == 64 && expectedTile(r) &&
                r.sha256.find_first_not_of("0123456789abcdef") ==
                    std::string::npos,
            "invalid tile identity");
    require(r.length >= 28 && r.length <= limits.tileBytes &&
                r.offset <= (uint64_t(1) << 31) &&
                r.length <= (uint64_t(1) << 31) - r.offset,
            "bad pack interval");
    slices[name].emplace_back(r.offset, r.length);
    c.tiles.push_back(r);
  }
  for (auto &[key, ranges] : slices) {
    auto &asset = j.at("assets").at(key);
    auto length = asset.at("bytes").get<uint64_t>();
    require(length > 0 && length <= (128ull << 20), "invalid pack length");
    std::sort(ranges.begin(), ranges.end());
    uint64_t end = 0;
    Json gaps = Json::array();
    for (auto [start, size] : ranges) {
      require(start >= end && start + size <= length,
              "overlapping or out-of-bounds pack interval");
      if (start > end)
        gaps.push_back({end, start - end});
      end = start + size;
    }
    if (length > end)
      gaps.push_back({end, length - end});
    require(gaps == asset.value("unused", Json::array()),
            "unaccounted pack bytes");
  }
  j.erase("tiles");
  c.metadata = std::move(j);
  return c;
}
std::vector<Tile> Catalog::query(Bounds b, bool display) const {
  require(valid(b), "invalid query");
  std::vector<Tile> hits;
  for (const auto &t : tiles)
    if (intersects(b, display ? t.display : t.bounds))
      hits.push_back(t);
  return hits;
}
Stats read(const Tile &t, const Query &q, Visitor visit, Limits limits,
           std::stop_token cancel) {
  poll(cancel);
  require(valid(q.bounds) && q.level.value_or(0) < 5, "invalid query");
  Input in(t, limits);
  auto h = in.get(0, 28);
  require(std::equal(h.begin(), h.begin() + 4, "OSEA") && le(&h[4], 2) == 1 &&
              le(&h[6], 2) == 1,
          "unsupported OSEA tile or schema");
  auto tileBox = bbox(&h[8]);
  if (!t.id.empty())
    require(t.bounds == tileBox, "catalog tile mismatch");
  auto n = le(&h[24]);
  require(n >= 5 && n <= limits.maxBlocks, "block count exceeds bounds");
  auto dir = in.get(28, 36ull * n);
  std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> ctx(ZSTD_createDCtx(),
                                                           ZSTD_freeDCtx);
  require(ctx && !ZSTD_isError(ZSTD_DCtx_setParameter(
                     ctx.get(), ZSTD_d_windowLogMax, limits.windowLog)),
          "invalid decoder limits");
  Stats stats;
  uint64_t expected = 28 + dir.size();
  for (unsigned i = 0; i < n; i++) {
    poll(cancel);
    auto p = &dir[36ull * i];
    unsigned kind = p[0], lod = p[1], count = le(p + 2, 2), scale = le(p + 4),
             off = le(p + 24), len = le(p + 28), raw = le(p + 32);
    auto bounds = bbox(p + 8);
    require((i < 5 ? (kind == 0 && lod == i && scale == 0 && count <= 2)
                   : (kind == 1 && lod == 0 && scale && count <= 64)) &&
                count,
            "bad block directory");
    require(off == expected && len && raw && len <= limits.blockBytes &&
                raw <= limits.blockBytes && expected + len <= in.size,
            "invalid block extent");
    expected += len;
    if (!intersects(bounds, q.bounds) ||
        (kind == 0 ? (!q.surfaces || lod != q.level.value_or(detail(q.scale)))
                   : (!q.features || q.scale > scale)))
      continue;
    require(raw <= limits.totalBytes - stats.decoded,
            "decompression budget exceeded");
    auto enc = in.get(off, len);
    Bytes bytes(raw);
    require(ZSTD_getFrameContentSize(enc.data(), len) == raw &&
                ZSTD_findFrameCompressedSize(enc.data(), len) == len,
            "bad zstd frame");
    ZSTD_inBuffer ib{enc.data(), len, 0};
    ZSTD_outBuffer ob{bytes.data(), raw, 0};
    size_t more;
    do {
      poll(cancel);
      auto before = ib.pos + ob.pos;
      more = ZSTD_decompressStream(ctx.get(), &ob, &ib);
      require(!ZSTD_isError(more) && before < ib.pos + ob.pos,
              "corrupt or excessive zstd frame");
    } while (more);
    require(ob.pos == raw && ib.pos == len, "incomplete frame");
    stats.blocks++;
    stats.compressed += len;
    stats.decoded += raw;
    Cursor cursor{bytes};
    cursor.skip(0, kind == 0);
    require(cursor.pos == raw, "trailing CBOR");
    auto doc = Json::from_cbor(bytes);
    auto &pool = doc.at(0);
    auto &rows = doc.at(1);
    require(pool.is_array() && rows.is_array() && rows.size() == count,
            "row count mismatch");
    auto str = [&](const Json &idx) {
      return pool.at(size_t(integer(idx))).get<std::string>();
    };
    for (auto &row : rows) {
      poll(cancel);
      require(row.is_array() && row.size() == 11, "bad row");
      Feature f;
      f.id = row.at(0);
      if (!q.id.empty() && q.id != f.id)
        continue;
      f.type = str(row.at(1));
      f.attributes = row.at(2);
      f.source = Json::object();
      require(f.attributes.is_object() &&
                  (!kind || f.attributes.at("scaleMinimum") == scale),
              "scale mismatch");
      for (auto &kv : row.at(3))
        f.source[str(kv.at(0))] = str(kv.at(1));
      for (auto &a : row.at(4))
        f.associations.push_back({a.at(0), a.at(1)});
      f.provenance = row.at(5);
      const auto &anchor = row.at(6);
      if (!anchor.is_null())
        f.anchor = point(integer(anchor.at(0)), integer(anchor.at(1)));
      f.ownsSymbol = row.at(7);
      f.geometry = parsePaths(row.at(8), false);
      f.realEdges = parsePaths(row.at(9), true);
      f.visibilityReason = row.at(10);
      require(!f.geometry.empty(), "empty geometry");
      if (!intersects(featureBounds(f, tileBox), q.bounds))
        continue;
      stats.features++;
      visit(std::move(f));
    }
  }
  require(expected == in.size, "inconsistent tile length");
  return stats;
}
void verify(const Tile &t, Limits l, std::stop_token stop) {
  poll(stop);
  Input in(t, l);
  if (!t.sha256.empty())
    require(sha(in.get(0, in.size)) == t.sha256, "tile digest mismatch");
  for (unsigned i = 0; i < 5; i++) {
    Query q;
    q.level = i;
    q.features = (i == 4);
    read(t, q, [](Feature &&) {}, l, stop);
  }
}
} // namespace osea
