/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstdint>
#include <filesystem>
#include <stop_token>
#include <string_view>

namespace chart {

// Download a cell's ZIP into dir. An interrupted transfer resumes from
// <cell>.zip.part on the next call. A refresh with the current cached archive
// asks NOAA for it only if it changed, and returns current when it did not.
// Callers hold the cell's cache lock for dir.
std::filesystem::path downloadNoaaCell(std::string_view cell, const std::filesystem::path& dir, bool refresh,
                                       std::stop_token stop = {}, const std::filesystem::path& current = {});
// Move a refreshed archive and its HTTP validators over the cached copy.
void commitNoaaCell(const std::filesystem::path& staged, const std::filesystem::path& saved);
// Remove a staged archive that was not committed, with its HTTP validators.
void discardNoaaCell(const std::filesystem::path& staged) noexcept;
// Returns false, leaving destination untouched, if NOAA reports that the
// catalog has not changed since the copy whose validators sit beside current.
bool downloadNoaaCatalogXml(const std::filesystem::path& destination, std::stop_token stop,
                            const std::filesystem::path& current = {});
void downloadPortrayalBundle(std::string_view url, const std::filesystem::path& destination, std::stop_token stop);
void downloadReliefRaster(std::string_view url, const std::filesystem::path& destination, std::stop_token stop);
// A small JSON description of a relief raster, such as its source datums.
void downloadReliefMetadata(std::string_view url, const std::filesystem::path& destination, std::stop_token stop);
// A NOAA VDatum answer. The first query for a region after a quiet spell can
// take VDatum tens of seconds.
void downloadVdatumAnswer(std::string_view url, const std::filesystem::path& destination, std::stop_token stop);
inline constexpr std::uint64_t maxNoaaDisplayImageBytes = 40ULL << 20;
void downloadNoaaDisplayImage(std::string_view query, const std::filesystem::path& destination,
                              std::stop_token stop);

} // namespace chart
