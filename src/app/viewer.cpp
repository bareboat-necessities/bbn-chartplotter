/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/viewer.hpp"
#include "app/viewer_interaction.hpp"
#include "app/viewer_status.hpp"
#include "app/cached_coverage_overlay.hpp"
#include "app/layer_menu.hpp"
#include "app/chart_piano.hpp"
#include "app/noaa_view_loader.hpp"
#include "app/palette_loader.hpp"
#include "app/selection_inspector.hpp"
#include "app/touch_crosshair.hpp"
#include "charts/basemap_runtime.hpp"
#include "scheduler/worker_pool.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/terrain_canvas.hpp"
#include "terrain/terrain_trace.hpp"
#include "util/png_snapshot.hpp"

#include <SDL_vulkan.h>
#include <gdal.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace chart::app {

namespace {

chart::ChartPalette nextPalette(chart::ChartPalette palette) {
    switch (palette) {
    case chart::ChartPalette::day: return chart::ChartPalette::dusk;
    case chart::ChartPalette::dusk: return chart::ChartPalette::night;
    case chart::ChartPalette::night: break;
    }
    return chart::ChartPalette::day;
}

double metresPerDrawablePixel(SDL_Window* window, chart::View view, Point logical) {
    int width{}, height{};
    SDL_Vulkan_GetDrawableSize(window, &width, &height);
    if (width <= 0 || height <= 0 || logical.x <= 0 || logical.y <= 0) return view.metersPerPixel;
    return view.metersPerPixel * std::min(logical.x / width, logical.y / height);
}

void refreshLayerMenu(chart::LayerMenu& layerMenu, const Options& options,
                      const ViewerStatus& status, const chart::ReliefStyle& reliefStyle) {
    const auto& display = status.display;
    std::vector<chart::LayerMenuEntry> entries;
    entries.reserve(3 + activeChartProviders.size() + builtInLayers.size() + terrainModes.size() +
                    terrainLayers.size() + terrainSettings.size());
    entries.push_back({nauticalLayerId, "Nautical charts", display.showsNautical(), true});
    for (const auto& entry : builtInLayers) {
        // Group the provider switches below the two master switches.
        if (entry.layer == ChartLayer::areas && !options.basemapOnly) {
            const auto addProvider = [&](ChartProvider provider) {
                entries.push_back({.id = providerLayerId(provider), .label = std::string(providerLabel(provider)),
                    .visible = status.providers.charts.contains(provider),
                    .notifyWhenHidden = status.initialProviders.charts.contains(provider)});
            };
            for (const auto provider : activeChartProviders) addProvider(provider);
            if (!options.sources.localInputs.empty()) addProvider(ChartProvider::local);
            entries.push_back({.id = noaaTilesLayerId, .label = "NOAA online tiles",
                .visible = status.providers.noaaTiles, .notifyWhenHidden = status.initialProviders.noaaTiles});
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
    layerMenu.setEntries(entries);
}

// The main thread owns the event loop and every SDL and Vulkan operation.
// Objects borrowed here live in show(), so the loaders join before the renderer
// and window are destroyed even if an event or a draw throws.
struct ViewerState {
    const Options& options;
    chart::WorkerPool& preparation;
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)>& window;
    const std::filesystem::path& frameCaptureDirectory;
    const StartupPlan& startup;
    Interaction& interaction;
    std::list<std::shared_ptr<const chart::Chart>>& charts;
    chart::ChartActivation& activation;
    std::vector<chart::Bounds>& bounds;
    chart::Renderer& renderer;
    bool basemapEnabled;
    chart::BasemapRuntime& basemap;
    chart::SelectionInspector& inspector;
    chart::TouchCrosshair& crosshair;
    chart::LayerMenu& layerMenu;
    ChartPiano& piano;
    ViewerStatus& status;
    chart::ReliefStyle& reliefStyle;
    chart::BackgroundLoader& loader;
    chart::CachedCoverageOverlay& cacheCoverage;
    std::optional<chart::TerrainCanvas>& terrain;
    std::optional<chart::NoaaViewLoader>& noaa;

    std::optional<Point> stackCenter{};
    bool rasterKeys{true};
    bool running = true;
    bool dirty = true;
    bool moved = false;
    bool initialReady = false;
    bool followViewport = startup.followViewport;
    bool reportedRasterError = false;
    bool originalRaster = false;
    std::chrono::steady_clock::time_point nextReliefMemoryReport = std::chrono::steady_clock::time_point::min();
    bool draftSettled = true;
    bool terrainTransitionPending = false;
    bool firstDraftFrameLogged = false;
    bool firstDetailFrameLogged = false;
    bool firstRegionalContributionLogged = false;
    bool firstSettledFrameLogged = false;
    std::optional<std::chrono::steady_clock::time_point> reliefEntered{};
    // Without desired charts every resident chart is drawn, so the initial plan is current.
    bool planStale = false;
    std::optional<std::uint64_t> reportedGeneration{};
    bool activeChartsChanged = false;
    std::map<std::string, std::string, std::less<>> coverageLimits{};
    const int targetFrames = std::max(1, options.frames);
    int presented = 0;
    std::string title{};
    std::optional<chart::NoaaSession> lastSaved = startup.saved;
    bool reportedSaveError = false;
    bool discoveredInventory = false;
    // Chart vertices hold palette tokens, so a palette change only swaps the
    // renderer's symbol atlas and token colors. No chart is rebuilt or re-uploaded.
    std::optional<chart::PaletteLoader> paletteLoader{};
    std::optional<std::tuple<Point, double, bool, chart::ChartPalette>> attributionLayout{};
    static constexpr auto attributionId = std::numeric_limits<chart::OverlayId>::max();
    bool inspectingVisibility = false;
    std::uint64_t terrainTraceFrame{}, capturedFrames{};

    ChartViewport chartViewport(View view, Point logical) const {
        auto result = noaaViewport(view, logical);
        if (result.meshViewport) result.meshViewport->metresPerPixel = metresPerDrawablePixel(window.get(), view, logical);
        result.quilt = piano.quilt();
        return result;
    }

    void reportBasemap() const {
        const auto report = renderer.visibilityReport();
        std::clog << basemap.profileReport() << " | GPU bytes " << report.basemapGpuBytes
                  << " | presented pages " << report.visibleBasemapPages
                  << " | GPU-limited pages " << report.resourceLimitedBasemapPages << '\n';
    }

    void rememberView(bool closing = false) {
        if (!startup.nativeSession) return;
        const auto view = interaction.view();
        const auto viewport = chart::viewportBounds(view, windowSize(window.get()));
        chart::NoaaSession session{view, {}};
        bool hasProviderCoverage = false;
        // The charts drawn for this view, not fallbacks or other resident charts.
        for (const auto& [chart, role] : activation.plan().charts) {
            if (role == chart::ChartRole::fallback) continue;
            const auto& entry = *chart;
            const auto& bounds = entry.bounds;
            const double shift = std::round((view.center.x - bounds.center().x) / chart::worldWidth) * chart::worldWidth;
            if (viewport.intersects({bounds.west + shift, bounds.south, bounds.east + shift, bounds.north})) {
                if (entry.id().find(':') != std::string::npos) {
                    hasProviderCoverage = true;
                    continue;
                }
                session.cells.push_back(entry.name);
                if (session.cells.size() == chart::maxNoaaSessionCells) break;
            }
        }
        if (session.cells.empty() && !hasProviderCoverage) {
            if (!closing || !lastSaved) return;
            // Replacement charts may still be preparing when the window closes.
            // Save the current camera with the last confirmed restart hints.
            session.cells = lastSaved->cells;
        }
        std::ranges::sort(session.cells);
        if (lastSaved && view.center.x == lastSaved->view.center.x && view.center.y == lastSaved->view.center.y &&
            view.metersPerPixel == lastSaved->view.metersPerPixel && view.rotation == lastSaved->view.rotation &&
            view.tilt == lastSaved->view.tilt && session.cells == lastSaved->cells) return;
        try {
            chart::writeNoaaSession(options.sources.cacheDirectory, session);
            lastSaved = std::move(session);
        } catch (const std::exception& failure) {
            if (!reportedSaveError) {
                std::cerr << "Could not save NOAA view: " << failure.what() << '\n';
                reportedSaveError = true;
            }
        }
    }

    void updateAttribution(bool visible, Point logical, bool community) {
        if (!visible) {
            if (attributionLayout) {
                renderer.applyUiBatch({{}, {attributionId}});
                attributionLayout.reset();
                dirty = true;
            }
            return;
        }
        const Point position{8, logical.y - (crosshair.enabled() ? 109 : 14) - piano.height()};
        const auto maxWidth = logical.x - 16;
        const auto layout = std::tuple{position, maxWidth, community, status.palette};
        if (attributionLayout == layout) return;
        const auto ink = community && status.palette == chart::ChartPalette::day
            ? chart::color(28, 45, 56) : chart::color(246, 249, 252);
        auto result = renderer.applyUiBatch({{{attributionId,
            chart::OverlayAnnotation{position, community && logical.x >= 520 ?
                                     "© OpenStreetMap contributors · ODbL · OpenSeaMap · Depths unknown" :
                                     community ? "© OpenStreetMap · ODbL · Depths unknown" :
                                     logical.x >= 240 ? "© OpenStreetMap contributors · ODbL" :
                                     "© OpenStreetMap · ODbL", true, maxWidth},
            {ink, chart::color(8, 18, 24, 232), 1, 11},
            {.pickable = false, .zOrder = 89}}}, {}});
        if (result.rejected.empty()) {
            attributionLayout = layout;
            dirty = true;
        }
    }

    void cyclePalette() {
        const auto next = nextPalette(status.pendingPalette.value_or(status.palette));
        if (next == status.palette) {
            status.pendingPalette.reset();
            return;
        }
        if (charts.empty() && !startup.expectInitialCharts && !followViewport) {
            status.pendingPalette.reset();
            status.palette = next;
            renderer.setBasemapPalette(status.palette);
            dirty = true;
            return;
        }
        if (!paletteLoader) {
            const auto event = SDL_RegisterEvents(1);
            if (event == static_cast<Uint32>(-1)) {
                throw std::runtime_error("Could not register palette events");
            }
            paletteLoader.emplace(options.sources.cacheDirectory, options.sources.catalogue, event);
        }
        status.pendingPalette = next;
        paletteLoader->request(next);
    }

    bool handleDisplayInput(const SDL_Event& event) {
        if (event.type != SDL_KEYDOWN || event.key.repeat) return false;
        const auto key = event.key.keysym.sym;
        if (key == SDLK_o && options.sources.meshRequest.rasterScaling != chart::RasterScaling::original) {
            originalRaster = !originalRaster;
            renderer.showOriginalRaster(originalRaster);
            std::clog << "KAP display " << (originalRaster ? "original" : "filtered when available") << '\n';
        } else if (key == SDLK_u) {
            constexpr std::array next{chart::SoundingUnit::feet, chart::SoundingUnit::fathoms,
                                      chart::SoundingUnit::metres};
            status.display.soundingUnit = next[static_cast<std::size_t>(status.display.soundingUnit)];
        } else if (key == SDLK_d && !status.official) {
            constexpr std::array next{chart::DeclutterMode::overview, chart::DeclutterMode::full,
                                      chart::DeclutterMode::standard};
            status.display.visibility.mode = next[static_cast<std::size_t>(status.display.visibility.mode)];
        } else {
            return false;
        }
        renderer.setChartDisplay(status.display);
        dirty = true;
        return true;
    }

    bool handleSafetyInput(const SDL_Event& event) {
        const auto key = event.type == SDL_KEYDOWN ? event.key.keysym.sym : SDLK_UNKNOWN;
        if (initialReady && followViewport && !status.official &&
            (key == SDLK_F7 || key == SDLK_F8) && !event.key.repeat) {
            status.safetyInput = key == SDLK_F7 ? SafetyField::contour : SafetyField::depth;
            status.safetyText.clear();
            status.safetyError.clear();
            SDL_StartTextInput();
        } else if (!status.safetyInput) {
            return false;
        } else if (event.type == SDL_TEXTINPUT) {
            for (const char character : std::string_view(event.text.text)) {
                if (status.safetyText.size() < 20 && ((character >= '0' && character <= '9') || character == '.')) {
                    status.safetyText.push_back(character);
                }
            }
            status.safetyError.clear();
        } else if (key == SDLK_ESCAPE) {
            status.safetyInput.reset();
            SDL_StopTextInput();
        } else if (key == SDLK_BACKSPACE) {
            if (!status.safetyText.empty()) status.safetyText.pop_back();
            status.safetyError.clear();
        } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
            try {
                const auto field = *status.safetyInput;
                const auto value = depth(status.safetyText, safetyLabel(field));
                auto& portrayal = status.requestedSafety.portrayal;
                if (field == SafetyField::contour && !portrayal.two_shades.value_or(true) &&
                    (value < portrayal.shallow_contour.value_or(0) ||
                     value > portrayal.deep_contour.value_or(std::numeric_limits<double>::infinity()))) {
                    throw std::invalid_argument("Safety contour must be between the shallow and deep contours");
                }
                auto& current = field == SafetyField::contour ? portrayal.safety_contour : portrayal.safety_depth;
                if (current != value || status.safetyStatus.state == chart::SafetyPreparationState::failed) {
                    current = value;
                    ++status.requestedSafety.revision;
                    status.safetyStatus = {status.requestedSafety, status.safetyStatus.effective, chart::SafetyPreparationState::pending,
                                    0, 0, {}, {}, {}};
                    loader.requestSafety(status.requestedSafety, chartViewport(interaction.view(), windowSize(window.get())));
                }
                status.safetyInput.reset();
                SDL_StopTextInput();
            } catch (const std::invalid_argument& failure) {
                status.safetyError = failure.what();
            }
        } else if (key == SDLK_UNKNOWN) {
            return false;
        }
        dirty = true;
        return true;
    }

    void handle(const SDL_Event& event) {
        // Keep diagnostics reachable while a modal panel owns key input.
        const auto size = windowSize(window.get());
        if (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_F9 && !event.key.repeat) {
            int x{}, y{};
            SDL_GetMouseState(&x, &y);
            renderer.inspectVisibility({x - size.x * 0.5, size.y * 0.5 - y});
            inspectingVisibility = true;
            dirty = true;
            return;
        }
        const auto menuWasOpen = layerMenu.open();
        if (!menuWasOpen && handleSafetyInput(event)) return;
        layerMenu.setViewport(size);
        if (layerMenu.handle(event)) {
            interaction.cancelGesture();
            if (!menuWasOpen && layerMenu.open()) {
                crosshair.cancelGesture();
                piano.cancel();
            }
            const auto previous = status.display;
            const auto previousProviders = status.providers;
            const auto previousReliefStyle = reliefStyle;
            for (const auto& change : layerMenu.takeChanges()) {
                if (change.id == noaaTilesLayerId) {
                    status.providers.noaaTiles = change.visible;
                    continue;
                }
                if (const auto provider = providerForLayer(change.id)) {
                    status.providers.charts.set(*provider, change.visible);
                    continue;
                }
                if (change.id == nauticalLayerId) {
                    status.display.nautical = change.visible;
                    if (change.visible && !(status.display.layers & chart::nauticalChartLayers)) {
                        status.display.layers |= chart::nauticalChartLayers;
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
                            status.display.layers &= ~chart::layerBit(chart::ChartLayer::relief);
                        } else {
                            status.display.layers |= chart::layerBit(chart::ChartLayer::relief);
                        }
                    }
                    continue;
                }
                const auto layer = std::ranges::find(builtInLayers, change.id, &BuiltInLayer::id);
                if (layer == builtInLayers.end()) continue;
                const auto bit = chart::layerBit(layer->layer);
                if (change.visible && layer->layer == chart::ChartLayer::relief &&
                    !chart::usesRelief(interaction.view())) {
                    reliefStyle.mode = chart::ReliefPresentation::exploration;
                }
                if (change.visible) status.display.layers |= bit;
                else status.display.layers &= ~bit;
            }
            if (status.display != previous || reliefStyle != previousReliefStyle || status.providers != previousProviders) {
                refreshLayerMenu(layerMenu, options, status, reliefStyle);
                renderer.setChartDisplay(status.display);
                if (reliefStyle != previousReliefStyle) interaction.setReliefStyle(reliefStyle);
                if (status.providers.charts != previousProviders.charts) {
                    if (!piano.quilt()->reference.empty() && !status.providers.charts.includesCell(piano.quilt()->reference)) {
                        piano.releaseReference();
                    }
                    // Hide resident charts immediately. Recompute coverage to reveal
                    // other providers that were previously obscured or not selected.
                    updateActiveCharts();
                    followViewport = true;
                    const auto view = chart::presentationView(interaction.view(), status.display);
                    loader.requestViewport(chartViewport(view, size), status.providers.charts);
                }
                if (crosshair.enabled()) crosshair.invalidate(renderer, inspector, true);
                else inspector.clear(renderer);
            }
            dirty = true;
            return;
        }
        if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) dirty = true;
        const auto previousQuilt = piano.quilt();
        // A pinch or drag that started on the map remains a map gesture,
        // even if its next finger lands on a piano key.
        const bool joinMap = interaction.navigating() && (event.type == SDL_FINGERDOWN ||
            event.type == SDL_MOUSEBUTTONDOWN);
        const auto input = joinMap ? ChartPiano::Input{} :
            piano.handle(event, interaction.view().center);
        if (input.consumed) {
            interaction.cancelGesture();
            if (previousQuilt != piano.quilt()) {
                interaction.useChartScale(input.scale);
                moved = true;
                if (crosshair.enabled()) crosshair.invalidate(renderer, inspector, true);
                else inspector.clear(renderer);
                updateActiveCharts();
            }
            dirty = true;
            return;
        }
        crosshair.setViewport(size);
        if (crosshair.handle(event, renderer, inspector)) {
            interaction.cancelGesture();
            dirty = true;
            return;
        }
        if (handleDisplayInput(event)) {
            crosshair.invalidate(renderer, inspector, false);
            return;
        }
        const auto previousScale = interaction.view().metersPerPixel;
        switch (interaction.handle(event)) {
        case Interaction::Action::quit:
            running = false;
            break;
        case Interaction::Action::palette:
            cyclePalette();
            dirty = true;
            break;
        case Interaction::Action::resize:
            renderer.resize();
            crosshair.invalidate(renderer, inspector, true);
            dirty = true;
            break;
        case Interaction::Action::navigate:
            piano.cancel();
            if ((previousScale != interaction.view().metersPerPixel ||
                 (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_HOME)) &&
                piano.releaseReference()) updateActiveCharts();
            crosshair.invalidate(renderer, inspector, true);
            moved = true;
            [[fallthrough]];
        case Interaction::Action::redraw:
            dirty = true;
            break;
        case Interaction::Action::pick:
            if (!crosshair.enabled()) inspector.select(renderer, interaction.pickPosition());
            dirty = true;
            break;
        case Interaction::Action::nextPick:
            if (!crosshair.enabled()) inspector.next(renderer);
            dirty = true;
            break;
        case Interaction::Action::clearPick:
            inspector.clear(renderer);
            crosshair.invalidate(renderer, inspector, true);
            dirty = true;
            break;
        case Interaction::Action::associations:
            if (inspector.moreAssociations()) crosshair.refreshInspection();
            dirty = true;
            break;
        case Interaction::Action::none:
            break;
        }
    }

    struct UploadState {
        bool chartGeometryBlocked;
        bool rasterUploadBlocked;
    };

    UploadState pumpEvents() {
        SDL_Event event{};
        // The worker wakes this loop when a chart or progress update is ready.
        const bool visible = (SDL_GetWindowFlags(window.get()) & SDL_WINDOW_MINIMIZED) == 0;
        const bool chartGeometryBlocked = visible && renderer.chartGeometryUploadPending();
        const bool rasterUploadBlocked = visible && renderer.visibilityReport().resourceLimitedRasterPages != 0;
        if (!dirty || !visible) {
            const chart::terrain_trace::Scope trace("canvas_event_wait");
            const bool basemapPending = !basemap.settled();
            if (crosshair.waiting() || !status.finished || status.rasterPending || status.reliefLimited || !draftSettled ||
                terrainTransitionPending ||
                chartGeometryBlocked || rasterUploadBlocked ||
                basemapPending || (visible && ((basemapEnabled && !renderer.basemapViewReady()) || status.gpuLimitedRelief)) ||
                (startup.batchMode && (!status.reliefReady || !draftSettled))) {
                const auto waitMs = terrainTransitionPending ? 16 : crosshair.waiting() || basemapPending ? 40 : 250;
                if (SDL_WaitEventTimeout(&event, waitMs)) {
                    handle(event);
                }
            } else if (const bool refreshTerrain = visible && terrain &&
                           chart::usesRelief(chart::presentationView(interaction.view(), status.display));
                       basemapEnabled || refreshTerrain) {
                if (SDL_WaitEventTimeout(&event, refreshTerrain ? 2000 : 4000)) handle(event);
            } else if (SDL_WaitEvent(&event)) {
                handle(event);
            } else {
                throw std::runtime_error(SDL_GetError());
            }
        }
        while (SDL_PollEvent(&event)) {
            handle(event);
        }
        return {chartGeometryBlocked, rasterUploadBlocked};
    }

    void updateActiveCharts(bool centerOnly = false) {
        const auto center = interaction.view().center;
        // With only recovered or explicitly loaded charts, there is no
        // catalogue selection to publish a new stack after a camera move.
        if (!activation.following()) stackCenter = center;
        const auto previous = piano.quilt();
        auto stack = startup.batchMode ? std::vector<ChartStackEntry>{} :
            activation.centerStack(center, status.providers.charts);
        if (!rasterKeys) {
            std::erase_if(stack, [](const auto& key) { return rasterIdentity(key.id); });
            if (rasterIdentity(piano.quilt()->reference)) piano.releaseReference();
        }
        if (stackCenter == center && !piano.quilt()->reference.empty() &&
            std::ranges::find(stack, piano.quilt()->reference, &ChartStackEntry::id) == stack.end()) {
            piano.releaseReference();
        }
        const bool refreshPlan = !centerOnly || previous != piano.quilt();
        if (refreshPlan) activeChartsChanged |= activation.update(status.providers.charts, *piano.quilt());
        // A superseded loader result may supply useful geometry, but must
        // never replace or clear the last displayed row of keys.
        if (!stackCenter || stackCenter == center) piano.setStack(std::move(stack), activation.plan(), center);
        if (!refreshPlan) return;
        // The renderer ignores an unchanged list, and a list it lost to
        // removeChart is restored here even if the plan looks the same.
        loader.protectDisplayedCharts(activation.plan().charts);
        const auto drawOrder = activation.plan().drawOrder();
        renderer.setActiveCharts(drawOrder);
        if (terrain) {
            std::vector<std::shared_ptr<const chart::Chart>> terrainCharts;
            terrainCharts.reserve(drawOrder.size());
            for (const auto* active : drawOrder) {
                if (active->rasterPage) continue;
                const auto owner = std::ranges::find_if(charts, [active](const auto& item) {
                    return item.get() == active;
                });
                if (owner != charts.end()) terrainCharts.push_back(*owner);
            }
            terrain->setCharts(terrainCharts);
        }
        planStale = false;
    }

    void applyLoadUpdate(LoadUpdate& update) {
        if (!update.charts.empty() || !update.retiredCells.empty() || update.desired) {
            crosshair.invalidate(renderer, inspector, false);
        }
        dirty = true;
        if (update.safety) {
            auto result = std::move(*update.safety);
            if (result.effective.revision != status.safetyStatus.effective.revision) {
                activation.activatePortrayal(result.effective.revision);
                planStale = true;
            }
            if (result.requested.revision == status.requestedSafety.revision) {
                status.safetyStatus = std::move(result);
            } else {
                status.safetyStatus.effective = std::move(result.effective);
            }
        }
        const bool firstChart = bounds.empty() && !discoveredInventory && !update.charts.empty();
        for (const auto& [item, refresh] : update.refresh) {
            if (!refresh.failure.empty()) std::clog << item << " refresh failed: " << refresh.failure << '\n';
        }
        for (const auto& cell : update.retiredCells) {
            const auto old = std::ranges::find(charts, cell, [](const auto& entry) {
                return entry->id();
            });
            if (old != charts.end()) {
                renderer.removeChart(**old);
                activation.removeResident(**old);
                charts.erase(old);
                planStale = true;
            }
        }
        for (auto& entry : update.charts) {
            if (!initialReady || firstChart) bounds.push_back(entry.bounds);
            const auto& added = charts.emplace_back(std::make_shared<const chart::Chart>(std::move(entry)));
            renderer.addChart(added);
            activation.addResident(*added);
            planStale = true;
        }
        if (update.desired) {
            coverageLimits.clear();
            const auto camera = update.desired->camera;
            if (activation.setDesired(std::move(*update.desired))) {
                if (camera) stackCenter = camera->center;
                planStale = true;
            }
        }
        for (auto& [cell, reason] : update.resourceLimits) coverageLimits.insert_or_assign(cell, std::move(reason));
        for (const auto& [cell, generation] : update.failedCells) {
            activation.markFailed(cell, generation);
            planStale = true;
        }
        for (const auto& [cell, generation] : update.resourceLimitedCells) {
            activation.markResourceLimited(cell, generation);
            planStale = true;
        }
        if (update.memory) status.chartMemory = *update.memory;
        if (update.diskCacheOverBudget) {
            if (*update.diskCacheOverBudget && !status.diskCacheOverBudget) {
                std::clog << "Disposable chart cache remains above its disk quota\n";
            }
            status.diskCacheOverBudget = *update.diskCacheOverBudget;
        }
        if ((!initialReady || firstChart) && !startup.saved && !startup.requestedView && !update.charts.empty()) {
            interaction.setHome(chart::combinedBounds(bounds), !moved);
        }
        if (update.inventoryBounds) {
            discoveredInventory = true;
            if (!startup.requestedView && !startup.saved) interaction.setHome(*update.inventoryBounds, !moved);
        }
        if (planStale) updateActiveCharts();
        if (update.progress) {
            status.progress = std::move(*update.progress);
            status.finished = false;
        }
        if (update.finished) {
            status.finished = true;
            status.error = std::move(update.error);
            rememberView();
            const auto& plan = activation.plan();
            if (plan.settled() && !plan.charts.empty() &&
                (activeChartsChanged || reportedGeneration != plan.generation)) {
                ChartStats activeStats;
                for (const auto& entry : plan.charts) activeStats.add(*entry.chart);
                activeStats.print();
                activeChartsChanged = false;
                reportedGeneration = plan.generation;
            } else if (startup.expectInitialCharts && !startup.coastlineSnapshot && !discoveredInventory &&
                       !initialReady && !moved && charts.empty() && status.error.empty()) {
                status.error = "No charts were loaded";
            }
            initialReady = true;
            if (!status.error.empty()) {
                if (startup.batchMode && !startup.optionalNauticalCoverage) {
                    throw std::runtime_error(status.error);
                }
                std::cerr << "chartplotter: " << status.error << '\n';
            }
        }
    }

    void updatePalette() {
        if (auto update = paletteLoader ? paletteLoader->take() : std::nullopt;
            update && update->palette == status.pendingPalette) {
            status.pendingPalette.reset();
            dirty = true;
            const auto prepared = std::ranges::find_if(charts, [](const auto& entry) {
                return entry->atlas != nullptr;
            });
            if (update->atlas && prepared != charts.end() && (*prepared)->atlas->layout != update->atlas->layout) {
                update->error = "its symbol layout does not match the prepared charts";
            } else if (update->atlas && !charts.empty() && prepared == charts.end()) {
                update->error = "the charts use basic portrayal, which has no palettes";
            }
            if (update->error.empty()) {
                renderer.setAtlas(*update->atlas);
                status.palette = update->palette;
                renderer.setBasemapPalette(status.palette);
                std::cout << paletteLabel(status.palette) << " palette" << std::endl;
            } else {
                std::cerr << paletteLabel(update->palette) << " palette unavailable: " << update->error << '\n';
            }
        }
    }

    struct FrameView {
        chart::View view;
        Point logical;
        bool worldOverview;
        bool reliefActive;
        bool reliefSoon;
        bool planarRelief;
        bool detailedReliefActive;
    };

    FrameView updateView() {
        const chart::View view = chart::presentationView(interaction.view(), status.display);
        const auto logical = windowSize(window.get());
        if (basemap.update(view, logical, metresPerDrawablePixel(window.get(), view, logical))) {
            renderer.setBasemap(basemap.renderSet());
            dirty = true;
        }
        dirty |= cacheCoverage.update(renderer, view, logical, !options.basemapOnly && !status.display.inspecting(),
                                      status.providers.charts);
        dirty |= cacheCoverage.updatePeruHints(renderer, view, logical,
            !options.sources.offline && !options.basemapOnly && !startup.batchMode &&
            status.display.showsNautical() && !status.display.inspecting() &&
            status.providers.charts.contains(chart::ChartProvider::peru));
        const bool worldOverview = (!status.display.inspecting() || !status.display.showsNautical()) &&
                                   chart::usesWorldOverview(view, logical);
        const bool reliefAllowed = options.reliefEnabled && status.display.shows(chart::ChartLayer::relief);
        const bool reliefActive = reliefAllowed && chart::usesRelief(view);
        const bool reliefSoon = reliefAllowed && view.relief.mode == chart::ReliefPresentation::automatic &&
            view.tilt > std::max(0.0, view.relief.tiltThreshold - 15.0);
        const bool planarRelief = view.relief.mode == chart::ReliefPresentation::shaded;
        const bool detailedReliefActive = reliefActive && !worldOverview;
        if (reliefActive && !reliefEntered && (options.rendering.profile || chart::terrain_trace::enabled())) {
            reliefEntered = std::chrono::steady_clock::now();
            chart::terrain_trace::instant("terrain_presentation_started");
        }
        // A raster reference must not suppress vector charts when the renderer
        // suspends precomposed imagery in 3D or under a feature filter.
        const bool allowRaster = !status.display.inspecting() && (!reliefActive || planarRelief);
        if (!startup.batchMode) {
            if (std::exchange(rasterKeys, allowRaster) != allowRaster) {
                updateActiveCharts();
            } else if (!activation.following() && stackCenter != view.center && !charts.empty()) {
                updateActiveCharts(/*centerOnly=*/true);
            }
        }
        if (followViewport && (initialReady || moved)) {
            loader.requestViewport(chartViewport(view, logical));
        }
        return {view, logical, worldOverview, reliefActive, reliefSoon, planarRelief, detailedReliefActive};
    }

    void updateNoaa(const FrameView& camera) {
        if (!status.providers.noaaTiles || camera.worldOverview || (camera.reliefActive && !camera.planarRelief) ||
            status.display.inspecting()) {
            if (!noaa) return;
            noaa->suspend();
            if (status.official) {
                renderer.clearRaster();
                crosshair.invalidate(renderer, inspector, false);
            }
            status.rasterPending = false;
            status.official = false;
        } else if (startup.requestedView || !charts.empty() || initialReady) {
            if (!noaa) {
                const auto event = SDL_RegisterEvents(1);
                if (event == static_cast<Uint32>(-1)) throw std::runtime_error("Could not register NOAA portrayal events");
                noaa.emplace(options.sources.cacheDirectory, options.sources.offline, options.sources.refresh, event);
            }
            int drawableWidth{}, drawableHeight{};
            SDL_Vulkan_GetDrawableSize(window.get(), &drawableWidth, &drawableHeight);
            if (drawableWidth > 0 && drawableHeight > 0) {
                const auto [visibleBounds, imageWidth, imageHeight] =
                    rasterViewport(camera.view, camera.logical, drawableWidth, drawableHeight);
                if (noaa->request(visibleBounds, imageWidth, imageHeight)) {
                    status.rasterPending = true;
                }
            }
            if (auto update = noaa->take()) {
                status.rasterPending = false;
                dirty = true;
                if (update->raster) {
                    renderer.setRaster(*update->raster);
                    crosshair.invalidate(renderer, inspector, false);
                    status.official = true;
                    reportedRasterError = false;
                    if (options.frames != 0) {
                        std::cout << "Using official NOAA ENC Viewer portrayal" << std::endl;
                    }
                } else {
                    if (status.official) {
                        renderer.clearRaster();
                        crosshair.invalidate(renderer, inspector, false);
                    }
                    status.official = false;
                    if (!update->error.empty() && !reportedRasterError) {
                        std::cerr << "NOAA portrayal unavailable: " << update->error << '\n';
                        reportedRasterError = true;
                    }
                }
            }
        }
    }

    void updateTerrain(const FrameView& camera) {
        const auto chartActivity = status.rasterPending ? chart::Activity::visible : loader.activity();
        int drawableWidth{}, drawableHeight{};
        SDL_Vulkan_GetDrawableSize(window.get(), &drawableWidth, &drawableHeight);
        auto frame = terrain->update(camera.view, camera.logical, chartActivity, camera.reliefActive, camera.reliefSoon, !camera.worldOverview,
            {static_cast<double>(drawableWidth), static_cast<double>(drawableHeight)});
        const bool nowSettled = frame.surface.pending == 0;
        const bool draftChanged = std::exchange(draftSettled, nowSettled) != nowSettled;
        const bool detailChanged = std::exchange(status.reliefReady, frame.regionalReady) != frame.regionalReady;
        dirty |= startup.batchMode && camera.reliefActive && (draftChanged || detailChanged);
        // A denied download can recover without changing any visible
        // geometry. Refresh the title even if the camera stays still.
        dirty |= camera.reliefActive && status.reliefLimited != frame.resourceLimited;
        status.reliefLimited = frame.resourceLimited;
        if (camera.reliefActive && status.reliefLimited && options.rendering.profile &&
            std::chrono::steady_clock::now() >= nextReliefMemoryReport) {
            nextReliefMemoryReport = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            const auto usage = options.sources.resources->snapshot();
            std::clog << "Relief memory | height tiles deferred " << frame.surface.resourceLimited
                      << " | regional downloads deferred " << status.reliefLimited - frame.surface.resourceLimited
                      << " | CPU KiB " << usage.cpuBytes / 1024 << '/' << usage.budget.cpuBytes / 1024
                      << " | preparation KiB " << usage.temporaryBytes / 1024 << '/'
                      << usage.budget.temporaryBytes / 1024;
            if (usage.budget.sharedBytes) {
                std::clog << " | shared KiB " << (usage.cpuBytes + usage.gpuBytes) / 1024
                          << '/' << usage.budget.sharedBytes / 1024;
            }
            std::clog << '\n';
        }
        if (frame.surface.changed || draftChanged || detailChanged) {
            status.draftAvailable = !frame.surface.tiles.empty();
            renderer.setTerrainTiles(std::move(frame.surface.tiles), !nowSettled || (camera.detailedReliefActive && !status.reliefReady));
            dirty |= camera.reliefActive;
        }
        if (frame.regionalReadyChanged && reliefEntered && camera.detailedReliefActive) {
            const std::chrono::duration<double> since = std::chrono::steady_clock::now() - *reliefEntered;
            std::clog << "Relief ready after " << since.count() << " s\n";
            dirty = true;
        }
    }

    bool prepareDraw(const FrameView& camera, UploadState uploads) {
        if (!dirty && camera.reliefActive && status.gpuLimitedRelief && renderer.reliefUploadMayRetry()) {
            dirty = true;
            crosshair.invalidate(renderer, inspector, false);
        }
        if (!dirty && camera.reliefActive && renderer.terrainHierarchyMayAdvance()) dirty = true;
        if (!dirty && uploads.chartGeometryBlocked) dirty = renderer.chartGeometryUploadMayRetry();
        if (!dirty && uploads.rasterUploadBlocked) dirty = renderer.chartRasterUploadMayRetry();
        if (!dirty && basemapEnabled && !renderer.basemapViewReady()) dirty = renderer.basemapUploadMayRetry();
        dirty |= crosshair.waiting();
        if (!dirty) return false;
        piano.layout(camera.logical, crosshair.enabled() ? 96 : 0, status.palette,
            !startup.batchMode && !camera.worldOverview && !status.official && status.display.showsNautical() &&
            !layerMenu.open() && !crosshair.detailsOpen());
        if (auto batch = piano.draw()) {
            renderer.applyOverlayBatch(std::move(batch->coverage));
            if (!renderer.applyUiBatch(std::move(batch->ui)).rejected.empty()) {
                piano.layout(camera.logical, 0, status.palette, false);
                if (auto remove = piano.draw()) {
                    renderer.applyOverlayBatch(std::move(remove->coverage));
                    renderer.applyUiBatch(std::move(remove->ui));
                }
            }
        }
        const bool community = status.display.showsNautical() && std::ranges::any_of(activation.plan().charts,
            [](const auto& entry) { return chart::isCommunityChart(entry.chart->id()); });
        updateAttribution(community || (basemap.usingOsm() && (status.display.layers & chart::basemapLayers) != 0),
                          camera.logical, community);
        crosshair.setViewport(camera.logical);
        crosshair.draw(renderer, inspector);
        layerMenu.setViewport(camera.logical);
        layerMenu.draw(renderer, !startup.batchMode);
        return true;
    }

    void updateTitle(const FrameView& camera) {
        const bool checkCoverage = !status.safetyInput && status.customSafety() && status.finished &&
            status.safetyStatus.state == SafetyPreparationState::active;
        auto next = status.title({
            .view = camera.view, .plan = activation.plan(), .inspection = inspector.label(),
            .menuOpen = layerMenu.open(), .chartsEmpty = charts.empty(), .worldOverview = camera.worldOverview,
            .reliefActive = camera.reliefActive, .reliefEnabled = options.reliefEnabled,
            .offline = options.sources.offline, .profile = options.rendering.profile,
            .updatingCoverage = checkCoverage && loader.activity() == chart::Activity::visible,
        });
        if (!piano.quilt()->reference.empty()) {
            next += piano.quilt()->single ? " | Single chart " : " | Reference ";
            next += piano.quilt()->reference;
        }
        if (!piano.quilt()->hidden.empty()) next += " | Hidden charts " + std::to_string(piano.quilt()->hidden.size());
        if (title != next) {
            title = std::move(next);
            SDL_SetWindowTitle(window.get(), title.c_str());
        }
    }

    void reportVisibility(const chart::VisibilityReport& report, const ActivePlan& plan,
                          double groundMeters, bool reliefActive) {
        std::clog << "Native visibility at " << groundMeters << " ground m/px"
                  << " | target band " << plan.targetBand << " | scale " << report.scaleTiles << " tiles"
                  << " | layers " << report.layerTiles << " tiles"
                  << " | annotation ranges " << report.annotationCandidates
                  << " | strict scale " << report.scaleAnnotations
                  << " | optional scale " << report.semanticAnnotations
                  << " | sounding density " << report.soundingDensityRejected
                  << " | rendered " << report.renderedAnnotations
                  << " | mandatory " << report.mandatoryAnnotations
                  << " | annotation budget " << report.limitedAnnotations
                  << " | coverage " << report.coveredAnnotations << " annotations"
                  << " | collision " << report.collidingAnnotations << " annotations"
                  << " | date " << report.dateFeatures << " features"
                  << " | category " << report.categoryFeatures << " features"
                  << " | resource pressure " << plan.resourceLimited.size() << " cells, "
                  << report.resourceLimitedTiles << " GPU tiles, " << report.resourceLimitedRasterPages
                  << " GPU raster pages, " << report.retainedRasterDraws << " retained raster draws, "
                  << report.resourceLimitedRelief
                  << " GPU terrain tiles, " << report.resourceLimitedOverlays << " GPU overlays\n";
        std::clog << "UI layer | generation " << report.uiGeneration << " | elements " << report.uiElements
                  << " | limited " << report.resourceLimitedUi << " | rejected " << report.rejectedUiUpdates
                  << " | piano " << (!piano.enabled() ? "off" : !piano.height() ? "hidden" :
                      piano.current(interaction.view().center) ? "current" : "updating")
                  << " | layers panel " << (layerMenu.open() ? "open" : "closed")
                  << " | object details " << (crosshair.detailsOpen() ? "open" : "closed") << '\n';
        for (const auto& cell : plan.resourceLimited) {
            const auto reason = coverageLimits.find(cell);
            std::clog << "  " << cell << ' '
                      << (reason == coverageLimits.end() ? "managed resource pressure" : reason->second) << '\n';
        }
        if (!status.official) {
            std::clog << "Safety portrayal generation " << status.safetyStatus.effective.revision;
            if (status.safetyStatus.state == chart::SafetyPreparationState::pending) {
                std::clog << " | pending generation " << status.requestedSafety.revision;
            }
            if (status.safetyStatus.state == chart::SafetyPreparationState::failed) {
                std::clog << " | failed generation " << status.requestedSafety.revision;
            }
            std::clog << " | last preparation " << status.safetyStatus.elapsed.count() << " ms\n";
            for (const auto& active : plan.charts) {
                const auto& safety = active.chart->safetyPortrayal;
                if (!safety) continue;
                std::clog << "  " << active.chart->id() << " safety depth " << safety->depth
                          << " m, requested contour " << safety->requestedContour << " m, selected contour ";
                if (safety->effectiveContour) std::clog << *safety->effectiveContour << " m\n";
                else std::clog << "unavailable\n";
            }
            for (const auto& [cell, reason] : status.safetyStatus.unavailable) std::clog << "  " << cell << ' ' << reason << '\n';
        }
        if (options.sources.resources) reportResources(*options.sources.resources, preparation);
        reportBasemap();
        for (const auto& finding : renderer.visibilityFindings()) {
            std::clog << "  " << finding.cell << ' ';
            switch (finding.cause) {
            case chart::VisibilityCause::scale:
                std::clog << "tile scale cutoff " << finding.scaleLimit << " ground m/px";
                break;
            case chart::VisibilityCause::sourceScamin:
                std::clog << "producer SCAMIN 1:" << finding.scaleLimit;
                break;
            case chart::VisibilityCause::scaleMinimum:
                std::clog << "S-101 scaleMinimum 1:" << finding.scaleLimit;
                break;
            case chart::VisibilityCause::portrayalScale:
                std::clog << "portrayal scale limit 1:" << finding.scaleLimit;
                break;
            case chart::VisibilityCause::compilationScale:
                std::clog << "compilation-scale generalization at " << finding.scaleLimit << " ground m/px";
                break;
            case chart::VisibilityCause::semanticScale:
                std::clog << "semantic scale limit " << finding.scaleLimit << " ground m/px";
                break;
            case chart::VisibilityCause::displayMode:
                std::clog << "overview mode limit " << finding.scaleLimit << " ground m/px";
                break;
            case chart::VisibilityCause::worldView: std::clog << "world view generalization"; break;
            case chart::VisibilityCause::reliefView: std::clog << "relief view restrictions"; break;
            case chart::VisibilityCause::layer: std::clog << "chart layer disabled"; break;
            case chart::VisibilityCause::coverage: std::clog << "annotation under higher chart coverage"; break;
            case chart::VisibilityCause::collision: std::clog << "annotation collision"; break;
            case chart::VisibilityCause::soundingDensity: std::clog << "sounding grid selection"; break;
            case chart::VisibilityCause::hiddenParent: std::clog << "associated primary symbol hidden"; break;
            case chart::VisibilityCause::annotationBudget: std::clog << "optional annotation budget"; break;
            }
            std::clog << '\n';
        }
        if (options.rendering.profile) {
            const auto counts = renderer.resourceCounts();
            std::clog << "Terrain runtime | active=" << static_cast<int>(reliefActive)
                      << " draws=" << report.visibleDraftRelief
                      << " triangles=" << report.submittedTerrainTriangles
                      << " textures=" << counts.textures
                      << " texture_descriptor_sets=" << counts.textureDescriptorSets
                      << " terrain_textures=" << counts.terrainTextures
                      << " previous_terrain_textures=" << counts.previousTerrainTextures
                      << " retired_textures=" << counts.retiredTextures
                      << " gdal_cache_bytes=" << GDALGetCacheUsed64() << std::endl;
        }
    }

    bool draw(const FrameView& camera) {
        const auto& plan = activation.plan();
        const bool batchFrame = status.finished && !status.rasterPending && startup.batchMode && basemap.settled() && cacheCoverage.ready() &&
                                (!camera.detailedReliefActive || status.reliefReady) &&
                                (!camera.reliefActive || (draftSettled && !terrainTransitionPending));
        const bool capturing = batchFrame && presented + 1 == targetFrames && !options.snapshot.empty();
        if (capturing) {
            if (status.providers.noaaTiles && !camera.worldOverview && (!camera.reliefActive || camera.planarRelief) && !status.official &&
                !status.display.inspecting()) {
                throw std::runtime_error("Official NOAA portrayal is unavailable for the requested snapshot");
            }
        }
        const bool recordFrame = !frameCaptureDirectory.empty();
        if (capturing || recordFrame) renderer.requestSnapshot();
        const auto terrainDrawStart = camera.reliefActive ? chart::terrain_trace::now() : chart::terrain_trace::TimePoint{};
        const bool drew = renderer.draw(camera.view);
        chart::terrain_trace::duration("terrain_canvas_draw", terrainDrawStart);
        if (drew) {
            const auto snapshot = capturing || recordFrame ? renderer.takeSnapshot() : std::nullopt;
            if (recordFrame) {
                if (!snapshot) throw std::runtime_error("Vulkan did not return the requested frame readback");
                chart::terrain_trace::instant("terrain_frame_capture", {}, ++capturedFrames);
                std::ostringstream name;
                name << std::setw(8) << std::setfill('0') << capturedFrames << '.'
                     << snapshot->width << 'x' << snapshot->height << ".rgba";
                std::ofstream output(frameCaptureDirectory / name.str(), std::ios::binary);
                output.exceptions(std::ios::failbit | std::ios::badbit);
                output.write(reinterpret_cast<const char*>(snapshot->rgba.data()),
                             static_cast<std::streamsize>(snapshot->rgba.size()));
                output.close();
            }
            const bool basemapTransitioned = basemap.confirmPresentation(renderer.basemapViewReady(),
                                                                          renderer.supersededBasemapPages());
            const bool cursorChanged = crosshair.presented(renderer, inspector);
            layerMenu.presented(renderer);
            piano.presented(renderer.unavailableUi());
            const auto report = renderer.visibilityReport();
            status.normalizedRegionalResident = terrain && camera.detailedReliefActive && terrain->confirmPresentation(
                [&](chart::TerrainTileId id, const chart::HeightTile* source) {
                    return renderer.presentedTerrainTile(id, source);
                });
            const bool terrainTransitionChanged =
                std::exchange(terrainTransitionPending, report.terrainTransitionPending) != report.terrainTransitionPending;
            if (camera.reliefActive) chart::terrain_trace::instant("terrain_frame_presented", {}, report.visibleDraftRelief);
            if (reliefEntered) {
                const std::chrono::duration<double> since = std::chrono::steady_clock::now() - *reliefEntered;
                if (report.visibleDraftRelief && !firstDraftFrameLogged) {
                    chart::terrain_trace::instant("first_coarse_terrain_frame");
                    std::clog << "Relief draft first frame after " << since.count() << " s\n";
                    firstDraftFrameLogged = true;
                }
                if (!firstRegionalContributionLogged && terrain && camera.detailedReliefActive &&
                    terrain->confirmPresentation([&](chart::TerrainTileId id, const chart::HeightTile* source) {
                        return renderer.presentedTerrainTile(id, source, true);
                    })) {
                    chart::terrain_trace::instant("first_regional_contribution_frame");
                    std::clog << "Relief regional contribution first frame after " << since.count() << " s\n";
                    firstRegionalContributionLogged = true;
                }
                if (!firstSettledFrameLogged && report.visibleDraftRelief && draftSettled &&
                    !terrainTransitionPending && (!camera.detailedReliefActive || status.reliefReady)) {
                    chart::terrain_trace::instant("first_settled_terrain_frame");
                    std::clog << "Relief settled first frame after " << since.count() << " s\n";
                    firstSettledFrameLogged = true;
                }
                if (status.normalizedRegionalResident && !firstDetailFrameLogged) {
                    chart::terrain_trace::instant("first_admitted_regional_frame");
                    std::clog << "Relief detail first frame after " << since.count() << " s\n";
                    firstDetailFrameLogged = true;
                }
            }
            const auto limitedCharts = report.resourceLimitedTiles + report.resourceLimitedRasterPages;
            const bool limitsChanged = status.gpuLimitedTiles != limitedCharts || status.gpuLimitedRelief != report.resourceLimitedRelief;
            status.gpuLimitedTiles = limitedCharts;
            status.gpuLimitedRelief = report.resourceLimitedRelief;
            const bool basemapBlocked = report.resourceLimitedBasemapPages && !renderer.basemapViewReady();
            const bool basemapDegraded = basemapBlocked && !basemapTransitioned &&
                                         basemap.degradeForGpu(renderer.presentedBasemapPages());
            const bool confirmedBatchFrame = batchFrame && !basemapBlocked && !terrainTransitionPending;
            if (batchFrame && basemapBlocked) {
                if (!basemapTransitioned && !basemapDegraded) {
                    throw std::runtime_error("Degraded basemap coverage under the configured GPU memory budget");
                }
            }
            if (confirmedBatchFrame && (!plan.resourceLimited.empty() || limitedCharts)) {
                throw std::runtime_error("Degraded chart coverage under the configured memory budgets");
            }
            if (std::exchange(inspectingVisibility, false)) {
                reportVisibility(report, plan, chart::groundMetresPerPixel(camera.view), camera.reliefActive);
            }
            dirty = confirmedBatchFrame || basemapTransitioned || basemapDegraded || cursorChanged || limitsChanged ||
                    (terrainTransitionPending && !report.terrainAwaitingHierarchy) || terrainTransitionChanged;
            if (confirmedBatchFrame && ++presented == targetFrames) {
                if (capturing) {
                    if (!snapshot) {
                        throw std::runtime_error("Vulkan did not return the requested snapshot");
                    }
                    chart::writePngSnapshot(options.snapshot, *snapshot);
                    std::cout << "Saved Vulkan snapshot " << options.snapshot << " ("
                              << snapshot->width << 'x' << snapshot->height << ")\n";
                    if (options.view) {
                        const auto extent = rasterViewport(camera.view, windowSize(window.get()), snapshot->width,
                                                           snapshot->height).bounds;
                        std::cout << std::setprecision(std::numeric_limits<double>::max_digits10)
                                  << "Snapshot EPSG:3857 extent " << extent.west << ',' << extent.south
                                  << ',' << extent.east << ',' << extent.north << '\n';
                    }
                }
                if (options.frames != 0) {
                    std::cout << "Presented " << presented << " frame(s)\n";
                }
                if (options.rendering.profile) reportBasemap();
                return true;
            }
        } else {
            // Out-of-date surfaces can briefly have zero drawable extent.
            SDL_Delay(16);
        }
        return false;
    }

    void run() {
        while (running) {
            const chart::terrain_trace::Frame traceFrame(terrainTraceFrame);
            const auto uploads = pumpEvents();
            if (!running) break;
            if (inspector.update(renderer)) {
                crosshair.refreshInspection();
                dirty = true;
            }
            if (auto update = loader.take()) applyLoadUpdate(*update);
            updatePalette();
            if (SDL_GetWindowFlags(window.get()) & SDL_WINDOW_MINIMIZED) continue;

            const auto camera = updateView();
            updateNoaa(camera);
            if (terrain) {
                updateTerrain(camera);
                if (dirty && camera.reliefActive && !status.draftAvailable && renderer.prepareDrawable()) {
                    // Pipeline creation overlaps coarse terrain preparation.
                    // Collect a completed root before the first drawable frame.
                    updateTerrain(camera);
                }
            }
            if (!prepareDraw(camera, uploads)) continue;
            updateTitle(camera);
            if (draw(camera)) return;
        }
        shutdown();
    }

    void shutdown() {
        SDL_HideWindow(window.get());
        loader.cancel();
        if (terrain) terrain->cancel();
        if (noaa) noaa->cancel();
        rememberView(true);
        if (options.rendering.profile) reportBasemap();
        if (!options.snapshot.empty()) {
            throw std::runtime_error("The window closed before the Vulkan snapshot was captured");
        }
    }
};

} // namespace

void show(const Options& options, chart::WorkerPool& preparation) {
    const Sdl sdl;
    int width = options.width;
    int height = options.height;
    SDL_Rect usable{};
    if (!options.explicitSize && SDL_GetDisplayUsableBounds(0, &usable) == 0) {
        width = std::min(width, std::max(160, usable.w - 32));
        height = std::min(height, std::max(160, usable.h - 48));
    }
    using Window = std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)>;
    Window window(SDL_CreateWindow("BBN Chartplotter", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                      width, height, SDL_WINDOW_VULKAN | SDL_WINDOW_ALLOW_HIGHDPI |
                      SDL_WINDOW_RESIZABLE), SDL_DestroyWindow);
    if (!window) {
        throw std::runtime_error(SDL_GetError());
    }
    SDL_SetWindowMinimumSize(window.get(), 160, 160);
    std::filesystem::path frameCaptureDirectory;
    if (const auto* output = std::getenv("BBN_TERRAIN_FRAME_CAPTURE"); output && *output) {
        frameCaptureDirectory = output;
        std::filesystem::create_directories(frameCaptureDirectory);
        if (!std::filesystem::is_empty(frameCaptureDirectory)) {
            throw std::invalid_argument("BBN_TERRAIN_FRAME_CAPTURE requires an empty output directory");
        }
    }
    auto startup = resolveStartup(options);
    Interaction interaction(window.get(), initialBounds(startup.requestedView), options.view.has_value(),
                            options.view.has_value() && !options.snapshot.empty(), startup.savedHome,
                            options.rotation.value_or(0), options.tilt.value_or(0), options.reliefEnabled,
                            options.reliefStyle);
    // Resident decoded charts. The activation plan decides which are drawn,
    // and relief keeps every ENC source it has seen.
    std::list<std::shared_ptr<const chart::Chart>> charts;
    chart::ChartActivation activation;
    activation.activatePortrayal(options.sources.portrayalRevision);
    std::vector<chart::Bounds> bounds;
    chart::Renderer renderer(window.get(), options.rendering);
    const bool basemapEnabled = options.basemapEnabled && !startup.coastlineSnapshot;
    std::function<void()> wakeBasemap;
    if (basemapEnabled) {
        const auto eventType = SDL_RegisterEvents(1);
        if (eventType != static_cast<Uint32>(-1)) {
            wakeBasemap = [eventType] {
                SDL_Event event{};
                event.type = eventType;
                SDL_PushEvent(&event);
            };
        }
    }
    chart::BasemapRuntime basemap(preparation, options.sources.cacheDirectory, options.sources.resources,
                                 basemapEnabled, std::move(wakeBasemap));
    renderer.setBasemapPalette(options.sources.portrayal.palette);
    const auto inspectEvent = SDL_RegisterEvents(1);
    if (inspectEvent == static_cast<Uint32>(-1)) throw std::runtime_error("Could not register ENC inspection events");
    chart::SelectionInspector inspector(options.pickTolerance, options.rendering.resources, &preparation,
        [inspectEvent] {
            SDL_Event event{};
            event.type = inspectEvent;
            SDL_PushEvent(&event);
        }, options.rendering.profile);
    chart::TouchCrosshair crosshair(options.touchCrosshair);
    chart::LayerMenu layerMenu;
    ChartPiano piano;
    ViewerStatus status;
    status.display = options.display;
    status.providers = status.initialProviders = initialProviderLayers(options);
    auto reliefStyle = options.reliefStyle;
    refreshLayerMenu(layerMenu, options, status, reliefStyle);
    renderer.setChartDisplay(status.display);
    std::cout << "Vulkan device " << renderer.deviceName() << std::endl;
    const auto camera = chart::presentationView(interaction.view(), status.display);
    const auto logicalSize = windowSize(window.get());
    const auto metres = startup.requestedView || startup.saved
        ? metresPerDrawablePixel(window.get(), camera, logicalSize) : camera.metersPerPixel;
    selectStartupCharts(startup, options, camera, logicalSize, metres);
    // Even an empty offline view can enable a different cached provider later.
    const bool interactiveCharts = !startup.batchMode && !options.basemapOnly;
    // Publish covered keys with the very first selection, even when a
    // cold start still has many visible cells to fetch.
    if (interactiveCharts && startup.sources.areaView) startup.sources.areaView->quilt = piano.quilt();
    // Without a catalogue, a recovered offline cell cannot be rediscovered by
    // the next viewport selection. Keep it pinned like an explicit --cell.
    const bool pinStartup = !options.sources.noaaCells.empty() || !options.sources.remoteCells.empty() ||
                            (interactiveCharts && !startup.followViewport);
    chart::BackgroundLoader loader(preparation, std::move(startup.sources), interactiveCharts, pinStartup,
                                  options.chartCacheMiB, interactiveCharts);
    const auto coverageEvent = SDL_RegisterEvents(1);
    if (coverageEvent == static_cast<Uint32>(-1)) {
        throw std::runtime_error("Could not register cached chart coverage events");
    }
    chart::CachedCoverageOverlay cacheCoverage(options.sources.cacheDirectory, options.sources.resources, coverageEvent);
    const auto reliefWake = [] {
        const auto type = SDL_RegisterEvents(1);
        if (type == static_cast<Uint32>(-1)) throw std::runtime_error("Could not register elevation data events");
        return [type] {
            SDL_Event event{};
            event.type = type;
            SDL_PushEvent(&event);
        };
    };
    std::optional<chart::TerrainCanvas> terrain;
    if (options.reliefEnabled) {
        terrain.emplace(preparation, chart::TerrainCanvasOptions{
            .cacheDirectory = options.sources.cacheDirectory,
            .resources = options.sources.resources,
            .wake = reliefWake(),
            .providers = options.reliefProviders,
            .prefetchNm = options.sources.prefetchNm,
            .offline = options.sources.offline || !options.reliefAutoDownload,
            .viewportOnly = startup.batchMode,
        });
    }
    std::optional<chart::NoaaViewLoader> noaa;

    status.palette = options.sources.portrayal.palette;
    status.requestedSafety = {options.sources.portrayalRevision, options.sources.portrayal};
    status.safetyStatus = {status.requestedSafety, status.requestedSafety, chart::SafetyPreparationState::active,
                           0, 0, {}, {}, {}};
    ViewerState state{options, preparation, window, frameCaptureDirectory, startup, interaction, charts,
                      activation, bounds, renderer, basemapEnabled, basemap, inspector, crosshair, layerMenu, piano,
                      status, reliefStyle, loader, cacheCoverage, terrain, noaa};
    state.run();
}

} // namespace chart::app
