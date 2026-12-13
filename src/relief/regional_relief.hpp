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

// The Chart Datum documented by CHS is local and includes legacy sources.
// Keep only submerged samples inside the source's actual raster coverage.
[[nodiscard]] bool downloadChsNonnaRelief(Bounds geographicBounds, const std::filesystem::path& destination,
                                          std::stop_token stop);

// The national LINZ coastal LiDAR mosaic publishes metre-scale bare earth in
// NZVD2016. Only its submerged, valid cells enter this regional provider.
[[nodiscard]] bool downloadLinzCoastalRelief(const std::filesystem::path& cache, Bounds geographicBounds,
                                             const std::filesystem::path& destination, std::stop_token stop);

// Survey-supported cells from the fixed IBCSO 2025 Southern Ocean release.
[[nodiscard]] bool downloadIbcsoRelief(Bounds geographicBounds, const std::filesystem::path& destination,
                                      std::stop_token stop);

// Exact outer edges of the DEA AusBathyTopo 250 m 2023 COG in WGS 84 degrees.
inline constexpr Bounds ausBathyTopo2023Bounds{92.00013888887796, -59.99986083992122,
                                              172.00013888887796, -7.999860839921219};

// Combined land and bathymetric elevations in nominal mean sea level metres.
// The 2023 public COG includes interpolated elevations and lacks a TID band.
[[nodiscard]] bool downloadAusBathyTopoRelief(Bounds geographicBounds, const std::filesystem::path& destination,
                                             std::stop_token stop);

} // namespace chart
