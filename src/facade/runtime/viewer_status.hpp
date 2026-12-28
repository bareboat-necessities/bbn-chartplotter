/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "facade/runtime/background_loader.hpp"
#include "facade/runtime/viewer_options.hpp"
#include <chart_api/chart/layer_catalogue.hpp>
#include <chart_api/chart/panels.hpp>

namespace chart::app {

inline ProviderLayers initialProviderLayers(const Options& options) {
    if (options.basemapOnly) return {};
    return {options.sources.selectedProviders(), options.portrayal == Portrayal::noaa};
}

const char* safetyLabel(SafetyField field);
std::string_view paletteLabel(chart::ChartPalette palette);

// Sampled on the main thread. Formatting never calls the loader, SDL or the renderer.
struct StatusContext {
    const View& view;
    const ActivePlan& plan;
    std::string_view inspection;
    bool menuOpen{};
    bool chartsEmpty{};
    bool worldOverview{};
    bool reliefActive{};
    bool reliefEnabled{};
    bool offline{};
    bool profile{};
    Activity activity{};
    const ChartStackEntry* centerChart{};
    const ChartQuilt* quilt{};
};

// Owned by the main thread. These values persist across presentation frames.
struct ViewerStatus {
    struct {
        ChartDisplay display;
        ProviderLayers providers;
        ReliefStyle reliefStyle;
    } layers;
    ProviderLayers initialProviders;
    ChartPalette palette{ChartPalette::day};
    std::optional<ChartPalette> pendingPalette;
    SafetyConfiguration requestedSafety;
    SafetyPreparationStatus safetyStatus;
    std::optional<SafetyField> safetyInput;
    std::string safetyText, safetyError;
    bool finished{};
    bool rasterPending{};
    bool official{};
    bool reliefReady{true};
    bool normalizedRegionalResident{};
    bool draftAvailable{};
    std::size_t reliefLimited{};
    std::size_t gpuLimitedRelief{};
    std::size_t gpuLimitedTiles{};
    LoadProgress progress;
    ChartMemoryStatus chartMemory;
    bool diskCacheOverBudget{};
    std::string error;

    [[nodiscard]] bool customSafety() const;
    [[nodiscard]] StatusContent content(const StatusContext& context) const;
};

} // namespace chart::app
