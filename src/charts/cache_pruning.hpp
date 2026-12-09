/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>

namespace chart {

struct CachePruneResult {
    std::size_t entries{};
    std::uintmax_t bytes{};
};

// Removes prepared entries unused during the last 30 days of cache use,
// superseded NOAA meshes, staging leftovers and orphaned locks. Keeps downloads.
CachePruneResult pruneCache(const std::filesystem::path& cacheDirectory,
                            std::chrono::system_clock::time_point now = std::chrono::system_clock::now());

// Runs pruneCache on the first use of the cache each day.
std::optional<CachePruneResult> pruneCacheOncePerDay(const std::filesystem::path& cacheDirectory);

} // namespace chart
