/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <filesystem>
#include <limits>
#include <optional>
#include <stop_token>

namespace chart {

class ResourceManager;

struct ChartCacheReadStatistics {
    std::size_t compressedBytesRead{};
    std::size_t tileFramesRead{};
};

struct ChartCacheRead {
    std::optional<Bounds> region{};
    std::size_t residentLimit{std::numeric_limits<std::size_t>::max()};
    ChartCacheReadStatistics* statistics{};
};

// Validate the directory and read only the selected tile frames.
Chart readCache(const std::filesystem::path& path, const ResourceManager* resources = nullptr,
                std::stop_token stop = {}, ChartCacheRead options = {});
void writeCache(const std::filesystem::path& path, const Chart& chart, std::stop_token stop = {});

struct NoaaSession {
    View view;
    std::vector<std::string> cells;
};

inline constexpr std::size_t maxNoaaSessionCells = 64;
std::optional<NoaaSession> readNoaaSession(const std::filesystem::path& cacheDirectory);
void writeNoaaSession(const std::filesystem::path& cacheDirectory, const NoaaSession& session);

} // namespace chart
