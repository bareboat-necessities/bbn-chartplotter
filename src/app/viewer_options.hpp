/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/basemap_sources.hpp"
#include "charts/charts.hpp"
#include "relief/relief_providers.hpp"
#include "relief/world_relief.hpp"
#include "render/renderer.hpp"

#include <array>
#include <filesystem>
#include <optional>
#include <string_view>

namespace chart::app {

enum class Portrayal { noaa, native };

enum class ReliefCommand { providers, providerInfo, world, importWorld, radius, bbox, status, verify, prune };

struct RadiusSelection {
    Point center; // Longitude and latitude in degrees.
    chart::ChartArea bounds;
    double nauticalMiles;
};

struct Options {
    chart::ChartSources sources;
    chart::RendererOptions rendering;
    chart::ChartDisplay display;
    std::optional<Portrayal> portrayal;
    std::optional<chart::NoaaArea> view;
    std::optional<chart::NoaaArea> reliefRadiusArea;
    std::optional<RadiusSelection> downloadRadius;
    std::optional<ReliefCommand> reliefCommand;
    std::optional<chart::WorldReliefResolution> worldResolution;
    std::optional<chart::ReliefProvider> reliefProviderInfo;
    std::optional<RadiusSelection> reliefDownloadRadius;
    std::optional<chart::Bounds> reliefDownloadBbox;
    std::filesystem::path worldReliefImport;
    chart::ReliefProviderSelection reliefProviders{chart::defaultReliefProviders()};
    std::optional<double> rotation;
    std::optional<double> tilt;
    std::filesystem::path snapshot;
    std::filesystem::path brazilRasterDirectory;
    std::filesystem::path basemapImport;
    std::optional<chart::BasemapResolution> basemapInstall;
    int width{1280};
    int height{800};
    int frames{};
    int pickTolerance{5};
    std::optional<unsigned> preparationJobs;
    unsigned chartCacheMiB{};
    unsigned preparationMiB{};
    unsigned gpuMemoryMiB{};
    unsigned managedCpuMiB{};
    unsigned diskCacheMiB{2048};
    chart::ReliefStyle reliefStyle;
    bool prepareOnly{};
    bool prepareCached{};
    bool prepareCachedRelief{};
    bool prepareBasemap{};
    bool basemapStatus{};
    bool basemapOnly{};
    bool wrapBasemapAntimeridian{};
    bool basemapEnabled{true};
    bool prepareRelief{};
    bool reliefEnabled{true};
    bool reliefAutoDownload{true};
    bool prepareCatalogue{};
    bool downloadBrazilRasterSnapshot{};
    bool listChartProviders{};
    bool pruneCache{};
    bool touchCrosshair{};
    bool overlayDemo{};
    bool overlayBenchmark{};
    bool help{};
    bool explicitSize{};
    bool showSoundings{true};
};

struct ProviderLayers {
    ChartProviderSelection charts{0};
    bool noaaTiles{};

    bool operator==(const ProviderLayers&) const = default;
};

inline ProviderLayers initialProviderLayers(const Options& options) {
    if (options.basemapOnly) return {};
    return {options.sources.selectedProviders(), options.portrayal == Portrayal::noaa};
}

inline std::string_view providerLabel(ChartProvider provider) {
    switch (provider) {
    case ChartProvider::local: return "Local ENC files";
    case ChartProvider::usace: return "US inland (USACE)";
    case ChartProvider::elwis: return "German inland (ELWIS)";
    case ChartProvider::brasil: return "Brazil raster";
    case ChartProvider::peru: return "Peru raster";
    case ChartProvider::openseamap: return "OpenSeaMap (OSEA)";
    default: return chartProvider(provider).title;
    }
}

inline constexpr std::uint64_t noaaTilesLayerId = std::uint64_t{1} << 32;
constexpr std::uint64_t providerLayerId(ChartProvider provider) {
    return noaaTilesLayerId + 1 + static_cast<std::uint64_t>(provider);
}

inline std::optional<ChartProvider> providerForLayer(std::uint64_t id) {
    if (id == providerLayerId(ChartProvider::local)) return ChartProvider::local;
    for (const auto provider : activeChartProviders) {
        if (id == providerLayerId(provider)) return provider;
    }
    return {};
}

struct BuiltInLayer {
    chart::ChartLayer layer;
    std::string_view option;
    std::string_view label;

    [[nodiscard]] constexpr std::uint64_t id() const { return static_cast<std::uint64_t>(layer); }
};

inline constexpr std::array builtInLayers{
    BuiltInLayer{chart::ChartLayer::relief, "relief", "3D relief"},
    BuiltInLayer{chart::ChartLayer::areas, "areas", "Chart areas"},
    BuiltInLayer{chart::ChartLayer::contours, "contours", "Contours"},
    BuiltInLayer{chart::ChartLayer::symbols, "symbols", "Chart symbols"},
    BuiltInLayer{chart::ChartLayer::soundings, "soundings", "Depth soundings"},
    BuiltInLayer{chart::ChartLayer::coverage, "coverage", "Chart coverage"},
    BuiltInLayer{chart::ChartLayer::coastline, "coastline", "Bundled coastline"},
    BuiltInLayer{chart::ChartLayer::basemapWater, "basemap-water", "Basemap water"},
    BuiltInLayer{chart::ChartLayer::basemapLand, "basemap-land", "Basemap land"},
    BuiltInLayer{chart::ChartLayer::basemapInlandWater, "basemap-inland-water", "Inland water"},
    BuiltInLayer{chart::ChartLayer::basemapCoastline, "basemap-coastline", "Basemap coastline"},
};

struct TerrainPresentationOption {
    chart::ReliefPresentation mode;
    std::string_view option;
    std::string_view label;
};

inline constexpr std::array terrainModes{
    TerrainPresentationOption{chart::ReliefPresentation::automatic, "auto", "Terrain follows tilt"},
    TerrainPresentationOption{chart::ReliefPresentation::standard, "standard", "Standard nautical chart"},
    TerrainPresentationOption{chart::ReliefPresentation::shaded, "shaded", "2D shaded relief"},
    TerrainPresentationOption{chart::ReliefPresentation::nautical3d, "3d", "3D with chart fills"},
    TerrainPresentationOption{chart::ReliefPresentation::exploration, "exploration", "3D terrain exploration"},
};

struct TerrainLayerOption {
    bool chart::ReliefStyle::*enabled;
    std::string_view option;
    std::string_view label;
};

inline constexpr std::array terrainLayers{
    TerrainLayerOption{&chart::ReliefStyle::showLand, "--relief-land", "Land relief"},
    TerrainLayerOption{&chart::ReliefStyle::showWater, "--relief-water", "Seabed relief"},
    TerrainLayerOption{&chart::ReliefStyle::showLabels, "--relief-labels", "Geographic labels"},
};

inline constexpr std::uint64_t terrainModeStart = std::uint64_t{1} << 48;
inline constexpr std::uint64_t nauticalLayerId = terrainModeStart - 1;
inline constexpr std::uint64_t terrainLayerStart = terrainModeStart + terrainModes.size();
inline constexpr std::uint64_t terrainSettingStart = terrainLayerStart + terrainLayers.size();

struct TerrainSettingOption {
    float chart::ReliefStyle::*value;
    std::string_view label;
    float minimum;
    float maximum;
    float step;
    unsigned precision;
    std::string_view unit;
};

inline constexpr std::array terrainSettings{
    TerrainSettingOption{&chart::ReliefStyle::landExaggeration, "Land exaggeration", 0.1F, 50, 0.5F, 1, "×"},
    TerrainSettingOption{&chart::ReliefStyle::depthExaggeration, "Seabed exaggeration", 0.1F, 50, 1, 1, "×"},
    TerrainSettingOption{&chart::ReliefStyle::shadeStrength, "Shading strength", 0, 2, 0.1F, 1, ""},
    TerrainSettingOption{&chart::ReliefStyle::lightAzimuth, "Light azimuth", 0, 360, 15, 0, "°"},
    TerrainSettingOption{&chart::ReliefStyle::lightElevation, "Light elevation", 0, 90, 5, 0, "°"},
    TerrainSettingOption{&chart::ReliefStyle::opacity, "Terrain opacity", 0, 1, 0.1F, 1, ""},
    TerrainSettingOption{&chart::ReliefStyle::lodErrorPixels, "Terrain grid spacing", 1, 24, 1, 0, " px"},
};

} // namespace chart::app
