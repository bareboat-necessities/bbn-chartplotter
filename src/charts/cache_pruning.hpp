/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>

namespace chart {

struct CachePruneResult {
    std::size_t entries{};
    std::uintmax_t bytes{};
};

struct ChartCacheQuota {
    CachePruneResult removed;
    std::uintmax_t retainedBytes{};
    bool overBudget{};
};

// Trim disposable prepared chart meshes, oldest use first. Active file
// locks, source ENC, and downloaded elevation/datum inputs are preserved.
ChartCacheQuota trimPreparedCharts(const std::filesystem::path& cacheDirectory, std::uintmax_t limit,
                                  std::stop_token stop = {});

// Apply the quota to disposable chart meshes and raster tiles. Report the full
// cache footprint and freed bytes separately, counting hard links only once.
// A cancelled scan reports the number of completed evictions but no final usage measurement.
ChartCacheQuota trimChartCacheToBudget(const std::filesystem::path& cacheDirectory, std::uintmax_t limit,
                                      std::stop_token stop = {});

// Removes prepared entries unused during the last 30 days of cache use,
// superseded NOAA meshes, staging leftovers and orphaned locks. Keeps downloads.
CachePruneResult pruneCache(const std::filesystem::path& cacheDirectory,
                            std::chrono::system_clock::time_point now = std::chrono::system_clock::now());

// Runs pruneCache on the first use of the cache each day.
std::optional<CachePruneResult> pruneCacheOncePerDay(const std::filesystem::path& cacheDirectory);

} // namespace chart
