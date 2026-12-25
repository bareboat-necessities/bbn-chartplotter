#pragma once
#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <osea/reader.hpp>
#include "dictionary.hpp"
#include "sha256.hpp"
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
// The reach of a light beside the antimeridian continues past 180 degrees.
bool validReach(Bounds b) {
  return b[0] >= -200 && b[1] >= -90 && b[2] <= 200 && b[3] <= 90 &&
         b[0] <= b[2] && b[1] <= b[3];
}
bool validQuery(Bounds b) {
  return b[0] >= -180 && b[0] <= 180 && b[2] >= -180 && b[2] <= 180 &&
         b[1] >= -90 && b[3] <= 90 && b[1] <= b[3];
}
bool intersects(Bounds a, Bounds b) {
  return a[0] <= b[2] && a[1] <= b[3] && b[0] <= a[2] && b[1] <= a[3];
}
// A query whose west edge lies east of its east edge crosses the
// antimeridian. Split it, and repeat it for extents that pass 180 degrees.
std::vector<Bounds> windows(Bounds q, bool shifted) {
  std::vector<Bounds> result;
  if (q[0] <= q[2]) result = {q};
  else result = {{q[0], q[1], 180, q[3]}, {-180, q[1], q[2], q[3]}};
  if (shifted)
    for (size_t i = 0, n = result.size(); i < n; ++i)
      for (double turn : {-360., 360.}) {
        auto b = result[i];
        b[0] += turn;
        b[2] += turn;
        result.push_back(b);
      }
  return result;
}
bool reaches(Bounds a, const std::vector<Bounds> &query) {
  return std::ranges::any_of(query, [&](const Bounds &q) { return intersects(a, q); });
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
using Decoder = std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)>;
Decoder decoder(unsigned windowLog, bool shared) {
  Decoder ctx(ZSTD_createDCtx(), ZSTD_freeDCtx);
  require(ctx && !ZSTD_isError(ZSTD_DCtx_setParameter(ctx.get(), ZSTD_d_windowLogMax, windowLog)),
          "invalid decoder limits");
  if (shared) {
    static const std::unique_ptr<ZSTD_DDict, decltype(&ZSTD_freeDDict)> trained(
        ZSTD_createDDict(frameDictionary.data(), frameDictionary.size()), ZSTD_freeDDict);
    require(trained && !ZSTD_isError(ZSTD_DCtx_refDDict(ctx.get(), trained.get())), "invalid frame dictionary");
  }
  return ctx;
}
Bounds bbox(const uint8_t *p) {
  Bounds b;
  for (int i = 0; i < 4; i++)
    b[i] = std::bit_cast<int32_t>(le(p + 4 * i)) / 1e7;
  require(valid(b), "invalid bounds");
  return b;
}
std::string sha(std::span<const uint8_t> bytes) {
  Sha256 digest;
  digest.update(bytes);
  return digest.hex();
}
Point point(int64_t x, int64_t y) {
  require(x >= -1800000000 && x <= 1800000000 && y >= -900000000 &&
              y <= 900000000,
          "invalid coordinate");
  return {int32_t(x), int32_t(y)};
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
Bytes inflate(Input &in, ZSTD_DCtx *ctx, uint64_t off, unsigned len,
              unsigned raw, std::stop_token cancel) {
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
    more = ZSTD_decompressStream(ctx, &ob, &ib);
    require(!ZSTD_isError(more) && before < ib.pos + ob.pos,
            "corrupt or excessive zstd frame");
  } while (more);
  require(ob.pos == raw && ib.pos == len, "incomplete frame");
  return bytes;
}
} // namespace
} // namespace osea
