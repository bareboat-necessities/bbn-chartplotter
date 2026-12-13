/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <filesystem>
#include <functional>
#include <stop_token>
#include <string_view>

namespace chart {

// Returns false for an absent tile. Other errors remain retryable by callers.
using AuxiliaryReliefFetch = std::function<bool(std::string_view, const std::filesystem::path&, std::stop_token)>;

// Bounds are in geographic degrees in one world copy. The output is a
// single-band GeoTIFF of signed native metres. A false result means no coverage
// or cancellation and leaves the output untouched.
[[nodiscard]] bool downloadMapzenRelief(Bounds geographic, int chartZoom, const std::filesystem::path& destination,
                                        std::stop_token stop, const AuxiliaryReliefFetch& fetch = {});

// Original SRTM v3 land elevations in EGM96 metres, repackaged by GMT.
[[nodiscard]] bool downloadSrtmRelief(Bounds geographic, int chartZoom, const std::filesystem::path& destination,
                                     std::stop_token stop, const AuxiliaryReliefFetch& fetch = {});

// NASADEM HGT v001 EGM96 land elevations via OpenTopography COG ranges.
[[nodiscard]] bool downloadNasademRelief(Bounds geographic, const std::filesystem::path& destination,
                                        std::stop_token stop, const AuxiliaryReliefFetch& fetch = {});

// JAXA AW3D30 v3.2 EGM96 DSM and native validity mask via Earth API COG ranges.
[[nodiscard]] bool downloadAw3d30Relief(Bounds geographic, const std::filesystem::path& destination,
                                       std::stop_token stop, const AuxiliaryReliefFetch& fetch = {});

} // namespace chart
