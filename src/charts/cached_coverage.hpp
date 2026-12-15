/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/chart_inventory.hpp"
#include "core/coordinates.hpp"

#include <filesystem>
#include <optional>
#include <stop_token>
#include <vector>

namespace chart {

class ResourceManager;
using CoveragePaths = std::vector<std::vector<GeoPoint>>;

// The optional footprint is in unwrapped WGS84 degrees. Without it, return
// generalized world-overview outlines. Only chart sources on disk are used.
CoveragePaths cachedChartCoverage(const std::filesystem::path& cache, std::optional<Bounds> footprint,
                                  std::stop_token stop = {}, const ResourceManager* resources = nullptr,
                                  ChartProviderSelection providers = {});

} // namespace chart
