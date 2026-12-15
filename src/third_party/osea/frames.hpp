#pragma once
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
  size_t pos = 0, budget = 1000000, coordinates = 8000000;
  std::pair<unsigned, uint64_t> header() {
    require(pos < b.size(), "short CBOR");
    unsigned h = b[pos++], kind = h >> 5, ad = h & 31;
    require(ad < 28 && kind != 6 && kind != 2, "unsupported CBOR");
    uint64_t count = ad;
    if (ad >= 24) {
      unsigned len = 1u << (ad - 24);
      require(len <= b.size() - pos, "short CBOR integer");
      count = 0;
      while (len--)
        count = count * 256 + b[pos++];
    }
    return {kind, count};
  }
  uint64_t array() {
    require(budget, "CBOR resource limit");
    --budget;
    auto [kind, count] = header();
    require(kind == 4 && count <= b.size() - pos, "bad CBOR array");
    return count;
  }
  int64_t delta() {
    auto [kind, n] = header();
    require(kind <= 1 && n <= INT32_MAX, "invalid path integer");
    return kind ? -1 - int64_t(n) : int64_t(n);
  }
  void skip(unsigned depth) {
    require(depth < 32 && budget, "CBOR resource limit");
    --budget;
    auto [kind, count] = header();
    if (kind == 3) {
      require(count <= b.size() - pos, "bad CBOR text");
      pos += count;
    }
    if (kind == 4 || kind == 5) {
      require(count <= budget, "CBOR container limit");
      for (uint64_t i = 0; i < count; i++) {
        skip(depth + 1);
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
// Land, water and shoreline repeat the same E7 coordinates. Read their
// flat arrays straight into native points so the JSON DOM holds only metadata.
std::vector<Path> parsePaths(Cursor &cursor, bool edges, std::stop_token cancel) {
  auto paths = cursor.array();
  require(paths <= cursor.budget, "too many paths");
  std::vector<Path> result;
  bool exterior = false;
  for (uint64_t n = 0; n < paths; ++n) {
    auto size = cursor.array();
    require(size >= 3 && size % 2 == 1 && size <= cursor.coordinates,
            "malformed or excessive path");
    cursor.coordinates -= size;
    auto k = cursor.delta();
    require(k >= 0 && k <= 3 && (!edges || k == 1) && (k != 3 || exterior),
            "bad geometry type");
    exterior = k >= 2;
    Path path{Path::Kind(k), {}};
    int64_t x = 0, y = 0;
    path.points.reserve(size / 2);
    for (size_t i = 1; i < size; i += 2) {
      if ((i & 8191) == 1)
        poll(cancel);
      x += cursor.delta();
      y += cursor.delta();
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
// Copy the CBOR metadata in runs. Replace each pair of path arrays with
// nulls so row indices stay fixed. Validate every length before allocation.
Json decodeFrame(const Bytes &bytes, std::vector<Feature> &features,
                 std::stop_token cancel) {
  Cursor cursor{bytes};
  require(cursor.array() == 2, "bad frame");
  cursor.skip(1); // string pool
  require(cursor.array() == features.size(), "row count mismatch");
  Bytes metadata;
  size_t start = 0;
  for (auto &f : features) {
    require(cursor.array() == 11, "bad row");
    for (unsigned field = 0; field < 8; ++field)
      cursor.skip(3);
    metadata.insert(metadata.end(), bytes.begin() + start,
                    bytes.begin() + cursor.pos);
    f.geometry = parsePaths(cursor, false, cancel);
    f.realEdges = parsePaths(cursor, true, cancel);
    metadata.insert(metadata.end(), 2, 0xf6);
    start = cursor.pos;
    cursor.skip(3); // visibility reason
  }
  require(cursor.pos == bytes.size(), "trailing CBOR");
  metadata.insert(metadata.end(), bytes.begin() + start, bytes.end());
  return Json::from_cbor(metadata);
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
Stats readFrames(unsigned version, unsigned surfaces, unsigned level,
           const Tile &t, const Query &q, Visitor visit, Limits limits,
           std::stop_token cancel) {
  poll(cancel);
  require(valid(q.bounds) && level < surfaces, "invalid query");
  Input in(t, limits);
  auto h = in.get(0, 28);
  require(std::equal(h.begin(), h.begin() + 4, "OSEA") && le(&h[4], 2) == version &&
              le(&h[6], 2) == (t.band ? t.band : 1),
          "unsupported OSEA tile or schema");
  auto tileBox = bbox(&h[8]);
  if (!t.id.empty())
    require(t.bounds == tileBox, "catalog tile mismatch");
  auto n = le(&h[24]);
  require(n >= surfaces && n <= limits.maxBlocks, "block count exceeds bounds");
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
    require((i < surfaces ? (kind == 0 && lod == i && scale == 0 && count <= 2)
                   : (kind == 1 && lod == 0 && scale && count <= 64 &&
                      (!t.band || scale > bands.at(t.band - 1).floor))) &&
                count,
            "bad block directory");
    require(off == expected && len && raw && len <= limits.blockBytes &&
                raw <= (kind ? limits.blockBytes : limits.surfaceBytes) &&
                expected + len <= in.size,
            "invalid block extent");
    expected += len;
    if (!intersects(bounds, q.bounds) ||
        (kind == 0 ? (!q.surfaces || lod != level)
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
    std::vector<Feature> features(count);
    auto doc = decodeFrame(bytes, features, cancel);
    auto &pool = doc.at(0);
    auto &rows = doc.at(1);
    require(pool.is_array() && rows.is_array() && rows.size() == count,
            "row count mismatch");
    auto str = [&](const Json &idx) {
      return pool.at(size_t(integer(idx))).get<std::string>();
    };
    for (size_t j = 0; j < rows.size(); ++j) {
      poll(cancel);
      auto &row = rows.at(j);
      auto &f = features[j];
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
} // namespace
} // namespace osea
