/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <filesystem>
#include <cstdint>
#include <optional>
#include <span>
#include <stop_token>
#include <vector>

#include "terrain/elevation_raster.hpp"
#include "terrain/mesh.hpp"

namespace harbor {

inline constexpr double minGridMeters = 2.0;
inline constexpr double maxGridMeters = 500.0;
inline constexpr double maxElevationOffsetMeters = 1'000.0;

// Builds a chart-datum mesh from an S-57 base cell and its sibling updates.
// A regular grid is limited to 750,000 nodes before shoreline subdivision.
// Runs on the calling thread and throws std::runtime_error once stop is requested.
Mesh buildTerrain(const std::filesystem::path& cell, double gridMeters,
                  double elevationOffsetMeters = 0.0,
                  std::span<const ElevationRaster> rasters = {}, std::stop_token stop = {});

// The cell's charted water surface for depth grids. It skips land heights and
// chart features; water triangles match buildTerrain's unless a land height
// falls inside a charted water face, which buildTerrain would split.
Mesh buildChartedWater(const std::filesystem::path& cell, double gridMeters, std::stop_token stop = {});

// Bounded, normalized inputs in the same local copy of Web Mercator.
// All numeric values must already use the same sounding datum and metres.
struct ChartedWaterArea {
    std::vector<std::uint8_t> geometry;
    std::optional<double> shallow;
    std::optional<double> deep;
    bool dredged{};
};

struct ChartedWaterSample {
    double x, y, depth;
    bool sounding{};
};

inline std::filesystem::path chartedWaterFootprint(std::filesystem::path raster) {
    raster += ".wkb";
    return raster;
}

// Writes the raster and its exact Web Mercator support polygon in the same
// staging directory. The caller publishes the pair together.
bool writeChartedWaterRaster(const std::filesystem::path& path, double gridMetres,
    std::span<const std::uint8_t> coverage, std::span<const std::uint8_t> land,
    std::span<const std::uint8_t> unsurveyed, std::span<const ChartedWaterArea> areas,
    std::span<const ChartedWaterSample> observations, std::stop_token stop = {});

} // namespace harbor
