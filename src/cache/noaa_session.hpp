/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace chart {

struct NoaaSession {
    View view;
    std::vector<std::string> cells;
};

inline constexpr std::size_t maxNoaaSessionCells = 64;
std::optional<NoaaSession> readNoaaSession(const std::filesystem::path& cacheDirectory);
void writeNoaaSession(const std::filesystem::path& cacheDirectory, const NoaaSession& session);

} // namespace chart
