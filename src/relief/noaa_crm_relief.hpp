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

[[nodiscard]] bool noaaCrmMayCover(Bounds geographic);

// Retrieve a numeric NOAA NCEI Coastal Relief Model window. Elevations use
// the volume's documented datum, in metres positive up. Destination is in
// the caller's staging directory.
[[nodiscard]] bool downloadNoaaCrmRelief(Bounds geographic, const std::filesystem::path& destination,
                                        std::stop_token stop);

namespace noaa_crm_detail {

// The pack exporter serializes crops from the same temporary volume cache.
[[nodiscard]] bool packCrop(Bounds geographic, const std::filesystem::path& destination, std::stop_token stop,
                            const std::filesystem::path& directory);

// The bounded subset transport is injectable for local protocol fixtures.
using CropFetch = std::function<void(std::string_view, const std::filesystem::path&, std::stop_token)>;
[[nodiscard]] bool downloadCrop(Bounds geographic, const std::filesystem::path& destination,
                                std::stop_token stop, const CropFetch& fetch);

} // namespace noaa_crm_detail
} // namespace chart
