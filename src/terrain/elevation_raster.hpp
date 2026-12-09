/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <filesystem>
#include <span>
#include <vector>

class OGRSpatialReference;

namespace harbor {

struct ElevationRaster {
    std::filesystem::path path;
    double offsetMeters{};
};

// The local raster and any sidecar files GDAL consulted, in stable path order.
std::vector<std::filesystem::path> elevationRasterDependencies(const std::filesystem::path& path);

// Rows run south from (x0, z0), with samples at grid nodes. The first raster
// with a valid value wins. Uncovered nodes contain NaN.
std::vector<float> sampleElevationRasters(std::span<const ElevationRaster> sources,
                                          const OGRSpatialReference& sceneSrs,
                                          double x0, double z0, double step, int width, int height);

} // namespace harbor
