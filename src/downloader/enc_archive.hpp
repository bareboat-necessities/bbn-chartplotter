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

// Extract into a new or empty private directory. Numbered updates stay beside
// their base cells so GDAL can apply them when opening a returned .000 file.
std::vector<std::filesystem::path> extractEncArchive(const std::filesystem::path& zip,
                                                     const std::filesystem::path& dir,
                                                     std::stop_token stop = {},
                                                     std::uint64_t expandedLimit = 3ULL << 30);

} // namespace chart
