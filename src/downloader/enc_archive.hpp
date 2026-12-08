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

// List the base cells of a ZIP, in sorted member order, as paths that GDAL
// opens in place through /vsizip/. Numbered updates stay beside their base
// cells, so GDAL applies them when opening a returned .000 path. Nothing is
// extracted: the member checks and size limit of an extraction still apply.
std::vector<std::filesystem::path> listEncArchiveCells(const std::filesystem::path& zip,
                                                       std::stop_token stop = {},
                                                       std::uint64_t expandedLimit = 3ULL << 30);

} // namespace chart
