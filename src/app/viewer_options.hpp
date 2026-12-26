/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/basemap_sources.hpp"
#include "charts/charts.hpp"
#include "relief/relief_providers.hpp"
#include "relief/world_relief.hpp"
#include "render/renderer.hpp"
#include "ui/touch_mode.hpp"

#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace chart::app {

enum class Portrayal { noaa, native };

enum class ReliefCommand { providers, providerInfo, world, importWorld, radius, bbox, status, verify, prune };

struct RadiusSelection {
    Point center; // Longitude and latitude in degrees.
    chart::ChartArea bounds;
    double nauticalMiles;
};

struct Options {
    std::filesystem::path packDirectory;
    chart::ChartSources sources;
    // The pack manager and the IHO catalogue may use the network. All else is offline.
    bool packsOnly{};
    chart::RendererOptions rendering;
    chart::ChartDisplay display;
    std::optional<Portrayal> portrayal;
    std::optional<chart::NoaaArea> view;
    std::optional<chart::NoaaArea> reliefRadiusArea;
    std::vector<std::pair<ChartProvider, OseaRegion>> downloadProviders;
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
    std::filesystem::path cm93Directory;
    bool cm93Offsets{};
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
    std::filesystem::path prepareCellList;
    bool prepareCachedRelief{};
    bool prepareBasemap{};
    bool basemapStatus{};
    bool basemapOnly{};
    bool wrapBasemapAntimeridian{};
    bool basemapEnabled{true};
    bool basemapAutoDownload{true};
    bool prepareRelief{};
    bool reliefEnabled{true};
    bool reliefAutoDownload{true};
    bool prepareCatalogue{};
    bool downloadBrazilRasterSnapshot{};
    bool listChartProviders{};
    bool pruneCache{};
    bool touchCrosshair{};
    TouchMode touchMode{TouchMode::automatic};
    std::optional<double> uiScale; // Automatic when empty.
    // Empty keeps the magnification of the last session. The sizes follow it.
    std::optional<double> magnify, symbolScale, buttonScale;
    bool overlayDemo{};
    bool overlayBenchmark{};
    bool help{};
    bool hydroTides{}, hydroCurrents{}, noTides{}, noCurrents{};
    unsigned hydroDays{3};
    std::string hydroProvider{"noaa"};
    std::filesystem::path harmonicsFile{};
    std::optional<chart::NoaaArea> hydroRegion{};
    bool explicitSize{};
    bool showSoundings{true};
    // Shown by default, except when --layer isolates part of the chart.
    std::optional<bool> showGraticule;
    // Shown by default in the interactive viewer. A picture that depends on the
    // time of day needs an explicit choice.
    std::optional<bool> showNightShadow;
    bool isolatedLayer{}; // --layer names anything but all.

    [[nodiscard]] bool packsOffline() const { return sources.offline && !packsOnly; }

    [[nodiscard]] bool autoInstallBasemap() const {
        return basemapEnabled && basemapAutoDownload && !sources.offline && !frames && snapshot.empty() &&
               !prepareOnly && !prepareCached && !prepareCachedRelief && !reliefCommand && !downloadRadius && downloadProviders.empty() &&
               !basemapInstall && basemapImport.empty() && !prepareBasemap && !overlayDemo &&
               !downloadBrazilRasterSnapshot && brazilRasterDirectory.empty() && cm93Directory.empty();
    }
};

} // namespace chart::app
