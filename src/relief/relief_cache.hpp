/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/cache_pruning.hpp"
#include "relief/relief_providers.hpp"

namespace chart {

inline constexpr std::string_view reliefMeshCacheDirectory = "relief-mesh-v7";

struct ReliefCacheStatus {
    std::array<std::size_t, reliefProviderCount> sourceTiles{};
    std::uintmax_t sourceBytes{};
    std::size_t meshes{};
    std::uintmax_t meshBytes{};
    std::size_t invalid{};
};

ReliefCacheStatus reliefCacheStatus(const std::filesystem::path& cache, bool verify);
CachePruneResult pruneReliefMeshes(const std::filesystem::path& cache, std::uintmax_t limit);

} // namespace chart
