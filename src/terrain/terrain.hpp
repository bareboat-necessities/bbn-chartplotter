/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <filesystem>
#include <span>
#include <stop_token>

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

} // namespace harbor
