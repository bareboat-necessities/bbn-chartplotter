/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "relief/relief_providers.hpp"

#include <cstdint>

namespace chart {

struct ReliefCacheStatus {
    std::array<std::size_t, reliefProviderCount> sourceTiles{};
    std::uintmax_t sourceBytes{};
    std::size_t invalid{};
};

ReliefCacheStatus reliefCacheStatus(const std::filesystem::path& cache, bool verify);

namespace relief_detail {
// Use the same raw raster validation as the loader, without using a memo.
[[nodiscard]] bool verifyRawReliefRaster(const std::filesystem::path& path, ReliefProvider provider);
}

} // namespace chart
