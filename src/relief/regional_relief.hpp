/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <filesystem>
#include <stop_token>

namespace chart {

// Fetch measured NOAA BlueTopo bathymetry as a bounded, single-band WGS 84
// crop in NAVD 88 metres, positive up. The caller supplies a staging path.
// Returns false when cancelled or when the footprint has no measured samples.
[[nodiscard]] bool downloadBlueTopoRelief(const std::filesystem::path& cache, Bounds geographicBounds,
                                         const std::filesystem::path& destination, std::stop_token stop);

// Fetch observed EMODnet cells in signed LAT metres. The donor grid's
// interpolation and source-reference arrays define the valid footprint.
[[nodiscard]] bool downloadEmodnetRelief(Bounds geographicBounds, const std::filesystem::path& destination,
                                        std::stop_token stop);

} // namespace chart
