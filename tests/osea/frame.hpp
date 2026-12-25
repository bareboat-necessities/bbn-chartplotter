#pragma once
#include <osea/reader.hpp>
#include <span>
#include <unordered_map>
// The producer's half of the OSEA 7 frame codec.
namespace osea::source {
// Two independent streams of one block. The second holds the raw OSM tags
// and dates that only an inspector reads.
struct PublicFrame {
  std::vector<uint8_t> core, inspection;
  std::vector<size_t> cuts; // where the kind of data in core changes
};
// Indices are into the surface literal stream of this tile only.
struct Shoreline {
  std::vector<Point> points;
  std::unordered_map<uint64_t, unsigned> first;
  bool used = false;
};
struct FrameSpec {
  unsigned kind{}, scale{};
  int32_t grid = 1;
  Point origin{};
};
// Move vertices onto the band's grid. A path that would lose its shape
// keeps its exact vertices, so nothing disappears at a broad scale.
std::vector<Path> snap(const std::vector<Path> &, int32_t grid);
void snap(Feature &, int32_t grid, const Bounds &tile);
// Encode rows that are already on their grid, then decode and compare them.
PublicFrame encodeFrame(const std::vector<Feature> &, const FrameSpec &,
                        const std::vector<uint8_t> &mask, Shoreline *);
uint16_t layerMask(const std::vector<Feature> &);
struct DirectoryEntry {
  unsigned count{}, scale{}, local{}, layers{};
  Bounds bounds{};
  unsigned coreBytes{}, coreRaw{}, infoBytes{}, infoRaw{};
};
std::vector<uint8_t> encodeDirectory(std::span<const DirectoryEntry>, const Bounds &tile);
// Zstandard with the shared OSEA 7 dictionary and a content checksum.
std::vector<uint8_t> compressFrame(std::span<const uint8_t>, int level,
                                   std::span<const size_t> cuts = {});
} // namespace osea::source
