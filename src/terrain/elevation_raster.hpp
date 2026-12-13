/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <filesystem>
#include <span>
#include <stop_token>
#include <vector>

class OGRSpatialReference;

namespace harbor {

enum class ElevationResampling { adaptive, pointwise };

// Rows run south from (x0, z0), with samples at grid nodes. The first raster
// with a valid value wins. Uncovered nodes contain NaN. Cancellation returns an empty grid.
// Pointwise bilinear gives the same kernel at a node in independently warped crops.
std::vector<float> sampleElevationRasters(std::span<const std::filesystem::path> sources,
                                          const OGRSpatialReference& sceneSrs,
                                          double x0, double z0, double step, int width, int height,
                                          std::stop_token stop = {},
                                          ElevationResampling resampling = ElevationResampling::adaptive);

} // namespace harbor
