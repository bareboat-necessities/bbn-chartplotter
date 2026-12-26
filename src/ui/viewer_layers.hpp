/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart_layers.hpp"
#include "downloader/chart_provider.hpp"
#include "ui/layer_menu.hpp"
#include "ui/magnification.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace chart::app {

struct ProviderLayers {
    ChartProviderSelection charts{0};
    bool noaaTiles{};

    bool operator==(const ProviderLayers&) const = default;
};

inline std::string_view providerLabel(ChartProvider provider) {
    switch (provider) {
    case ChartProvider::local: return "Local ENC files";
    case ChartProvider::usace: return "US inland (USACE)";
    case ChartProvider::elwis: return "German inland (ELWIS)";
    case ChartProvider::brasil: return "Brazil raster";
    case ChartProvider::peru: return "Peru raster";
    case ChartProvider::openseamap: return "OpenSeaMap (OSEA)";
    case ChartProvider::cm93: return "C-MAP CM93";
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
    TerrainLayerOption{&chart::ReliefStyle::showAids, "--relief-aids", "Buoys and lighthouses"},
};

inline constexpr std::uint64_t terrainModeStart = std::uint64_t{1} << 48;
inline constexpr std::uint64_t nauticalLayerId = terrainModeStart - 1;
inline constexpr std::uint64_t terrainLayerStart = terrainModeStart + terrainModes.size();
inline constexpr std::uint64_t terrainSettingStart = terrainLayerStart + terrainLayers.size();

struct LayerMenuOptions {
    ProviderLayers initialProviders;
    bool basemapOnly{};
    bool localInputs{};
    bool importedCm93{};
    bool reliefEnabled{true};
    bool offline{}; // Of the pack manager.
    bool customCache{}; // Commands on the screen need --cache-dir.
};

// Applied settings. LayerMenuModel owns the draft until the user presses Apply.
struct ViewerLayers {
    ChartDisplay display;
    ProviderLayers providers;
    ReliefStyle reliefStyle;
    bool showUnits{true};
    bool showZoom{true};
    bool graticule{true};
    bool nightShadow{true};
    bool tides{}, currents{};
    bool geoPanel{}, landLine{}, depths{};
    bool compass{true}, gps{true}, ownship{true}, follow{}, predictor{}, headingLine{}, accuracy{}, outline{}, lookAhead{};
    bool measure{};
    Magnification magnification{};

    [[nodiscard]] std::vector<LayerMenuEntry> entries(const LayerMenuOptions& options) const;
    void apply(std::span<const LayerVisibilityChange> changes, const View& view);
    bool operator==(const ViewerLayers&) const = default;
};

} // namespace chart::app
