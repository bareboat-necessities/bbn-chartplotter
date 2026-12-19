/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "scheduler/resource_manager.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace chart {

inline constexpr std::uint64_t maxEncArchiveBytes = 1ULL << 30;
inline constexpr std::uint64_t maxChartArchiveExpandedBytes = 3 * maxEncArchiveBytes;
inline constexpr std::size_t maxChartArchiveEntries = 100'000;

struct ChartArchiveFile {
    std::filesystem::path path;
    std::uint64_t size{};
};

struct ChartArchiveManifest {
    ResourceReservation reservation;
    std::vector<ChartArchiveFile> files;
    std::uint64_t expandedBytes{};
};

// Normalize an exchange-set-relative name after rejecting unsafe components.
[[nodiscard]] std::optional<std::filesystem::path> chartArchiveMemberPath(std::string_view name);

// Validates every ZIP or RAR member header before returning any file paths.
// The returned paths are sorted and relative to the exchange set.
[[nodiscard]] ChartArchiveManifest readChartArchiveManifest(
    const std::filesystem::path& package, std::stop_token stop = {},
    std::uint64_t expandedLimit = maxChartArchiveExpandedBytes, const ResourceManager* resources = nullptr);

// The callback may make bounded reads from the current member. The reader is
// valid only for the duration of the callback. Empty members visits all files.
using ChartArchiveRead = std::function<std::size_t(char*, std::size_t)>;
using ChartArchiveVisit = std::function<void(const ChartArchiveFile&, const ChartArchiveRead&)>;
void visitChartArchiveFiles(const std::filesystem::path& package, const ChartArchiveManifest& manifest,
                            const std::vector<std::filesystem::path>& members, const ChartArchiveVisit& visit,
                            std::stop_token stop = {}, const ResourceManager* resources = nullptr);

// Extract only the named members from a validated archive into a new empty
// staging directory. Empty members selects every regular file. The caller
// owns staging cleanup and atomic publication after extraction succeeds.
void extractChartArchiveFiles(const std::filesystem::path& package, const ChartArchiveManifest& manifest,
                              const std::filesystem::path& staging,
                              const std::vector<std::filesystem::path>& members = {}, std::stop_token stop = {},
                              const ResourceManager* resources = nullptr);

// Copies members of a validated ZIP into new ZIPs without expanding them.
// Only stored and deflated members are accepted, as GDAL's /vsizip/ reads.
class ChartZipCopier {
public:
    ChartZipCopier(const std::filesystem::path& zip, const ChartArchiveManifest& manifest, std::stop_token stop = {},
                   const ResourceManager* resources = nullptr);
    ~ChartZipCopier();
    ChartZipCopier(const ChartZipCopier&) = delete;
    ChartZipCopier& operator=(const ChartZipCopier&) = delete;

    // Writes manifest.files[i] for each index, in order, to a new ZIP.
    void copy(const std::vector<std::size_t>& files, const std::filesystem::path& output);

private:
    struct State;
    std::unique_ptr<State> state_;
};

ChartArchiveManifest readNoaaNationalManifest(const std::filesystem::path& zip, std::stop_token stop,
                                              const ResourceManager* resources);
void validateNoaaCellArchive(const std::filesystem::path& zip, const std::string& id, std::stop_token stop);

// Sorted /vsizip/ paths of the .000 cells in a ZIP.
std::vector<std::filesystem::path> listEncArchiveCells(
    const std::filesystem::path& zip, std::stop_token stop = {},
    std::uint64_t expandedLimit = maxChartArchiveExpandedBytes, const ResourceManager* resources = nullptr);

} // namespace chart
