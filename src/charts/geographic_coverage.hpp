/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace chart {

struct ChartRecordSource;

// Longitude/latitude in a continuous world copy. The envelope is only for
// indexing. WKB carries a single polygon, including its interior rings.
struct CoveragePolygon {
    Bounds envelope;
    std::vector<std::uint8_t> wkb;
    bool exclusion{};
};

// Unwrap the exterior and align all holes to its world copy.
[[nodiscard]] CoveragePolygon geographicPolygon(std::span<const Point> exterior,
    std::span<const std::vector<Point>> holes = {}, bool exclusion = false);

using CoveragePartConsumer = std::function<void(Bounds, std::span<const std::uint8_t>, bool exclusion)>;
using CoveragePartSource = std::function<void(const CoveragePartConsumer&)>;

// CATCOV=1/2 for S-57 and DataCoverage for S-101. WKB is valid for the duration of the callback.
void replayDatasetCoverage(const ChartRecordSource& dataset, const CoveragePartConsumer& consume);

} // namespace chart
