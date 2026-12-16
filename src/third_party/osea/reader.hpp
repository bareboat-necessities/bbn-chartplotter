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
  std::string id, type, visibilityReason;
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
};
struct Query {
  Bounds bounds{-180, -90, 180, 90};
  unsigned scale = 0; // zero bypasses SCAMIN
  std::string id;
  bool features = true, surfaces = true;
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
inline constexpr std::array<Band, 6> bands{{
    {"Overview", 5000000, 2000000, 15, 0},
    {"General", 1000000, 700000, 5, 1},
    {"Coastal", 350000, 200000, 1.25, 2},
    {"Approach", 90000, 65000, .25, 3},
    {"Harbor", 22000, 15000, .25, 4},
    {"Berthing", 5000, 0, .25, 4},
}};
inline constexpr unsigned bandForScale(unsigned scale) {
  for (unsigned i = 0; i < 5; ++i)
    if (scale > bands[i].floor)
      return i + 1;
  return 6;
}
Json bandTable();
std::string packUrl(Bounds, const std::string &pack);
Tile tileIdentity(const std::string &id);
struct Catalog {
  Json metadata;
  std::vector<Tile> tiles;
  static Catalog open(const std::filesystem::path &, Limits = {});
  std::vector<Tile> query(Bounds, unsigned scale, bool includeDisplay = true) const;
};
using Visitor = std::function<void(Feature &&)>;
Stats read(const Tile &, const Query &, Visitor, Limits = {},
           std::stop_token = {});
void verify(const Tile &, Limits = {}, std::stop_token = {});
} // namespace osea
