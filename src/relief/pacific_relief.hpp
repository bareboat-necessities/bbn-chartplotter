/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <filesystem>
#include <stop_token>

namespace chart {

// Check the published 2024 DEP asset footprint without network or disk I/O.
// Individual raster cells may still be missing or filtered for quality.
[[nodiscard]] bool pacificBathymetryMayCover(Bounds geographicBounds);

// Fetch a small native window of Digital Earth Pacific optical estimates.
// Output is signed metres with an unspecified vertical reference. Returns
// false on cancellation or when no acceptable submerged samples exist.
[[nodiscard]] bool downloadPacificBathymetry(Bounds geographicBounds, const std::filesystem::path& destination,
                                             std::stop_token stop);

} // namespace chart
