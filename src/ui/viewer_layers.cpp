/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include <chart_api/chart/language.hpp>
#include "viewer_layers.hpp"
#include <chart_api/chart/camera.hpp>

#include <algorithm>
#include <string>

namespace chart::app {
namespace {
constexpr auto vesselId = nauticalLayerId - 100;
struct Switch { const char* name; bool ViewerLayers::*field; };
constexpr Switch switches[]{
    {"Tide stations", &ViewerLayers::tides}, {"Current stations", &ViewerLayers::currents},
#ifdef CHART_API_HAS_FEATURE_DATABASE
    {"Geographic information", &ViewerLayers::geoPanel}, {"Nearest land", &ViewerLayers::landLine},
    {"Chart depths", &ViewerLayers::depths},
#endif
    {"Compass", &ViewerLayers::compass}, {"GPS status", &ViewerLayers::gps},
    {"Own vessel", &ViewerLayers::ownship}, {"Follow vessel", &ViewerLayers::follow},
    {"6 minute course", &ViewerLayers::predictor}, {"Heading line", &ViewerLayers::headingLine},
    {"Accuracy circle", &ViewerLayers::accuracy}, {"Vessel outline", &ViewerLayers::outline},
    {"Look ahead", &ViewerLayers::lookAhead}, {"Measure distance", &ViewerLayers::measure},
    {"Weather", &ViewerLayers::weather}};
constexpr auto unitsId = nauticalLayerId - 1;
constexpr auto zoomId = nauticalLayerId - 2;
constexpr auto graticuleId = nauticalLayerId - 3;
constexpr auto nightShadowId = nauticalLayerId - 4;
constexpr auto buttonSizeId = nauticalLayerId - 5;
constexpr auto symbolSizeId = nauticalLayerId - 6;
constexpr auto magnificationId = nauticalLayerId - 7;
constexpr auto graticuleFrameId = nauticalLayerId - 8;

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

} // namespace

std::vector<LayerMenuEntry> ViewerLayers::entries(const LayerMenuOptions& options) const {
    std::vector<chart::LayerMenuEntry> entries;
    entries.reserve(4 + activeChartProviders.size() + builtInLayers.size() + terrainModes.size() +
                    terrainLayers.size() + terrainSettings.size());
    entries.push_back({nauticalLayerId, "Nautical charts", display.showsNautical(), true});
    for (const auto& entry : builtInLayers) {
        // Group the provider switches below the two master switches.
        if (entry.layer == ChartLayer::areas && !options.basemapOnly) {
            const auto addProvider = [&](ChartProvider provider) {
                entries.push_back({.id = providerLayerId(provider), .label = std::string(providerLabel(provider)),
                    .visible = providers.charts.contains(provider),
                    .notifyWhenHidden = options.initialProviders.charts.contains(provider)});
            };
            for (const auto provider : activeChartProviders) {
                // Nothing can be downloaded for CM93, so its switch needs an import.
                if (provider != ChartProvider::cm93 || options.importedCm93) addProvider(provider);
            }
            if (options.localInputs) addProvider(ChartProvider::local);
            entries.push_back({.id = noaaTilesLayerId, .label = "NOAA online tiles",
                .visible = providers.noaaTiles, .notifyWhenHidden = options.initialProviders.noaaTiles});
        }
        if (entry.layer == chart::ChartLayer::relief && !options.reliefEnabled) continue;
        const chart::ChartDisplay withoutLayer{.layers = chart::allChartLayers & ~chart::layerBit(entry.layer)};
        entries.push_back({entry.id(), std::string(entry.label), (display.layers & chart::layerBit(entry.layer)) != 0,
                           withoutLayer.inspecting()});
    }
    if (options.reliefEnabled) {
        for (std::size_t i = 0; i < terrainModes.size(); ++i) {
            const auto& mode = terrainModes[i];
            entries.push_back({terrainModeStart + i, std::string(mode.label),
                               reliefStyle.mode == mode.mode, false, terrainModeStart});
        }
        for (std::size_t i = 0; i < terrainLayers.size(); ++i) {
            const auto& layer = terrainLayers[i];
            entries.push_back({terrainLayerStart + i, std::string(layer.label), reliefStyle.*(layer.enabled)});
        }
        for (std::size_t i = 0; i < terrainSettings.size(); ++i) {
            const auto& setting = terrainSettings[i];
            entries.push_back({.id = terrainSettingStart + i, .label = std::string(setting.label),
                .number = chart::LayerMenuNumber{reliefStyle.*(setting.value), setting.minimum, setting.maximum,
                                                setting.step, setting.precision, std::string(setting.unit)}});
        }
    }
    const auto size = [&](std::uint64_t id, const char* label, double value) {
        entries.push_back({.id = id, .label = label, .number = chart::LayerMenuNumber{
            float(value * 100), 100, float(maximumMagnification * 100), 25, 0, "%"}});
    };
    size(magnificationId, "Magnification", magnification.factor);
    size(symbolSizeId, "Chart symbol size", magnification.symbolSize());
    size(buttonSizeId, "Button size", magnification.buttonSize());
    entries.push_back({.id = graticuleId, .label = "Coordinate grid", .visible = graticule, .notifyWhenHidden = false});
    entries.push_back({.id = graticuleFrameId, .label = "Coordinate frame", .visible = graticuleFrame, .notifyWhenHidden = false});
    entries.push_back({.id = nightShadowId, .label = "Night shadow", .visible = nightShadow, .notifyWhenHidden = false});
    entries.push_back({.id = unitsId, .label = "Sounding units", .visible = showUnits, .notifyWhenHidden = false});
    entries.push_back({.id = zoomId, .label = "Overzoom", .visible = showZoom, .notifyWhenHidden = false});
    for (std::size_t i = 0; i < std::size(switches); ++i)
        entries.push_back({.id = vesselId + i, .label = switches[i].name,
            .visible = this->*switches[i].field, .notifyWhenHidden = false,
            .tool = switches[i].field == &ViewerLayers::measure});
    for (auto& entry : entries) entry.label = ui::tr(entry.label);
    return entries;
}

void ViewerLayers::apply(std::span<const LayerVisibilityChange> changes, const View& view) {
    // The other sizes follow a new magnification, unless they change with it.
    const auto factor = std::ranges::find(changes, magnificationId, &LayerVisibilityChange::id);
    if (factor != changes.end() && factor->number) magnification = {*factor->number / 100.};
    for (const auto& change : changes) {
        if (change.id == magnificationId) continue;
        if (change.number && change.id == symbolSizeId) { magnification.symbols = *change.number / 100.; continue; }
        if (change.number && change.id == buttonSizeId) { magnification.buttons = *change.number / 100.; continue; }
        if (change.id >= vesselId && change.id < vesselId + std::size(switches)) {
            this->*switches[change.id - vesselId].field = change.visible;
            continue;
        }
        if (change.id == graticuleId) { graticule = change.visible; continue; }
        if (change.id == graticuleFrameId) { graticuleFrame = change.visible; continue; }
        if (change.id == nightShadowId) { nightShadow = change.visible; continue; }
        if (change.id == unitsId) { showUnits = change.visible; continue; }
        if (change.id == zoomId) { showZoom = change.visible; continue; }
        if (change.id == noaaTilesLayerId) {
            providers.noaaTiles = change.visible;
            continue;
        }
        if (const auto provider = providerForLayer(change.id)) {
            providers.charts.set(*provider, change.visible);
            continue;
        }
        if (change.id == nauticalLayerId) {
            display.nautical = change.visible;
            if (change.visible && !(display.layers & chart::nauticalChartLayers)) {
                display.layers |= chart::nauticalChartLayers;
            }
            continue;
        }
        if (change.number && change.id >= terrainSettingStart &&
            change.id < terrainSettingStart + terrainSettings.size()) {
            reliefStyle.*(terrainSettings[change.id - terrainSettingStart].value) = *change.number;
            continue;
        }
        if (change.id >= terrainLayerStart && change.id < terrainSettingStart) {
            reliefStyle.*(terrainLayers[change.id - terrainLayerStart].enabled) = change.visible;
            continue;
        }
        if (change.id >= terrainModeStart && change.id < terrainLayerStart) {
            if (change.visible) {
                reliefStyle.mode = terrainModes[change.id - terrainModeStart].mode;
                if (reliefStyle.mode == chart::ReliefPresentation::standard) {
                    display.layers &= ~chart::layerBit(chart::ChartLayer::relief);
                } else {
                    display.layers |= chart::layerBit(chart::ChartLayer::relief);
                }
            }
            continue;
        }
        const auto layer = std::ranges::find(builtInLayers, change.id, &BuiltInLayer::id);
        if (layer == builtInLayers.end()) continue;
        const auto bit = chart::layerBit(layer->layer);
        if (change.visible && layer->layer == chart::ChartLayer::relief &&
            !chart::usesRelief(view)) {
            reliefStyle.mode = chart::ReliefPresentation::exploration;
        }
        if (change.visible) display.layers |= bit;
        else display.layers &= ~bit;
    }
}

} // namespace chart::app
