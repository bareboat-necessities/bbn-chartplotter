/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string_view>
#include <vector>

class OGRSpatialReference;

namespace harbor {

class ElevationRasterChanged : public std::runtime_error {
public:
    explicit ElevationRasterChanged(const std::filesystem::path& path)
        : std::runtime_error("Elevation raster changed during preparation: " + path.string()), path(path) {}
    const std::filesystem::path path;
};

struct ElevationRaster {
    std::filesystem::path path;
    double offsetMeters{};
    // A verified, unmasked band with dense finite coverage. Warp its coverage
    // using the actual source georeference, without decoding its heights.
    std::optional<float> coverageValue{};
    std::string_view verifiedIdentity{};
};

// The local raster and any sidecar files GDAL consulted, in stable path order.
std::vector<std::filesystem::path> elevationRasterDependencies(const std::filesystem::path& path);

// Rows run south from (x0, z0), with samples at grid nodes. The first raster
// with a valid value wins. Uncovered nodes contain NaN. Cancellation returns an empty grid.
std::vector<float> sampleElevationRasters(std::span<const ElevationRaster> sources,
                                          const OGRSpatialReference& sceneSrs,
                                          double x0, double z0, double step, int width, int height,
                                          std::stop_token stop = {});

} // namespace harbor
