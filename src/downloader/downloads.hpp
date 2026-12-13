/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "downloader/http_fetch.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string_view>

namespace chart {

class ResourceManager;

// Download a validated version to destination. The caller serializes access
// to the package aliases. If unchanged, the current artifact is returned.
using PackageValidator = std::function<void(const std::filesystem::path&)>;
inline constexpr std::size_t chartPackageDownloadMemoryBytes = 1U << 20;
std::filesystem::path downloadChartPackage(std::string_view url, const std::filesystem::path& destination,
                                           std::uint64_t limit, const PackageValidator& validate,
                                           std::stop_token stop, const std::filesystem::path& current = {},
                                           long timeoutSeconds = 300, const ResourceManager* resources = nullptr,
                                           const DownloadProgress& progress = {}, bool checkPayloadSpace = false);
std::filesystem::path downloadNoaaCell(std::string_view cell, const std::filesystem::path& dir, bool refresh,
                                       std::stop_token stop = {}, const std::filesystem::path& current = {});
void commitChartDownload(const std::filesystem::path& staged, const std::filesystem::path& saved);
void discardChartDownload(const std::filesystem::path& staged) noexcept;
bool downloadChartCatalogue(std::string_view url, const std::filesystem::path& destination,
                            std::uint64_t limit, std::stop_token stop, const std::filesystem::path& current = {});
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
