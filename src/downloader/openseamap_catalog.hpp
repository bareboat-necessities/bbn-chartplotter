/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "downloader/chart_provider.hpp"

class OGRGeometry;

namespace chart {

inline constexpr std::string_view openSeaMapCatalogueUrl = "https://download.geofabrik.de/index-v1.json";
inline constexpr std::string_view openSeaMapProducer = "OpenStreetMap and OpenSeaMap contributors";
inline constexpr std::string_view openSeaMapTermsUrl = "https://www.openstreetmap.org/copyright";
inline constexpr std::string_view openSeaMapMarineWaterUrl =
    "https://osmdata.openstreetmap.de/download/water-polygons-split-4326.zip";
inline constexpr std::string_view openSeaMapMarineWaterPackage = "osm-marine-water";
inline constexpr std::size_t openSeaMapCatalogueBytes = 8ULL << 20;
inline constexpr std::size_t openSeaMapFootprintBytes = 16ULL << 20;

[[nodiscard]] const OGRGeometry& openseamapCoverageGeometry();
[[nodiscard]] bool openseamapCoverageIntersects(Bounds bounds);
[[nodiscard]] bool openseamapRadiusOverlapsCoverage(Point center, double radiusNm);
// Coarse coastline test for marine source acquisition only. Never used to draw
// land, define the provider footprint, or claim marine coverage.
[[nodiscard]] bool openseamapFootprintMayContainMarineWater(const OGRGeometry& footprint);
[[nodiscard]] std::vector<ProviderCell> readOpenSeaMapCatalogue(const std::filesystem::path& file, std::stop_token stop);

struct OpenSeaMapRadiusSelection {
    std::vector<std::string> ids;
    double supportedFraction{};
    double sourceFraction{};
    bool marineWater{};
};
[[nodiscard]] OpenSeaMapRadiusSelection selectOpenSeaMapRadius(Point center, double radiusNm,
    const ProviderCatalogue& catalogue, const std::filesystem::path& cache, std::stop_token stop);
[[nodiscard]] std::filesystem::path openseamapMarineWaterPath(const std::filesystem::path& cache);
void validateOpenSeaMapPbf(const std::filesystem::path& file, std::stop_token stop);
void validateOpenSeaMapMarineWater(const std::filesystem::path& file, std::stop_token stop);
void writeOpenSeaMapPackageMetadata(const std::filesystem::path& source, const std::filesystem::path& staged,
                                    const ProviderCell& cell);

} // namespace chart
