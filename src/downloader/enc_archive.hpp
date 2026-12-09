/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstdint>
#include <filesystem>
#include <stop_token>
#include <string>
#include <vector>

namespace chart {

inline constexpr std::uint64_t maxEncArchiveBytes = 1ULL << 30;

// Scan all member headers before publication. Unexpected documents returned by
// HTTP servers and archives carrying another cell leave the previous ZIP intact.
void validateNoaaCellArchive(const std::filesystem::path& zip, const std::string& id, std::stop_token stop);

// Sorted /vsizip/ paths of the .000 cells in a ZIP.
std::vector<std::filesystem::path> listEncArchiveCells(const std::filesystem::path& zip,
                                                       std::stop_token stop = {},
                                                       std::uint64_t expandedLimit = 3ULL << 30);

} // namespace chart
