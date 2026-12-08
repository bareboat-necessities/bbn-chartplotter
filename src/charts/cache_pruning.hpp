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

// The cache keeps a list of the last 30 days on which it was used. Prepared
// chart and relief meshes of every generation, relief observations, stored
// fingerprints and atlases of other versions are removed once none of those
// days used them,
// so a cache left alone for a season keeps what it had. Meshes of earlier
// editions of a NOAA cell, staging files more than a day old and lock files
// of removed entries are removed straight away. Downloads are kept.
// Other processes may use the cache meanwhile: an entry removed under them
// is prepared again.
CachePruneResult pruneCache(const std::filesystem::path& cacheDirectory,
                            std::chrono::system_clock::time_point now = std::chrono::system_clock::now());

// Runs pruneCache on the first use of the cache each day.
std::optional<CachePruneResult> pruneCacheOncePerDay(const std::filesystem::path& cacheDirectory);

} // namespace chart
