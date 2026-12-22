#pragma once
#include "identity.hpp"
#include "vocabulary.hpp"
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>
namespace osea {
using Json = nlohmann::json;
using Bounds = std::array<double, 4>; // west, south, east, north
struct Point {
  int32_t lonE7, latE7;
  bool operator==(const Point &) const = default;
};
struct Path {
  enum Kind { point, line, exterior, hole } kind;
  std::vector<Point> points;
  bool operator==(const Path &) const = default;
};
struct Association {
  std::string type, target;
  vocabulary::Association code{vocabulary::Association::Literal};
  bool operator==(const Association &) const = default;
};
struct Feature {
  std::string id, type;
  // Public provenance is UTC Unix seconds or null. Private working rows retain
  // input metadata.
  Json attributes, source, provenance;
  std::vector<Association> associations;
  std::vector<Path> geometry, realEdges;
  std::optional<Point> anchor;
  bool ownsSymbol{};
  vocabulary::Class classCode{vocabulary::Class::Literal};
  bool operator==(const Feature &) const = default;
};
struct Limits {
  // totalBytes counts the selected frames cumulatively. Only one frame
  // is decompressed at a time, including on dense urban charts.
  uint64_t tileBytes = 128ull << 20, blockBytes = 8ull << 20,
           surfaceBytes = 16ull << 20, totalBytes = 192ull << 20,
           catalogBytes = 32ull << 20;
  unsigned maxBlocks = 16384, windowLog = 23;
  uint64_t metadataBytes = 32ull << 20; // per-frame expanded strings and values
};
struct Tile {
  std::filesystem::path file;
  uint64_t offset = 0, length = 0;
  std::string sha256, id;
  Bounds bounds{}, display{};
  unsigned band{};
  std::optional<uint64_t> featureCount;
  // Zero for a standalone file whose header has not yet been read.
  unsigned viewMask{};
  std::string depthSha256{};
  uint64_t depthBytes{};
  std::string depthSource{}, depthDatum{};
};
struct Query {
  Bounds bounds{-180, -90, 180, 90};
  unsigned scale = 0; // zero bypasses SCAMIN
  std::string id;
  bool features = true, surfaces = true;
  bool inspection = true; // raw OSM context, revision and visibility reason
};
struct Stats {
  uint64_t compressed{}, decoded{}, blocks{}, features{};
};
struct Band {
  const char *name;
  unsigned scale; // representative compilation denominator
  unsigned floor; // exclusive minimum display denominator
  double step;
  unsigned surface;
};
inline constexpr std::array<Band, 5> bands{{
    {"Overview", 5000000, 2000000, 15, 0},
    {"General", 1000000, 700000, 5, 1},
    {"Coastal", 350000, 200000, 1.25, 2},
    {"Approach", 90000, 65000, .25, 3},
    {"Harbor", 22000, 0, .25, 4},
}};
inline constexpr unsigned bandForScale(unsigned scale) {
  for (unsigned i = 0; i + 1 < bands.size(); ++i)
    if (scale > bands[i].floor)
      return i + 1;
  return bands.size();
}
inline constexpr unsigned bandBit(unsigned band) {
  return band >= 1 && band <= bands.size() ? 1u << (band - 1) : 0u;
}
inline constexpr unsigned detailViews = bandBit(4) | bandBit(5);
// Passage visibility only promotes rows that would otherwise disappear
// within this view.
inline constexpr unsigned viewScale(unsigned band, unsigned passage,
                                    unsigned local) {
  return (band == 4 || band == 5) && local >= bands[band - 2].floor
             ? local
             : passage;
}
// A detail bundle retains all rows for its finest supplied view. Coarser
// views contain only blocks intersecting their display interval.
inline constexpr unsigned blockViews(unsigned views, unsigned scale) {
  if (!scale || !(views & bandBit(4)))
    return views;
  unsigned mask = views;
  if (scale <= bands[3].floor)
    mask &= ~bandBit(4);
  return mask;
}
Json bandTable();
std::string packUrl(Bounds, const std::string &pack);
Tile tileIdentity(const std::string &id);
// Check one extracted modeled companion against its catalog's hydrography
// table. Survey companions follow their separate source-specific rules.
void verifyModeledDepth(const Tile &, const std::filesystem::path &,
                        const Json &hydrography, std::stop_token = {});
struct Catalog {
  Json metadata;
  std::vector<Tile> tiles;
  static Catalog open(const std::filesystem::path &, Limits = {});
  std::vector<Tile> query(Bounds, unsigned scale, bool includeDisplay = true) const;
  // Check independently staged modeled packs against the reviewed catalog.
  // Catalog::open remains usable before any packs have been downloaded.
  void verifyModeledDepths(std::stop_token = {}) const;
  // Rebuild after changing tiles in a caller-constructed catalog.
  // Catalogs returned by open() already have an index.
  void rebuildIndex();
private:
  struct SpatialNode {
    Bounds bounds{};
    size_t begin{}, end{}, right{};
  };
  struct SpatialIndex {
    std::vector<size_t> order;
    std::vector<SpatialNode> nodes;
  };
  std::array<std::array<SpatialIndex, bands.size()>, 2> spatial_;
  size_t indexedSize_ = 0;
};
using Visitor = std::function<void(Feature &&)>;
Stats read(const Tile &, const Query &, Visitor, Limits = {},
           std::stop_token = {});
// Verify every block and inspection stream in the physical slice under one
// byte budget. The optional catalog count still applies to the selected view.
void verify(const Tile &, Limits = {}, std::stop_token = {});
} // namespace osea
