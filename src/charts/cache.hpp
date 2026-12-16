/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"
#include "scheduler/resource_manager.hpp"

#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <stop_token>

namespace chart {

// The page itself exceeds the fixed per-read limit. Releasing a different
// chart or a decoder workspace cannot make this request fit.
class ChartPageTooLarge final : public ResourcePressure {
public:
    using ResourcePressure::ResourcePressure;
};

struct ChartCacheReadStatistics {
    std::size_t compressedBytesRead{};
    std::size_t tileFramesRead{};
};

struct ChartCacheRead {
    std::optional<Bounds> region{};
    std::size_t residentLimit{std::numeric_limits<std::size_t>::max()};
    ChartCacheReadStatistics* statistics{};
    bool metadataOnly{};
    bool verifyFrames{};
    // Transfer an existing temporary reservation from the same resource manager.
    ResourceReservation* preparation{};
    // Extra decoded bytes permitted outside region. If the full margin
    // does not fit, discard it before decompressing any of its frames.
    std::size_t panMarginBytes{};
};

// Validate the directory and read only the selected tile frames.
Chart readCache(const std::filesystem::path& path, const ResourceManager* resources = nullptr,
                std::stop_token stop = {}, ChartCacheRead options = {});

// Stage independently compressed tiles without retaining them in memory.
// The destination becomes visible only after finish publishes its directory.
class ChartCacheWriter {
public:
    explicit ChartCacheWriter(const std::filesystem::path& path, std::stop_token stop = {},
                              const ResourceManager* resources = nullptr);
    ~ChartCacheWriter();
    void append(const Tile& tile);
    void finish(const Chart& chart);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

void writeCache(const std::filesystem::path& path, const Chart& chart, std::stop_token stop = {});

struct NoaaSession {
    View view;
    std::vector<std::string> cells;
};

inline constexpr std::size_t maxNoaaSessionCells = 64;
std::optional<NoaaSession> readNoaaSession(const std::filesystem::path& cacheDirectory);
void writeNoaaSession(const std::filesystem::path& cacheDirectory, const NoaaSession& session);

} // namespace chart
