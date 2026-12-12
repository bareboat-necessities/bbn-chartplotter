/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace chart {

class ResourceManager;

enum class BasemapResolution : unsigned char { crude, low, medium, high, full };

std::string_view basemapResolutionName(BasemapResolution resolution);
std::optional<BasemapResolution> parseBasemapResolution(std::string_view name);

struct BasemapCatalogueEntry {
    BasemapResolution resolution{};
    std::string url, version, timestamp;
};

// The newest entry for each available resolution, in coarse-to-fine order.
std::vector<BasemapCatalogueEntry> readBasemapCatalogue(const std::filesystem::path& path,
                                                       std::stop_token stop = {});

struct BasemapSource {
    BasemapResolution resolution{};
    std::filesystem::path shapefile;
    std::string version, fingerprint, attribution, license;
    std::uint64_t archiveBytes{}, sourceBytes{};
    bool wrapAntimeridian{};
};

struct BasemapSourceStorage {
    std::uint64_t sourceBytes{}, temporaryBytes{};
};

// Reads the source manifest and checks component sizes. Geometry is never read.
std::vector<BasemapSource> installedBasemapSources(const std::filesystem::path& cacheDir);
BasemapSourceStorage basemapSourceStorage(const std::filesystem::path& cacheDir);

inline constexpr std::size_t maximumBasemapShapeRecordBytes = 8U << 20;
std::size_t largestBasemapShapefileRecord(const std::filesystem::path& shapefile, std::stop_token stop);

std::vector<BasemapSource> installBasemapSources(
    const std::filesystem::path& cacheDir, BasemapResolution through, bool offline, bool refresh,
    std::stop_token stop = {}, const ResourceManager* resources = nullptr);

std::vector<BasemapSource> importBasemapSources(
    const std::filesystem::path& cacheDir, const std::filesystem::path& directory,
    std::stop_token stop = {}, const ResourceManager* resources = nullptr, bool wrapAntimeridian = false);

} // namespace chart
