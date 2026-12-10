/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "downloader/chart_provider.hpp"

#include <cstdint>
#include <filesystem>
#include <stop_token>
#include <string_view>
#include <vector>

namespace chart {

inline constexpr std::string_view usaceCatalogueUrl =
    "https://ienccloud.us/ienc/products/catalog/IENCU37ProductsCatalog.xml";
inline constexpr std::uint64_t maxUsaceCatalogueBytes = 4ULL << 20;

// A complete catalog snapshot, or an error. The publisher's geographic
// rectangles are discovery hints until the cell's surveyed coverage is read.
std::vector<ProviderCell> readUsaceCatalogue(const std::filesystem::path& path, std::stop_token stop = {});

} // namespace chart
