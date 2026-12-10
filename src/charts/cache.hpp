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

struct ChartCacheRead {
    std::optional<Bounds> region{};
    std::size_t residentLimit{std::numeric_limits<std::size_t>::max()};
};

// Stream tile records from the compressed payload into the chart. Temporary
// memory covers the decoder and one tile. A page still validates the whole
// compressed file but never allocates the skipped tiles.
Chart readCache(const std::filesystem::path& path, const ResourceManager* resources = nullptr,
                std::stop_token stop = {}, ChartCacheRead options = {});
void writeCache(const std::filesystem::path& path, const Chart& chart);

struct NoaaSession {
    View view;
    std::vector<std::string> cells;
};

inline constexpr std::size_t maxNoaaSessionCells = 64;
std::optional<NoaaSession> readNoaaSession(const std::filesystem::path& cacheDirectory);
void writeNoaaSession(const std::filesystem::path& cacheDirectory, const NoaaSession& session);

} // namespace chart
