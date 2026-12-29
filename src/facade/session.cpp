/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "batch.hpp"
#include "charts/basemap_runtime.hpp"
#include "charts/pack_roots.hpp"
#include "display_plan.hpp"
#include "facade/residency.hpp"
#include "facade/runtime/cached_coverage_overlay.hpp"
#include "facade/runtime/noaa_view_loader.hpp"
#include "facade/runtime/palette_loader.hpp"
#include "facade/runtime/viewer.hpp"
#include "facade/runtime/viewer_status.hpp"
#include "facade/viewer_surface.hpp"
#include "legacy_cm93v2/cm93.hpp"
#include "render/screen_layout.hpp"
#include "runtime.hpp"
#include "scene.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "terrain/terrain_canvas.hpp"
#include "terrain/terrain_trace.hpp"
#include "util/png_snapshot.hpp"
#include <chart_api/chart/adapters/session.hpp>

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
    case chart::ChartPalette::day:
        return chart::ChartPalette::dusk;
    case chart::ChartPalette::dusk:
        return chart::ChartPalette::night;
    case chart::ChartPalette::night:
        break;
    }
    return chart::ChartPalette::day;
}

double metresPerDrawablePixel(SDL_Window* window, chart::View view, Point logical) {
    int width{}, height{};
    SDL_Vulkan_GetDrawableSize(window, &width, &height);
    if (width <= 0 || height <= 0 || logical.x <= 0 || logical.y <= 0)
        return view.metersPerPixel;
    return view.metersPerPixel * std::min(logical.x / width, logical.y / height);
}

namespace host = chart_api::chart::sdl;
struct PlanData {
    Options options;
    std::shared_ptr<WorkerPool> preparation;
    StartupPlan startup;
    PlanData(Options value, std::shared_ptr<WorkerPool> workers)
        : options(std::move(value)), preparation(workers), startup(resolveStartup(options)) {}
    bool attached{};
};
struct Canvas final : host::MapSession {
    std::shared_ptr<PlanData> data;
    chart_api::chart::Engine& engine;
    const Options& options = data->options;
    StartupPlan& startup = data->startup;
    SDL_Window* window;
    std::filesystem::path frameCaptureDirectory;
    ChartRuntime& runtime;
    WorkerPool& preparation = runtime.workers;
    Residents& charts = runtime.charts;
    ChartActivation& activation = runtime.activation;
    std::vector<Bounds>& bounds = runtime.bounds;
    Renderer& renderer;
    bool basemapEnabled = options.basemapEnabled && !startup.coastlineSnapshot;
    BasemapRuntime& basemap = runtime.basemap;
    ViewerStatus status;
    BackgroundLoader& loader = *runtime.loader;
    CachedCoverageOverlay cacheCoverage;
    std::optional<TerrainCanvas>& terrain = runtime.terrain;
    std::optional<NoaaViewLoader>& noaa = runtime.raster;
    double symbolScale, automaticScale;
    Canvas(std::shared_ptr<PlanData> plan, chart_api::chart::Engine& owner, SDL_Window* target, ChartRuntime& session,
           Renderer& surface, Uint32 event, double symbols, double automatic)
        : data(std::move(plan)), engine(owner), window(target), runtime(session), renderer(surface),
          cacheCoverage(options.sources.cacheDirectory, options.sources.resources, event), symbolScale(symbols),
          automaticScale(automatic) {
        if (const auto* output = std::getenv("CHART_API_TERRAIN_FRAME_CAPTURE"); output && *output) {
            frameCaptureDirectory = output;
            std::filesystem::create_directories(frameCaptureDirectory);
            if (!std::filesystem::is_empty(frameCaptureDirectory)) {
                throw std::invalid_argument("CHART_API_TERRAIN_FRAME_CAPTURE requires an empty output directory");
            }
        }

        // A host may omit any panel. Keep automatic selection available even
        // without a piano, and retain the same quilt until the host replaces it.
        panels.quilt = [automaticQuilt = std::make_shared<const ChartQuilt>()] { return automaticQuilt; };
        panels.waiting = panels.wantsStatus = panels.menuOpen = panels.presented =
            panels.releaseReference = [] { return false; };
        panels.setStack = [](auto, const auto&, auto) {};
        panels.centerChart = [](Point) -> const ChartStackEntry* { return nullptr; };
        panels.setHome = [this](Bounds bounds, bool reset) {
            if (reset) {
                engine.actions().fit(bounds, windowSize(window));
                engine.actions().rememberHome();
            }
        };
        panels.invalidate = [this](bool) { dirty = true; };
        panels.inspection = [] { return std::string_view{}; };
        panels.draw = [](auto, const auto&) {};
        panels.reportVisibility = [](const auto&, auto) {};
        status.initialProviders = initialProviderLayers(options);
        status.layers = {options.display, status.initialProviders, options.reliefStyle};
        status.palette = options.sources.portrayal.palette;
        status.requestedSafety = {options.sources.portrayalRevision, options.sources.portrayal};
        status.safetyStatus = {
            status.requestedSafety, status.requestedSafety, chart::SafetyPreparationState::active, 0, 0, {}, {}, {}};
    }
    double rasterEnlargement() const { return windowScale(window) / automaticScale; }
    std::optional<Point> stackCenter{};
    bool rasterKeys{true};
    bool initialReady = false;
    bool followViewport = startup.followViewport;
    const std::size_t startupPacks = chart::packGeneration();
    bool reportedRasterError = false;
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
    Activity chartActivity{Activity::idle};
    std::optional<chart::NoaaSession> lastSaved = startup.saved;
    bool reportedSaveError = false;
    bool discoveredInventory = false;
    // Chart vertices hold palette tokens, so a palette change only swaps the
    // renderer's symbol atlas and token colors. No chart is rebuilt or re-uploaded.
    std::optional<chart::PaletteLoader> paletteLoader{};
    bool inspectingVisibility = false;
    std::uint64_t terrainTraceFrame{}, capturedFrames{};

    ChartViewport chartViewport(View view, Point logical) const {
        auto result = noaaViewport(view, logical, symbolMargin(symbolScale));
        if (result.meshViewport)
            result.meshViewport->metresPerPixel = metresPerDrawablePixel(window, view, logical);
        result.quilt = panels.quilt();
        return result;
    }

    void reportBasemap() const {
        const auto report = renderer.visibilityReport();
        std::clog << basemap.profileReport() << " | GPU bytes " << report.basemapGpuBytes << " | presented pages "
                  << report.visibleBasemapPages << " | GPU-limited pages " << report.resourceLimitedBasemapPages
                  << '\n';
    }

    void rememberView(bool closing = false) {
        if (!startup.nativeSession)
            return;
        const auto view = engine.actions().view();
        const auto viewport = chart::viewportBounds(view, windowSize(window));
        chart::NoaaSession session{view, {}};
        bool hasProviderCoverage = false;
        // The charts drawn for this view, not fallbacks or other resident charts.
        for (const auto& [chart, role] : activation.plan().charts) {
            if (role == chart::ChartRole::fallback)
                continue;
            const auto& entry = *chart;
            const auto& bounds = entry.bounds;
            const double shift =
                std::round((view.center.x - bounds.center().x) / chart::worldWidth) * chart::worldWidth;
            if (viewport.intersects({bounds.west + shift, bounds.south, bounds.east + shift, bounds.north})) {
                if (entry.id().find(':') != std::string::npos) {
                    hasProviderCoverage = true;
                    continue;
                }
                session.cells.push_back(entry.name);
                if (session.cells.size() == chart::maxNoaaSessionCells)
                    break;
            }
        }
        if (session.cells.empty() && !hasProviderCoverage) {
            if (!closing || !lastSaved)
                return;
            // Replacement charts may still be preparing when the window closes.
            // Save the current camera with the last confirmed restart hints.
            session.cells = lastSaved->cells;
        }
        std::ranges::sort(session.cells);
        if (lastSaved && view.center.x == lastSaved->view.center.x && view.center.y == lastSaved->view.center.y &&
            view.metersPerPixel == lastSaved->view.metersPerPixel && view.rotation == lastSaved->view.rotation &&
            view.tilt == lastSaved->view.tilt && session.cells == lastSaved->cells)
            return;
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

    void publishPalette() {
        renderer.setBasemapPalette(status.palette);
        auto& settings = engine.options();
        using namespace chart_api::chart;
        auto portrayal = settings.get(&EngineOptions::portrayal);
        portrayal.palette = static_cast<Palette>(status.palette);
        (void)settings.set(&EngineOptions::portrayal, std::move(portrayal));
    }

    void cyclePalette() override {
        const auto next = nextPalette(status.pendingPalette.value_or(status.palette));
        if (next == status.palette) {
            status.pendingPalette.reset();
            return;
        }
        if (charts.empty() && !startup.expectInitialCharts && !followViewport) {
            status.pendingPalette.reset();
            status.palette = next;
            publishPalette();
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

    void inspectVisibility(Point p) override {
        renderer.inspectVisibility(p);
        inspectingVisibility = true;
        dirty = true;
    }
    bool official() const override { return status.official; }
    bool safetyAvailable() const override { return initialReady && followViewport && !status.official; }
    void showOriginal(bool enabled) override {
        originalRaster = enabled;
        renderer.showOriginalRaster(enabled);
        dirty = true;
    }
    void setSymbols(double scale) override {
        symbolScale = scale;
        renderer.setSymbolScale(scale);
    }
    void display(const ChartDisplay& d, ProviderLayers providers) override {
        status.layers.display = d;
        status.layers.providers = providers;
        renderer.setChartDisplay(d);
    }
    void providersChanged() override {
        updateActiveCharts(false);
        followViewport = true;
        auto view = chart::presentationView(engine.actions().view(), status.layers.display);
        loader.requestViewport(chartViewport(view, windowSize(window)), status.layers.providers.charts);
    }
    void resize() override {
        renderer.resize();
        dirty = true;
    }
    void applySafety(SafetyField field, std::string_view text) override {
        const auto value = depth(text, safetyLabel(field));
        auto& portrayal = status.requestedSafety.portrayal;
        if (field == SafetyField::contour && !portrayal.two_shades.value_or(chart::PortrayalSettings{}.two_shades) &&
            (value < portrayal.shallow_contour.value_or(0) ||
             value > portrayal.deep_contour.value_or(std::numeric_limits<double>::infinity()))) {
            throw std::invalid_argument("Safety contour must be between the shallow and deep contours");
        }
        auto& current = field == SafetyField::contour ? portrayal.safety_contour : portrayal.safety_depth;
        if (current != value || status.safetyStatus.state == chart::SafetyPreparationState::failed) {
            current = value;
            ++status.requestedSafety.revision;
            status.safetyStatus = {status.requestedSafety,
                                   status.safetyStatus.effective,
                                   chart::SafetyPreparationState::pending,
                                   0,
                                   0,
                                   {},
                                   {},
                                   {}};
            loader.requestSafety(status.requestedSafety, chartViewport(engine.actions().view(), windowSize(window)));
        }
    }
    std::optional<terrain_trace::Frame> traceFrame;
    struct FrameView {
        chart::View view;
        Point logical;
        bool worldOverview;
        bool reliefActive;
        bool reliefSoon;
        bool planarRelief;
        bool detailedReliefActive;
    };

    struct UploadState {
        bool chartGeometryBlocked;
        bool rasterUploadBlocked;
    };

    std::optional<FrameView> current;
    UploadState pending{};
    void beginFrame() override {
        traceFrame.emplace(terrainTraceFrame);
        const bool visible = (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) == 0;
        pending = {visible && renderer.chartGeometryUploadPending(),
                   visible && renderer.visibilityReport().resourceLimitedRasterPages != 0};
    }
    std::optional<int> waitMilliseconds(bool visible, bool night) override {
        const auto [chartGeometryBlocked, rasterUploadBlocked] = pending;
        const bool basemapPending = !basemap.settled();
        if (panels.waiting() || !status.finished || status.rasterPending || status.reliefLimited || !draftSettled ||
            terrainTransitionPending || chartGeometryBlocked || rasterUploadBlocked || basemapPending ||
            (visible && ((basemapEnabled && !renderer.basemapViewReady()) || status.gpuLimitedRelief)) ||
            (startup.batchMode && (!status.reliefReady || !draftSettled)))
            return terrainTransitionPending ? 16 : panels.waiting() || basemapPending ? 40 : 250;
        const bool refresh =
            visible && terrain && usesRelief(presentationView(engine.actions().view(), status.layers.display));
        if (basemapEnabled || refresh || (visible && night))
            return refresh ? 2000 : 4000;
        return {};
    }
    void updateActiveCharts(bool centerOnly = false) override {
        auto& piano = panels;
        const auto center = engine.actions().view().center;
        // With only recovered or explicitly loaded charts, there is no
        // catalogue selection to publish a new stack after a camera move.
        if (!activation.following())
            stackCenter = center;
        const auto previous = piano.quilt();
        auto stack = startup.batchMode ? std::vector<ChartStackEntry>{}
                                       : activation.centerStack(center, status.layers.providers.charts, *piano.quilt());
        if (!rasterKeys) {
            std::erase_if(stack, [](const auto& key) { return rasterIdentity(key.id); });
            if (rasterIdentity(piano.quilt()->reference))
                piano.releaseReference();
        }
        if (stackCenter == center && !piano.quilt()->reference.empty() &&
            std::ranges::find(stack, piano.quilt()->reference, &ChartStackEntry::id) == stack.end()) {
            piano.releaseReference();
        }
        const bool refreshPlan = !centerOnly || previous != piano.quilt();
        if (refreshPlan)
            activeChartsChanged |= activation.update(status.layers.providers.charts, *piano.quilt());
        // A superseded loader result may supply useful geometry, but must
        // never replace or clear the last displayed row of keys.
        if (!stackCenter || stackCenter == center)
            piano.setStack(std::move(stack), activation.plan(), center);
        if (!refreshPlan)
            return;
        // The renderer ignores an unchanged list, and a list it lost to
        // removeChart is restored here even if the plan looks the same.
        presentPlan(loader, activation, renderer, charts, terrain ? &*terrain : nullptr);
        planStale = false;
    }

    void applyLoadUpdate(LoadUpdate& update) {
        if (update.peruHints)
            cacheCoverage.setPeruHints(std::move(*update.peruHints));
        if (!update.charts.empty() || !update.retiredCells.empty() || update.desired) {
            panels.invalidate(false);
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
            if (!refresh.failure.empty())
                std::clog << item << " refresh failed: " << refresh.failure << '\n';
        }
        applyResidents(update, charts, renderer, activation, bounds, !initialReady || firstChart, stackCenter,
                       coverageLimits, planStale);
        if (update.memory)
            status.chartMemory = *update.memory;
        if (update.diskCacheOverBudget) {
            if (*update.diskCacheOverBudget && !status.diskCacheOverBudget) {
                std::clog << "Disposable chart cache remains above its disk quota\n";
            }
            status.diskCacheOverBudget = *update.diskCacheOverBudget;
        }
        if ((!initialReady || firstChart) && !startup.saved && !startup.requestedView && !update.charts.empty()) {
            panels.setHome(chart::combinedBounds(bounds), !moved);
        }
        if (update.inventoryBounds) {
            discoveredInventory = true;
            if (!startup.requestedView && !startup.saved)
                panels.setHome(*update.inventoryBounds, !moved);
        }
        if (planStale)
            updateActiveCharts();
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
                for (const auto& entry : plan.charts)
                    activeStats.add(*entry.chart);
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
            const auto prepared =
                std::ranges::find_if(charts, [](const auto& entry) { return entry->atlas != nullptr; });
            if (update->atlas && !charts.empty() && (prepared == charts.end() || (*prepared)->atlas->basic)) {
                update->error = "the charts use basic portrayal, which has no palettes";
            } else if (update->atlas && prepared != charts.end() &&
                       (*prepared)->atlas->layout != update->atlas->layout) {
                update->error = "its symbol layout does not match the prepared charts";
            }
            if (update->error.empty() && !renderer.setAtlas(*update->atlas))
                update->error = "insufficient GPU memory for the symbol atlas";
            if (update->error.empty()) {
                status.palette = update->palette;
                publishPalette();
                std::cout << paletteLabel(status.palette) << " palette" << std::endl;
            } else {
                std::cerr << paletteLabel(update->palette) << " palette unavailable: " << update->error << '\n';
            }
        }
    }

    FrameView updateView() {
        const chart::View view = chart::presentationView(engine.actions().view(), status.layers.display);
        const auto logical = windowSize(window);
        if (basemap.update(view, logical, metresPerDrawablePixel(window, view, logical))) {
            renderer.setBasemap(basemap.renderSet());
            dirty = true;
        }
        dirty |=
            cacheCoverage.update(renderer, view, logical, !options.basemapOnly && !status.layers.display.inspecting(),
                                 status.layers.providers.charts, panels.quilt());
        dirty |= cacheCoverage.updatePeruHints(renderer, view, logical,
                                               !options.sources.offline && !options.basemapOnly && !startup.batchMode &&
                                                   status.layers.display.showsNautical() &&
                                                   !status.layers.display.inspecting() &&
                                                   status.layers.providers.charts.contains(chart::ChartProvider::peru));
        const bool worldOverview = (!status.layers.display.inspecting() || !status.layers.display.showsNautical()) &&
                                   chart::usesWorldOverview(view, logical);
        const bool reliefAllowed = options.reliefEnabled && status.layers.display.shows(chart::ChartLayer::relief);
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
        const bool allowRaster = !status.layers.display.inspecting() && (!reliefActive || planarRelief);
        if (!startup.batchMode) {
            if (std::exchange(rasterKeys, allowRaster) != allowRaster) {
                updateActiveCharts();
            } else if (!activation.following() && stackCenter != view.center && !charts.empty()) {
                updateActiveCharts(/*centerOnly=*/true);
            }
        }
        // An offline session without charts starts to follow the view when its
        // first pack is installed.
        if (!followViewport && !startup.batchMode && !options.basemapOnly && chart::packGeneration() != startupPacks &&
            !chart::chartPackRoots().empty())
            followViewport = true;
        if (followViewport && (initialReady || moved) && loader.requestViewport(chartViewport(view, logical))) {
            if (auto update = loader.take())
                applyLoadUpdate(*update);
        }
        return {view, logical, worldOverview, reliefActive, reliefSoon, planarRelief, detailedReliefActive};
    }

    void updateNoaa(const FrameView& camera) {
        if (!status.layers.providers.noaaTiles || camera.worldOverview ||
            (camera.reliefActive && !camera.planarRelief) || status.layers.display.inspecting()) {
            if (!noaa)
                return;
            noaa->suspend();
            if (status.official) {
                renderer.clearRaster();
                panels.invalidate(false);
            }
            status.rasterPending = false;
            status.official = false;
        } else if (startup.requestedView || !charts.empty() || initialReady) {
            if (!noaa) {
                const auto event = SDL_RegisterEvents(1);
                if (event == static_cast<Uint32>(-1))
                    throw std::runtime_error("Could not register NOAA portrayal events");
                noaa.emplace(options.sources.cacheDirectory, options.sources.offline, options.sources.refresh, event);
            }
            int drawableWidth{}, drawableHeight{};
            SDL_Vulkan_GetDrawableSize(window, &drawableWidth, &drawableHeight);
            if (drawableWidth > 0 && drawableHeight > 0) {
                const auto [visibleBounds, imageWidth, imageHeight, dpi] =
                    rasterViewport(camera.view, camera.logical, drawableWidth, drawableHeight, rasterEnlargement());
                if (noaa->request(visibleBounds, imageWidth, imageHeight, dpi)) {
                    status.rasterPending = true;
                }
            }
            if (auto update = noaa->take()) {
                status.rasterPending = false;
                dirty = true;
                if (update->raster) {
                    renderer.setRaster(*update->raster);
                    panels.invalidate(false);
                    status.official = true;
                    reportedRasterError = false;
                    if (options.frames != 0) {
                        std::cout << "Using official NOAA ENC Viewer portrayal" << std::endl;
                    }
                } else {
                    if (status.official) {
                        renderer.clearRaster();
                        panels.invalidate(false);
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
        SDL_Vulkan_GetDrawableSize(window, &drawableWidth, &drawableHeight);
        auto frame = terrain->update(camera.view, camera.logical, chartActivity, camera.reliefActive, camera.reliefSoon,
                                     !camera.worldOverview,
                                     {static_cast<double>(drawableWidth), static_cast<double>(drawableHeight)});
        const bool nowSettled = frame.surface.pending == 0;
        const bool draftChanged = std::exchange(draftSettled, nowSettled) != nowSettled;
        const bool detailChanged = std::exchange(status.reliefReady, frame.regionalReady) != frame.regionalReady;
        dirty |= startup.batchMode && camera.reliefActive && (draftChanged || detailChanged);
        // A denied download can recover without changing any visible
        // geometry. Refresh the status bar even if the camera stays still.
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
                std::clog << " | shared KiB " << (usage.cpuBytes + usage.gpuBytes) / 1024 << '/'
                          << usage.budget.sharedBytes / 1024;
            }
            std::clog << '\n';
        }
        if (frame.surface.changed || draftChanged || detailChanged) {
            status.draftAvailable = !frame.surface.tiles.empty();
            renderer.setTerrainTiles(std::move(frame.surface.tiles),
                                     !nowSettled || (camera.detailedReliefActive && !status.reliefReady));
            dirty |= camera.reliefActive;
        }
        if (frame.regionalReadyChanged && reliefEntered && camera.detailedReliefActive) {
            const std::chrono::duration<double> since = std::chrono::steady_clock::now() - *reliefEntered;
            std::clog << "Relief ready after " << since.count() << " s\n";
            dirty = true;
        }
    }

    TouchMenuState touchState() const {
        const auto& portrayal = status.requestedSafety.portrayal;
        TouchMenuState result{.safety = initialReady && followViewport && !status.official,
                              .safetyContour =
                                  portrayal.safety_contour.value_or(chart::PortrayalSettings{}.safety_contour),
                              .safetyDepth = portrayal.safety_depth.value_or(chart::PortrayalSettings{}.safety_depth),
                              .fullscreen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0};
        if (options.sources.meshRequest.rasterScaling != chart::RasterScaling::original &&
            std::ranges::any_of(activation.plan().charts,
                                [](const auto& entry) { return bool(entry.chart->rasterPage); })) {
            result.originalRaster = originalRaster;
        }
        return result;
    }

    bool prepareDraw(const FrameView& camera, UploadState uploads) {
        if (!dirty && camera.reliefActive && status.gpuLimitedRelief && renderer.reliefUploadMayRetry()) {
            dirty = true;
            panels.invalidate(false);
        }
        if (!dirty && camera.reliefActive && renderer.terrainHierarchyMayAdvance())
            dirty = true;
        if (!dirty && uploads.chartGeometryBlocked)
            dirty = renderer.chartGeometryUploadMayRetry();
        if (!dirty && uploads.rasterUploadBlocked)
            dirty = renderer.chartRasterUploadMayRetry();
        if (!dirty && basemapEnabled && !renderer.basemapViewReady())
            dirty = renderer.basemapUploadMayRetry();
        dirty |= panels.waiting();
        status.safetyInput = safetyInput;
        status.safetyText = safetyText;
        status.safetyError = safetyError;
        StatusContent content;
        if (!startup.batchMode && (panels.wantsStatus() || status.safetyInput || inspectingVisibility)) {
            // Read-ahead may finish without changing chart geometry.
            const auto activity = loader.activity();
            dirty |= std::exchange(chartActivity, activity) != activity;
            if (dirty)
                content = status.content({
                    .view = camera.view,
                    .plan = activation.plan(),
                    .inspection = panels.inspection(),
                    .menuOpen = panels.menuOpen(),
                    .chartsEmpty = charts.empty(),
                    .worldOverview = camera.worldOverview,
                    .reliefActive = camera.reliefActive,
                    .reliefEnabled = options.reliefEnabled,
                    .offline = options.sources.offline,
                    .profile = options.rendering.profile,
                    .activity = activity,
                    .centerChart = panels.centerChart(camera.view.center),
                    .quilt = panels.quilt().get(),
                });
        }
        if (!dirty)
            return false;
        panels.draw({.logical = camera.logical,
                     .view = camera.view,
                     .palette = status.palette,
                     .batchMode = startup.batchMode,
                     .worldOverview = camera.worldOverview,
                     .official = status.official,
                     .osmBasemap = basemap.usingOsm(),
                     .status = std::move(content),
                     .touch = touchState(),
                     .coveragePending = !status.finished || status.rasterPending ||
                                        (activation.following() && status.error.empty() &&
                                         stackCenter != camera.view.center)},
                    activation.plan());
        return true;
    }

    void reportVisibility(const chart::VisibilityReport& report, const ActivePlan& plan, double groundMeters,
                          bool reliefActive) {
        std::clog << "Native visibility at " << groundMeters << " ground m/px"
                  << " | target band " << plan.targetBand << " | scale " << report.scaleTiles << " tiles"
                  << " | layers " << report.layerTiles << " tiles"
                  << " | annotation ranges " << report.annotationCandidates << " | strict scale "
                  << report.scaleAnnotations << " | optional scale " << report.semanticAnnotations
                  << " | sounding density " << report.soundingDensityRejected << " | rendered "
                  << report.renderedAnnotations << " | mandatory " << report.mandatoryAnnotations
                  << " | annotation budget " << report.limitedAnnotations << " | coverage " << report.coveredAnnotations
                  << " annotations"
                  << " | collision " << report.collidingAnnotations << " annotations"
                  << " | date " << report.dateFeatures << " features"
                  << " | category " << report.categoryFeatures << " features"
                  << " | resource pressure " << plan.resourceLimited.size() << " cells, " << report.resourceLimitedTiles
                  << " GPU tiles, " << report.resourceLimitedRasterPages << " GPU raster pages, "
                  << report.retainedRasterDraws << " retained raster draws, " << report.resourceLimitedRelief
                  << " GPU terrain tiles, " << report.resourceLimitedOverlays << " GPU overlays\n";
        panels.reportVisibility(report, engine.actions().view().center);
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
                if (!safety)
                    continue;
                std::clog << "  " << active.chart->id() << " safety depth " << safety->depth << " m, requested contour "
                          << safety->requestedContour << " m, selected contour ";
                if (safety->effectiveContour)
                    std::clog << *safety->effectiveContour << " m\n";
                else
                    std::clog << "unavailable\n";
            }
            for (const auto& [cell, reason] : status.safetyStatus.unavailable)
                std::clog << "  " << cell << ' ' << reason << '\n';
        }
        if (options.sources.resources)
            reportResources(*options.sources.resources, preparation);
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
            case chart::VisibilityCause::worldView:
                std::clog << "world view generalization";
                break;
            case chart::VisibilityCause::reliefView:
                std::clog << "relief view restrictions";
                break;
            case chart::VisibilityCause::layer:
                std::clog << "chart layer disabled";
                break;
            case chart::VisibilityCause::coverage:
                std::clog << "annotation under higher chart coverage";
                break;
            case chart::VisibilityCause::collision:
                std::clog << "annotation collision";
                break;
            case chart::VisibilityCause::soundingDensity:
                std::clog << "sounding grid selection";
                break;
            case chart::VisibilityCause::hiddenParent:
                std::clog << "associated primary symbol hidden";
                break;
            case chart::VisibilityCause::annotationBudget:
                std::clog << "optional annotation budget";
                break;
            }
            std::clog << '\n';
        }
        if (options.rendering.profile) {
            const auto counts = renderer.resourceCounts();
            std::clog << "Terrain runtime | active=" << static_cast<int>(reliefActive)
                      << " draws=" << report.visibleDraftRelief << " triangles=" << report.submittedTerrainTriangles
                      << " textures=" << counts.textures << " texture_descriptor_sets=" << counts.textureDescriptorSets
                      << " terrain_textures=" << counts.terrainTextures
                      << " previous_terrain_textures=" << counts.previousTerrainTextures
                      << " retired_textures=" << counts.retiredTextures << " gdal_cache_bytes=" << GDALGetCacheUsed64()
                      << std::endl;
        }
    }

    bool draw(const FrameView& camera) {
        const auto& plan = activation.plan();
        const bool batchFrame = status.finished && !status.rasterPending && startup.batchMode && basemap.settled() &&
                                cacheCoverage.ready() && (!camera.detailedReliefActive || status.reliefReady) &&
                                (!camera.reliefActive || (draftSettled && !terrainTransitionPending));
        const bool capturing = batchFrame && presented + 1 == targetFrames && !options.snapshot.empty();
        if (capturing) {
            if (status.layers.providers.noaaTiles && !camera.worldOverview &&
                (!camera.reliefActive || camera.planarRelief) && !status.official &&
                !status.layers.display.inspecting()) {
                throw std::runtime_error("Official NOAA portrayal is unavailable for the requested snapshot");
            }
        }
        const bool recordFrame = !frameCaptureDirectory.empty();
        if (capturing || recordFrame)
            renderer.requestSnapshot();
        const auto terrainDrawStart =
            camera.reliefActive ? chart::terrain_trace::now() : chart::terrain_trace::TimePoint{};
        auto frame = engine.rendering().renderFrame();
        if (!frame)
            throw std::runtime_error(frame.error().message);
        const bool drew = frame.value();
        chart::terrain_trace::duration("terrain_canvas_draw", terrainDrawStart);
        if (drew) {
            const auto snapshot = capturing || recordFrame ? renderer.takeSnapshot() : std::nullopt;
            if (recordFrame) {
                if (!snapshot)
                    throw std::runtime_error("Vulkan did not return the requested frame readback");
                chart::terrain_trace::instant("terrain_frame_capture", {}, ++capturedFrames);
                std::ostringstream name;
                name << std::setw(8) << std::setfill('0') << capturedFrames << '.' << snapshot->width << 'x'
                     << snapshot->height << ".rgba";
                std::ofstream output(frameCaptureDirectory / name.str(), std::ios::binary);
                output.exceptions(std::ios::failbit | std::ios::badbit);
                output.write(reinterpret_cast<const char*>(snapshot->rgba.data()),
                             static_cast<std::streamsize>(snapshot->rgba.size()));
                output.close();
            }
            const bool basemapTransitioned =
                basemap.confirmPresentation(renderer.basemapViewReady(), renderer.supersededBasemapPages());
            const bool cursorChanged = panels.presented();
            const auto report = renderer.visibilityReport();
            const bool wasRegional = status.normalizedRegionalResident;
            status.normalizedRegionalResident =
                terrain && camera.detailedReliefActive &&
                terrain->confirmPresentation([&](chart::TerrainTileId id, const chart::HeightTile* source) {
                    return renderer.presentedTerrainTile(id, source);
                });
            const bool terrainTransitionChanged =
                std::exchange(terrainTransitionPending, report.terrainTransitionPending) !=
                report.terrainTransitionPending;
            if (camera.reliefActive)
                chart::terrain_trace::instant("terrain_frame_presented", {}, report.visibleDraftRelief);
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
            const bool limitsChanged =
                status.gpuLimitedTiles != limitedCharts || status.gpuLimitedRelief != report.resourceLimitedRelief;
            status.gpuLimitedTiles = limitedCharts;
            status.gpuLimitedRelief = report.resourceLimitedRelief;
            const bool basemapBlocked = report.resourceLimitedBasemapPages && !renderer.basemapViewReady();
            const bool basemapDegraded =
                basemapBlocked && !basemapTransitioned && basemap.degradeForGpu(renderer.presentedBasemapPages());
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
                    (panels.wantsStatus() && wasRegional != status.normalizedRegionalResident) ||
                    (terrainTransitionPending && !report.terrainAwaitingHierarchy) || terrainTransitionChanged;
            if (confirmedBatchFrame && ++presented == targetFrames) {
                if (capturing) {
                    if (!snapshot) {
                        throw std::runtime_error("Vulkan did not return the requested snapshot");
                    }
                    chart::writePngSnapshot(options.snapshot, *snapshot);
                    std::cout << "Saved Vulkan snapshot " << options.snapshot << " (" << snapshot->width << 'x'
                              << snapshot->height << ")\n";
                    if (options.view) {
                        const auto extent =
                            rasterViewport(camera.view, windowSize(window), snapshot->width, snapshot->height).bounds;
                        std::cout << std::setprecision(std::numeric_limits<double>::max_digits10)
                                  << "Snapshot EPSG:3857 extent " << extent.west << ',' << extent.south << ','
                                  << extent.east << ',' << extent.north << '\n';
                    }
                }
                if (options.frames != 0) {
                    std::cout << "Presented " << presented << " frame(s)\n";
                }
                if (options.rendering.profile)
                    reportBasemap();
                return true;
            }
        } else {
            // Out-of-date surfaces can briefly have zero drawable extent.
            SDL_Delay(16);
        }
        return false;
    }

    void advance() override {
        PackScope scope(chart_api::chart::detail::Scene::packRegistry(engine.rendering()));
        current.reset();
        if (auto update = loader.take())
            applyLoadUpdate(*update);
        updatePalette();
        if (!(SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED))
            current = updateView();
    }
    bool readyForStations() const override { return transferMayRun(Activity::visible, loader.activity()); }
    bool present() override {
        PackScope scope(chart_api::chart::detail::Scene::packRegistry(engine.rendering()));
        if (!current)
            return false;
        const auto camera = *current;
        current.reset();
        updateNoaa(camera);
        if (options.autoInstallBasemap()) {
            basemap.updateInstallation(!status.rasterPending &&
                                       transferMayRun(Activity::background, loader.activity()));
        }
        if (terrain) {
            updateTerrain(camera);
            if (dirty && camera.reliefActive && !status.draftAvailable && renderer.prepareDrawable()) {
                // Pipeline creation overlaps coarse terrain preparation.
                // Collect a completed root before the first drawable frame.
                updateTerrain(camera);
            }
        }

        return prepareDraw(camera, pending) && draw(camera);
    }
    void close() override {
        loader.cancel();
        if (terrain)
            terrain->cancel();
        if (noaa)
            noaa->cancel();
        rememberView(true);
        if (options.rendering.profile)
            reportBasemap();
        if (!options.snapshot.empty()) {
            throw std::runtime_error("The window closed before the Vulkan snapshot was captured");
        }
    }
};
} // namespace

chart_api::chart::sdl::SessionPlan displayPlan(Options input, std::shared_ptr<WorkerPool> workers) {
    auto data = std::make_shared<PlanData>(std::move(input), workers);
    auto& options = data->options;
    auto& startup = data->startup;
    host::SessionPlan plan;
    auto& out = plan.settings;
    auto& config = out.configuration;
    config.storage.cacheDirectory = options.sources.cacheDirectory;
    config.storage.packDirectory = options.packDirectory;
    config.storage.catalogue = options.sources.catalogue;
    config.storage.featureDatabase = options.sources.featureDatabase;
    config.network.offline = options.packsOffline();
    config.network.packsOnly = options.packsOnly;
    config.portrayal.palette = static_cast<chart_api::chart::Palette>(options.sources.portrayal.palette);

    out.home = initialBounds(startup.requestedView);
    out.savedHome = startup.savedHome;
    out.providers = initialProviderLayers(options);
    out.profile = options.rendering.profile;
    out.localInputs = !options.sources.localInputs.empty();
    out.importedCm93 =
        out.providers.charts.contains(ChartProvider::cm93) || hasCm93Charts(options.sources.cacheDirectory);
    out.customCache = !cacheDirectoryOption(options.sources.cacheDirectory).empty();
    out.batchMode = startup.batchMode;
    out.exactView = options.view.has_value();
    out.fixedSnapshot = out.exactView && !options.snapshot.empty();
    out.graticule = options.showGraticule.value_or(!options.display.inspecting());
    out.graticuleFrame = options.showGraticuleFrame;
    out.nightShadow = options.showNightShadow.value_or(!startup.batchMode && !options.isolatedLayer);
    out.magnification = startupMagnification(
        options, startup.batchMode ? Magnification{}
                                   : readMagnification(options.sources.cacheDirectory).value_or(Magnification{}));
    out.broad = !options.sources.offline && options.sources.prefetchNm > 0;
    out.allowOriginal = options.sources.meshRequest.rasterScaling != RasterScaling::original;
    out.hydroProvider = options.hydroProvider == "norway"   ? hydro::Provider::norway
                        : options.hydroProvider == "xtide"  ? hydro::Provider::xtide
                        : options.hydroProvider == "canada" ? hydro::Provider::canada
                                                            : hydro::Provider::noaa;
    out.rotation = options.rotation.value_or(0);
    out.tilt = options.tilt.value_or(0);
    out.width = options.width;
    out.height = options.height;
    out.explicitSize = options.explicitSize;
    out.pickTolerance = options.pickTolerance;
    out.reliefStyle = options.reliefStyle;
    out.display = options.display;
    out.uiScale = options.uiScale;
    out.touchCrosshair = options.touchCrosshair;
    out.reliefEnabled = options.reliefEnabled;
    out.basemapOnly = options.basemapOnly;
    out.noTides = options.noTides;
    out.noCurrents = options.noCurrents;
    out.overlayDemo = options.overlayDemo;
    out.hydroDays = options.hydroDays;
    out.touchMode = options.touchMode;

    plan.startsOnRaster = [data](View view, Point size) {
        return !data->startup.savedHome && !data->attached &&
               startsOnRasterCharts(data->options, data->startup.sources, data->startup.requestedView, view, size);
    };
    plan.open = [data](chart_api::chart::Engine& engine, SDL_Window* window, double symbols, double automatic) {
        if (!window || std::exchange(data->attached, true))
            throw std::invalid_argument("Invalid or reused window plan");
        PackScope scope(chart_api::chart::detail::Scene::packRegistry(engine.rendering()));
        auto& startup = data->startup;
        const auto& options = data->options;
        const auto sceneEvent = SDL_RegisterEvents(1);
        if (sceneEvent == Uint32(-1))
            throw std::runtime_error("Could not register scene events");
        auto scene = std::make_unique<ChartRuntime>(
            options,
            [sceneEvent] {
                SDL_Event event{};
                event.type = sceneEvent;
                SDL_PushEvent(&event);
            },
            data->preparation, startup.batchMode, startup.coastlineSnapshot);
        auto& runtime = *scene;
        auto& renderer = attachViewerSurface(engine, window, options.rendering, std::move(scene));
        renderer.setBasemapPalette(options.sources.portrayal.palette);
        renderer.setSymbolScale(symbols);
        renderer.setChartDisplay(options.display);
        std::cout << "Vulkan device " << renderer.deviceName() << std::endl;
        const auto camera = chart::presentationView(engine.actions().view(), options.display);
        const auto logicalSize = windowSize(window);
        const auto metres = startup.requestedView || startup.saved ? metresPerDrawablePixel(window, camera, logicalSize)
                                                                   : camera.metersPerPixel;
        runtime.load(startup, camera, logicalSize, metres, symbolMargin(symbols), std::make_shared<const ChartQuilt>());
        const auto coverageEvent = SDL_RegisterEvents(1);
        if (coverageEvent == static_cast<Uint32>(-1)) {
            throw std::runtime_error("Could not register cached chart coverage events");
        }

        return std::make_unique<Canvas>(data, engine, window, runtime, renderer, coverageEvent, symbols, automatic);
    };
    return plan;
}
} // namespace chart::app
namespace chart_api::chart::sdl {
SessionPlan plan(const EngineOptions& options) {
    if (auto valid = Options::validate(options); !valid)
        throw std::invalid_argument(valid.error().message);
    auto native = ::chart::app::sessionOptions(options);
    native.packDirectory = options.storage.packDirectory;
    if (native.packDirectory.empty())
        native.packDirectory = native.sources.cacheDirectory / "packs";
    ::chart::PackScope scope(std::make_shared<::chart::pack_roots_detail::Registry>());
    ::chart::setPackRoot(native.packDirectory);
    auto result = ::chart::app::displayPlan(std::move(native), nullptr);
    result.settings.configuration = options;
    return result;
}
} // namespace chart_api::chart::sdl

int chart_api::chart::sdl::run(JobRequest request, std::function<void(SessionPlan)> display,
                         std::function<void(const OverlayBenchmark&)> benchmark) {
    const auto navigationDatabase = request.configuration.storage.navigationDatabase;
    return ::chart::app::process(std::move(request), [&](const ::chart::app::Options& options, auto workers) {
        if (!options.overlayBenchmark) {
            auto plan = ::chart::app::displayPlan(options, std::move(workers));
            // The routes and the boat of a demo stay apart from the real ones.
            plan.settings.configuration.storage.navigationDatabase =
                options.overlayDemo ? options.sources.cacheDirectory / "overlay-demo.sqlite" : navigationDatabase;
            display(std::move(plan));
            return;
        }
        chart_api::chart::EngineOptions config;
        config.storage.cacheDirectory = options.sources.cacheDirectory;
        config.resources.gpuCacheMiB = options.rendering.cacheMiB;
        config.resources.gpuMemoryMiB = options.gpuMemoryMiB;
        config.resources.managedCpuMiB = options.managedCpuMiB;
        config.resources.preparationMiB = options.preparationMiB;
        config.display.samples = options.rendering.samples;
        config.display.mailbox = options.rendering.mailbox;
        config.diagnostics.profile = options.rendering.profile;
        benchmark({config,
                   ::chart::app::initialBounds(options.view.value_or(::chart::NoaaArea{-122.61, 37.72, -122.25, 37.89})),
                   options.view.has_value(), options.reliefEnabled, options.frames, options.width, options.height,
                   options.magnify, options.uiScale, options.rotation, options.tilt, options.reliefStyle,
                   options.snapshot});
    });
}
