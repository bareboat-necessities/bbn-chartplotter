/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once
#include "facade/include/chart_api/chart/processing.hpp"

#include "charts/basemap_sources.hpp"
#include "charts/charts.hpp"
#include "relief/relief_providers.hpp"
#include "relief/world_relief.hpp"
#include "render/renderer.hpp"
#include <chart_api/chart/touch_mode.hpp>

#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace chart::app {

struct Options : chart_api::chart::BatchOptions {
    std::filesystem::path packDirectory;
    chart::ChartSources sources;
    // The pack manager and the IHO catalogue may use the network. All else is offline.
    bool packsOnly{};
    chart::RendererOptions rendering;
    chart::ChartDisplay display;
    std::optional<Portrayal> portrayal;
    std::optional<chart::NoaaArea> view;
    chart::ReliefProviderSelection reliefProviders{chart::defaultReliefProviders()};
    std::optional<double> rotation;
    std::optional<double> tilt;
    int width{1280};
    int height{800};
    int pickTolerance{5};
    std::optional<unsigned> preparationJobs;
    unsigned chartCacheMiB{};
    unsigned preparationMiB{};
    unsigned gpuMemoryMiB{};
    unsigned managedCpuMiB{};
    unsigned diskCacheMiB{2048};
    chart::ReliefStyle reliefStyle;
    bool basemapOnly{};
    bool basemapEnabled{true};
    bool basemapAutoDownload{true};
    bool reliefEnabled{true};
    bool reliefAutoDownload{true};
    // Empty keeps the magnification of the last session. The sizes follow it.
    std::optional<double> symbolScale;
    unsigned hydroDays{3};
    std::string hydroProvider{"noaa"};
    std::filesystem::path harmonicsFile{};
    std::optional<chart::NoaaArea> hydroRegion{};
    bool showSoundings{true};
    // Shown by default, except when --layer isolates part of the chart.
    std::optional<bool> showGraticule;
    bool showGraticuleFrame{true};
    // Shown by default in the interactive viewer. A picture that depends on the
    // time of day needs an explicit choice.
    std::optional<bool> showNightShadow;

    [[nodiscard]] bool packsOffline() const { return sources.offline && !packsOnly; }

    [[nodiscard]] bool autoInstallBasemap() const {
        return basemapEnabled && basemapAutoDownload && !sources.offline && !frames && snapshot.empty() &&
               !prepareOnly && !prepareCached && !prepareCachedRelief && !reliefCommand && !downloadRadius && downloadProviders.empty() &&
               !basemapInstall && basemapImport.empty() && !prepareBasemap && !overlayDemo &&
               !downloadBrazilRasterSnapshot && brazilRasterDirectory.empty() && cm93Directory.empty();
    }
};

} // namespace chart::app
