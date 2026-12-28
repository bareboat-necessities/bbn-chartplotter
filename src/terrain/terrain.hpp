/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "terrain/height_tile.hpp"

#include <functional>
#include <filesystem>
#include <cstdint>
#include <optional>
#include <span>
#include <stop_token>
#include <vector>

namespace harbor {

inline constexpr double minGridMeters = 2.0;
inline constexpr double maxGridMeters = 500.0;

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

struct WaterPolygon {
    enum class Kind { coverage, exclusion, barrier, depth };
    Kind kind;
    chart::Bounds bounds;
    ChartedWaterArea area;
};

// Visit covered CDLOD knots (including the halo). Null depth means that
// the chart covers this point but does not support a depth estimate there.
void sampleChartedWater(chart::Bounds knots, double step, std::span<const WaterPolygon> polygons,
    std::span<const ChartedWaterSample> observations,
    const std::function<void(std::size_t, std::optional<double>)>& visit, std::stop_token stop, bool boundedAreas = false);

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
