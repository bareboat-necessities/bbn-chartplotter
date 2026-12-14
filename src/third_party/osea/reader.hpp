#pragma once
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
};
struct Path {
  enum Kind { point, line, exterior, hole } kind;
  std::vector<Point> points;
};
struct Association {
  std::string type, target;
};
struct Feature {
  std::string id, type, visibilityReason;
  Json attributes, source, provenance;
  std::vector<Association> associations;
  std::vector<Path> geometry, realEdges;
  std::optional<Point> anchor;
  bool ownsSymbol{};
};
struct Limits {
  uint64_t tileBytes = 128ull << 20, blockBytes = 8ull << 20,
           totalBytes = 128ull << 20, catalogBytes = 32ull << 20;
  unsigned maxBlocks = 16384, windowLog = 23;
};
struct Tile {
  std::filesystem::path file;
  uint64_t offset = 0, length = 0;
  std::string sha256, id;
  Bounds bounds{}, display{};
};
struct Query {
  Bounds bounds{-180, -90, 180, 90};
  unsigned scale = 0; // zero bypasses SCAMIN
  std::optional<unsigned> level;
  std::string id;
  bool features = true, surfaces = true;
};
struct Stats {
  uint64_t compressed{}, decoded{}, blocks{}, features{};
};
struct Catalog {
  Json metadata;
  std::vector<Tile> tiles;
  static Catalog open(const std::filesystem::path &, Limits = {});
  std::vector<Tile> query(Bounds, bool includeDisplay = true) const;
};
using Visitor = std::function<void(Feature &&)>;
Stats read(const Tile &, const Query &, Visitor, Limits = {},
           std::stop_token = {});
void verify(const Tile &, Limits = {}, std::stop_token = {});
} // namespace osea
