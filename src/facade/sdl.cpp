#include "charts/basemap_runtime.hpp"
#include "core/daylight.hpp"
#include "core/raster.hpp"
#include "downloader/chart_provider.hpp"
#include "facade/runtime/noaa_view_loader.hpp"
#include "facade/runtime/palette_loader.hpp"
#include "facade/runtime/viewer.hpp"
#include "noaa/noaa_catalog.hpp"
#include "render/window_scale.hpp"
#include "residency.hpp"
#include "runtime.hpp"
#include "scene.hpp"
#ifdef CHART_API_CHART_QUERIES
#include "pin.hpp"
#endif
#include "scheduler/worker_pool.hpp"
#include "util/png_snapshot.hpp"
#include "viewer_surface.hpp"
#include "weather/overlay_ids.hpp"
#include "radar_state.hpp"
#include <SDL_vulkan.h>
#include <chart_api/chart/adapters/vulkan.hpp>

namespace chart_api::chart {
namespace {
namespace native = ::chart;
using detail::Scene;
using OwnedWindow = std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)>;
Provider sourceOf(const std::string& id) {
    const auto colon = id.find(':');
    if (colon == id.npos)
        return Provider::noaa;
    if (id.starts_with("file:") || std::isdigit(static_cast<unsigned char>(id.front())))
        return Provider::local;
    return static_cast<Provider>(native::chartProviderById(id.substr(0, colon)).value_or(native::ChartProvider::local));
}
struct Session : native::app::ChartRuntime {
    native::ChartPalette requestedPalette = options.sources.portrayal.palette;
    bool atlasMissing{}; // Only the basemap and the grid follow the palette so far.
    bool overzoom{}, rasterEligible{true};
    std::map<std::string, bool, std::less<>> depthGeometry;
    std::uint64_t revision{};
    native::SafetyConfiguration safety{options.sources.portrayalRevision, options.sources.portrayal};
    std::shared_ptr<native::ChartQuilt> quilt = std::make_shared<native::ChartQuilt>();
    native::ChartProviderSelection providers;
    std::optional<View> lastView;
    bool initial = true, stale = true, rasterPending = false;
    explicit Session(Scene& s, std::shared_ptr<native::ResourceManager> resources = {})
        : ChartRuntime(native::app::sessionOptions(s.settings, std::move(resources)), [&s] { s.wake(); }) {
        if (options.portrayal == native::app::Portrayal::noaa)
            raster.emplace(options.sources.cacheDirectory, options.sources.offline, options.sources.refresh, 0,
                           [&s] { s.wake(); });
    }
    void start(Scene& s) {
        auto plan = native::app::resolveStartup(options);
        if (!plan.requestedView && !plan.saved) {
            auto b = s.rendering.visibleBounds();
            plan.requestedView = native::ChartArea{b.west, b.south, b.east, b.north};
        }
        load(plan, s.camera.view(), s.camera.viewport(), s.camera.view().metersPerPixel,
             native::chartSymbolMarginPixels, quilt);
        providers = options.sources.selectedProviders();
        if (options.sources.enableNoaa && options.sources.localInputs.empty())
            providers.set(native::ChartProvider::noaa, true);
        s.loading = true;
        s.failed = false;
        s.limited = false;
        s.bus->publish(ChartLoading{});
    }
    void refreshStack(Scene& s, native::Renderer& renderer, View view, bool moved) {
        if (!moved && !stale)
            return;
        auto keys = activation.centerStack(view.center, providers, *quilt);
        if (!s.reference.empty() && std::ranges::find(keys, s.reference, &native::ChartStackEntry::id) == keys.end() &&
            (!stackCenter || *stackCenter == view.center)) {
            s.reference.clear();
            s.single = false;
            s.stackChanged = true;
        }
        if (stale) {
            // Apply display policy to every new activation plan. Filtering only
            // at toggle time misses sheets that have not arrived yet.
            std::optional<native::ChartQuilt> filtered;
            if (!rasterEligible) {
                filtered = *quilt;
                for (const auto& chart : charts)
                    if (chart->rasterPage)
                        filtered->hidden.insert(chart->id());
            }
            if (activation.update(providers, filtered ? *filtered : *quilt))
                s.bus->publish(ActiveChartsChanged{});
            native::presentPlan(*loader, activation, renderer, charts, terrain ? &*terrain : nullptr);
            {
                std::lock_guard lock(s.snapshotMutex);
                s.painted = activation.plan();
            }
            stale = false;
            s.invalidate();
        }
        auto& plan = activation.plan();
        std::unique_lock stackLock(s.snapshotMutex);
        s.stack.clear();
        double scale = native::displayedScale(view);
        for (auto& key : keys) {
            bool active = std::ranges::any_of(plan.charts, [&](auto& item) { return item.chart->id() == key.id; });
            auto lo = native::mercator(key.bounds.west, key.bounds.south),
                 hi = native::mercator(key.bounds.east, key.bounds.north);
            if (hi.x < lo.x)
                hi.x += native::worldWidth;
            s.stack.push_back({key.id,
                               key.name,
                               key.sharedCell,
                               sourceOf(key.id),
                               key.scale,
                               scale,
                               {lo.x, lo.y, hi.x, hi.y},
                               key.available,
                               std::ranges::find(plan.pending, key.id) != plan.pending.end(),
                               active,
                               s.hidden.contains(key.id),
                               key.replaced,
                               key.scale > 0 && scale < key.scale});
            auto& entry = s.stack.back();
            entry.s101 = key.s101;
            if (auto& index = options.sources.providerCatalogue; index) {
                if (auto found = index->find(key.id); found != index->end()) {
                    entry.edition = found->second.edition;
                    entry.update = found->second.update;
                    entry.issueDate = found->second.issueDate;
                }
            }
            if (auto resident = std::ranges::find_if(charts, [&](const auto& item) { return item->id() == key.id; });
                resident != charts.end()) {
                const auto& item = **resident;
                entry.raster = bool(item.rasterPage);
                if (auto& page = item.rasterPage; page) {
                    entry.rasterDepthUnits = page->depthUnits;
                    entry.edition = page->edition;
                    entry.update = page->revision;
                    entry.issueDate = page->publicationDate;
                } else if (auto it = depthGeometry.find(key.id); it != depthGeometry.end()) {
                    entry.hasContourOrSoundingGeometry = it->second;
                }
                entry.expectedUpdate = item.encSource.expectedUpdate;
                if (!item.issueDate.empty())
                    entry.issueDate = item.issueDate;
                if (item.safetyPortrayal)
                    entry.effectiveSafetyContourMeters = item.safetyPortrayal->effectiveContour;
            }
        }
        stackLock.unlock();
        bool zoom = std::ranges::any_of(s.stack, [](auto& e) { return e.active && e.overzoom; });
        if (std::exchange(overzoom, zoom) != zoom)
            s.bus->publish(OverzoomChanged{zoom});
        s.bus->publish(ChartStackChanged{});
    }
    void update(Scene& s, native::Renderer& renderer) {
        if (!loader)
            start(s);
        auto view = s.camera.view();
        auto logical = s.camera.viewport();
        auto display = options.display;
        display.layers = s.settings.display.layers;
        display.soundingUnit = static_cast<native::SoundingUnit>(s.settings.display.soundingUnits);
        display.visibility.mode = static_cast<native::DeclutterMode>(s.settings.display.declutter);
        display.visibility.soundingDensity = s.settings.display.soundingDensity;
        display.visibility.symbolDensity = s.settings.display.symbolDensity;
        if (!s.requested[unsigned(Layer::soundings)])
            display.layers &= ~native::layerBit(native::ChartLayer::soundings);
        if (!s.requested[unsigned(Layer::terrain)])
            display.layers &= ~native::layerBit(native::ChartLayer::relief);
        display.nautical = s.requested[unsigned(Layer::nauticalCharts)];
        if (!s.requested[unsigned(Layer::basemap)])
            display.layers &= ~native::basemapLayers;
        renderer.setChartDisplay(display);
        renderer.setAnnotationLayers(s.requested[unsigned(Layer::chartText)], s.requested[unsigned(Layer::lights)]);
        renderer.setSymbolScale(s.settings.display.symbolScale.value_or(1));
        auto desired = static_cast<native::ChartPalette>(s.settings.portrayal.palette);
        auto& palette = options.sources.portrayal.palette;
        // Charts with built-in symbols have fixed colors. They share the atlas, so it stays as it is.
        const auto builtIn = [](const auto& c) { return c->atlas && c->atlas->basic; };
        const auto fromCatalogue = [](const auto& c) { return c->atlas && !c->atlas->basic; };
        const bool cataloguedCharts = std::ranges::any_of(charts, fromCatalogue);
        if (desired != requestedPalette || (atlasMissing && cataloguedCharts)) {
            if (!paletteLoader)
                paletteLoader.emplace(options.sources.cacheDirectory, options.sources.catalogue, 0, [&s] { s.wake(); });
            paletteLoader->request(desired);
            requestedPalette = desired;
            atlasMissing = false;
        }
        if (auto update = paletteLoader ? paletteLoader->take() : std::nullopt; update && update->palette == desired) {
            const auto otherLayout = [&](const auto& c) { return fromCatalogue(c) && c->atlas->layout != update->atlas->layout; };
            const bool fixedColors = std::ranges::any_of(charts, builtIn);
            if (!cataloguedCharts && (fixedColors || !update->atlas)) {
                palette = desired;
                atlasMissing = true;
                s.bus->publish(PortrayalChanged{s.settings.portrayal.palette});
                s.invalidate();
            } else if (update->atlas && !fixedColors && !std::ranges::any_of(charts, otherLayout)) {
                if (!renderer.setAtlas(*update->atlas)) {
                    // Retry on an explicit reload or another palette request, never spin while over budget.
                    s.bus->publish(RenderingLimited{"Insufficient GPU memory for the symbol atlas"});
                } else {
                    palette = desired;
                    s.bus->publish(PortrayalChanged{s.settings.portrayal.palette});
                    s.invalidate();
                }
            } else
                s.bus->publish(RenderingLimited{update->error.empty() ? "Incompatible palette" : update->error});
        }
        renderer.setBasemapPalette(palette);
        renderer.setGraticule(
            s.requested[unsigned(Layer::graticule)]
                ? std::optional{native::GraticuleStyle{.palette = palette, .framed = s.requested[unsigned(Layer::graticuleFrame)]}}
                : std::nullopt);
        renderer.setNightShadow(s.requested[unsigned(Layer::nightShadow)]
                                    ? std::optional{native::subsolarPoint(native::utcNow())}
                                    : std::nullopt);
        view = native::presentationView(view, display);
        bool moved = lastView != view;
        if (std::exchange(s.stackChanged, false)) {
            quilt =
                std::make_shared<native::ChartQuilt>(native::ChartQuilt{s.hidden, s.reference, s.single, s.editions});
            stale = true;
        }
        const bool showRaster = s.requested[unsigned(Layer::rasterCharts)] && native::showsRasterCharts(view, display);
        if (std::exchange(rasterEligible, showRaster) != showRaster)
            stale = true;
        std::optional<native::ChartProviderSelection> changed;
        if (std::exchange(s.providersChanged, false)) {
            providers.mask = 0;
            for (auto p : s.settings.charts.providers)
                providers.set(static_cast<native::ChartProvider>(p), true);
            changed = providers;
            stale = true;
        }
        auto viewport = native::noaaViewport(view, logical);
        viewport.quilt = quilt;
        if (revision != s.revision) {
            revision = s.revision;
            auto portrayal = native::app::sessionOptions(s.settings, options.sources.resources).sources.portrayal;
            // The palette is a late-bound atlas, independent of chart geometry.
            portrayal.palette = safety.portrayal.palette;
            if (portrayal != safety.portrayal) {
                safety = {safety.revision + 1, portrayal};
                loader->requestSafety(safety, viewport);
            }
        }
        if (!initial || (moved && lastView) || changed)
            loader->requestViewport(viewport, changed);
        lastView = view;
        if (auto u = loader->take()) {
            for (auto& chart : u->charts)
                s.bus->publish(ChartReady{chart.id()});
            if (u->finished && u->error.empty() && u->failedCells.empty())
                s.failed = false;
            if (!u->error.empty()) {
                s.failed = true;
                s.bus->publish(ChartFailed{{}, u->error});
            }
            for (auto& [id, generation] : u->failedCells)
                s.bus->publish(ChartFailed{id, u->error});
            if (u->safety) {
                if (u->safety->effective.revision != options.sources.portrayalRevision) {
                    options.sources.portrayalRevision = u->safety->effective.revision;
                    s.bus->publish(PortrayalChanged{static_cast<Palette>(palette)});
                }
                activation.activatePortrayal(u->safety->effective.revision);
                stale = true;
            }
            for (const auto& id : u->retiredCells)
                depthGeometry.erase(id);
            for (const auto& item : u->charts) {
                if (item.rasterPage || item.tiles.empty())
                    continue;
                depthGeometry[item.id()] |= std::ranges::any_of(item.tiles, [](const auto& tile) {
                    return tile.layer == native::ChartLayer::contours || tile.layer == native::ChartLayer::soundings;
                });
            }
            native::applyResidents(*u, charts, renderer, activation, bounds, initial, stackCenter, limits, stale);
            if (u->finished)
                initial = false;
            s.invalidate();
        }
        refreshStack(s, renderer, view, moved);
        if (cacheCoverage.update(renderer, view, logical, !options.basemapOnly && !display.inspecting(),
                                 providers, quilt))
            s.invalidate();
        if (basemap.update(view, logical, view.metersPerPixel)) {
            renderer.setBasemap(basemap.renderSet());
            s.invalidate();
        }
        if (options.autoInstallBasemap())
            basemap.updateInstallation(loader->activity() == native::Activity::idle);
        const bool relief = native::usesRelief(view);
        Point pixels{logical.x * s.size.framebuffer.x / s.size.logical.x,
                     logical.y * s.size.framebuffer.y / s.size.logical.y};
        if (terrain) {
            auto f =
                terrain->update(view, logical, loader->activity(), relief, view.tilt > view.relief.tiltThreshold - 15,
                                !native::usesWorldOverview(view, logical), pixels);
            if (f.surface.changed || f.regionalReadyChanged) {
                renderer.setTerrainTiles(std::move(f.surface.tiles), f.surface.pending != 0);
                if (relief)
                    s.invalidate();
            }
        }
        if (raster) {
            if (s.requested[unsigned(Layer::rasterCharts)] && native::showsRasterCharts(view, display) &&
                !native::usesWorldOverview(view, logical)) {
                const auto [bounds, w, h, dpi] =
                    native::app::rasterViewport(view, logical, int(pixels.x), int(pixels.y), 1);
                if (raster->request(bounds, w, h, dpi))
                    rasterPending = true;
                if (auto u = raster->take()) {
                    rasterPending = false;
                    if (u->raster)
                        renderer.setRaster(*u->raster);
                    else
                        renderer.clearRaster();
                    s.invalidate();
                }
            } else {
                raster->suspend();
                renderer.clearRaster();
                rasterPending = false;
            }
        }
        s.loading = initial || rasterPending || loader->activity() == native::Activity::visible;
    }
};
struct WindowSurface final : detail::Surface {
    OwnedWindow owned;
    SDL_Window* window;
    std::unique_ptr<Session> session;
    native::Renderer renderer;
    std::shared_ptr<native::ResourceManager> budget;
    std::unique_ptr<native::app::ChartRuntime> reference;
    bool overlayOnly{};
    WindowSurface(Scene& s, SDL_Window* w, OwnedWindow handle, vulkan::Composition hooks,
                  const native::RendererOptions* viewer)
        : owned(std::move(handle)), window(w), session(viewer ? nullptr : std::make_unique<Session>(s)),
          renderer(window, viewer ? *viewer : session->options.rendering) {
        if (viewer)
            budget = viewer->resources;
        renderer.setComposition(hooks);
    }
    ~WindowSurface() override {
        reference.reset();
        session.reset();
    }
    std::shared_ptr<native::WorkerPool> inspectionPool() override {
        if (session)
            return session->pool;
        if (reference)
            return reference->pool;
        return {};
    }
    std::shared_ptr<native::ResourceManager> inspectionBudget() override {
        if (session)
            return session->options.sources.resources;
        return budget;
    }
    Presentation& presentation() override { return renderer; }
    SurfaceSize size() const override {
        int width{}, height{};
        SDL_Vulkan_GetDrawableSize(window, &width, &height);
        return {native::windowSize(window), {double(width), double(height)}};
    }
    std::string name() const override { return renderer.deviceName(); }
    void resize() override { renderer.resize(); }
    void update(Scene& s) override {
        native::PackScope packScope(s.mounts);
        if (!session) {
            // An overlay target never has charts to update.
            if (!reference && !overlayOnly)
                throw std::runtime_error("Session unavailable, detach and reattach target");
            return;
        }
        if (std::exchange(s.reload, false)) {
            auto resources = session->options.sources.resources;
            for (auto& c : session->charts)
                renderer.removeChart(*c);
            // Coverage is installed directly on the renderer, which survives a session reload.
            session->cacheCoverage.update(renderer, s.camera.view(), s.camera.viewport(), false, {}, {});
            renderer.clearRaster();
            renderer.setTerrainTiles({});
            session.reset();
            renderer.resetAtlas();
            {
                std::lock_guard lock(s.snapshotMutex);
                s.stack.clear();
                s.painted = {};
            }
            s.stackChanged = true;
            session = std::make_unique<Session>(s, std::move(resources));
        }
        session->update(s, renderer);
    }
#ifdef CHART_API_CHART_QUERIES
    PickResult features(Point p, double tolerance) override {
        auto result = renderer.pick(p, tolerance);
        PickResult hits;
        hits.truncated = result.truncated;
        hits.raster = result.rasterCoversChart;
        if (result.chartPlane)
            hits.position = GeoPosition{result.chartPlane->latitude, result.chartPlane->longitude};
        for (auto& f : result.chartFeatures) {
            if (!f.generation)
                continue;
            auto& v = f.generation->version();
            hits.features.push_back(
                {v.source, v.member, v.fingerprint, {}, {}, f.ordinal, std::make_shared<detail::Pin>(f.generation)});
            hits.points.push_back({f.symbol, {f.position.latitude, f.position.longitude}, f.distancePixels,
                                   f.sounding ? f.sounding->encodedDepth : std::nullopt});
        }
        return hits;
    }
#endif
    std::vector<OverlayHit> pick(Point p, double tolerance) override { return renderer.pickOverlays(p, tolerance); }
    OverlayBatchResult apply(Scene& s, OverlayBatch batch) override {
        auto result = renderer.applyOverlayBatch(std::move(batch));
        if (!result.rejected.empty())
            s.bus->publish(OverlayUnavailable{result.rejected});
        return result;
    }
    bool present(Scene& s, Image* capture) override {
        renderer.setViewport(s.customRect ? std::optional{s.rect} : std::nullopt);
        if (capture)
            renderer.requestSnapshot();
        auto radar = detail::RadarAccess::take(s.radar, std::chrono::steady_clock::now());
        // Taking the mailbox consumes the expiry deadline. A failed frame
        // still owes a redraw, but completed mapped writes are never retried.
        bool drawn;
        try {
            drawn = renderer.draw(s.camera.view(), radar);
        } catch (...) {
            s.invalidate();
            detail::RadarAccess::report(s.radar, radar);
            throw;
        }
        if (!drawn) s.invalidate();
        detail::RadarAccess::report(s.radar, radar);
        if (!drawn) return false;
        auto report = renderer.visibilityReport();
        s.stats.activity = renderer.geometryActivity();
        s.stats.limitedOverlays = report.resourceLimitedOverlays;
        bool forecastLimited = std::ranges::any_of(renderer.unavailableOverlays(), forecast::weatherId);
        if (s.weatherGpuLimited.exchange(forecastLimited) != forecastLimited)
            s.bus->publish(WeatherChanged{WeatherChanged::availability});
        s.animating = report.terrainTransitionPending || renderer.terrainHierarchyMayAdvance() ||
                      (renderer.chartGeometryUploadPending() && renderer.chartGeometryUploadMayRetry()) ||
                      (report.resourceLimitedRasterPages && renderer.chartRasterUploadMayRetry()) ||
                      (report.resourceLimitedRelief && renderer.reliefUploadMayRetry());
        s.limited = report.resourceLimitedTiles || report.resourceLimitedRelief || report.resourceLimitedOverlays;
        auto& a = s.available;
        auto old = a;
        a.fill(false);
        a[unsigned(Layer::tides)] = old[unsigned(Layer::tides)];
        a[unsigned(Layer::currents)] = old[unsigned(Layer::currents)];
        a[unsigned(Layer::ownship)] = old[unsigned(Layer::ownship)];
        a[unsigned(Layer::rangeRings)] = old[unsigned(Layer::rangeRings)];
        a[unsigned(Layer::userOverlays)] = report.visibleOverlays != 0;
        a[unsigned(Layer::terrain)] = report.submittedTerrainTriangles != 0;
        for (unsigned i = 0; i < unsigned(Layer::terrain); ++i)
            a[i] = (report.visibleLayers & (1u << i)) != 0;
        a[unsigned(Layer::graticule)] = report.graticule;
        a[unsigned(Layer::graticuleFrame)] = report.graticuleFrame;
        a[unsigned(Layer::nightShadow)] = native::usesWorldOverview(s.camera.view(), s.camera.viewport());
        a[unsigned(Layer::basemap)] = report.visibleBasemapPages != 0;
        a[unsigned(Layer::rasterCharts)] = (report.visibleLayers & (1u << unsigned(Layer::rasterCharts))) != 0;
        a[unsigned(Layer::chartText)] = report.chartText;
        a[unsigned(Layer::lights)] = report.lightFigures;
        a[unsigned(Layer::nauticalCharts)] =
            (report.visibleLayers & native::nauticalChartLayers) || a[unsigned(Layer::rasterCharts)];
        a[unsigned(Layer::underwaterRelief)] = a[unsigned(Layer::terrain)] && s.camera.view().relief.showWater;
        auto depth = [](auto layers) {
            return layers[unsigned(Layer::depthAreas)] || layers[unsigned(Layer::depthContours)] ||
                   layers[unsigned(Layer::soundings)];
        };
        if (depth(old) != depth(a))
            s.bus->publish(DepthAvailabilityChanged{depth(a)});
        if (old[unsigned(Layer::nauticalCharts)] != a[unsigned(Layer::nauticalCharts)])
            s.bus->publish(CoverageChanged{a[unsigned(Layer::nauticalCharts)]});
        if (session && !renderer.basemapViewReady() && renderer.basemapUploadMayRetry())
            s.animating = true;
        if (session &&
            session->basemap.confirmPresentation(renderer.basemapViewReady(), renderer.supersededBasemapPages()))
            s.animating = true;
        if (capture) {
            auto frame = renderer.takeSnapshot();
            if (!frame)
                throw std::runtime_error("Snapshot unavailable");
            *capture = {frame->width, frame->height, std::move(frame->rgba)};
        }
        return true;
    }
    void save(const std::filesystem::path& path, Image image) override {
        native::writePngSnapshot(path, {{}, image.width, image.height, std::move(image.rgba)});
    }
};
struct WindowTarget final : detail::Target {
    SDL_Window* window{};
    unsigned width{}, height{};
    vulkan::Composition hooks;
    bool overlayOnly{};
    const native::RendererOptions* viewer{};
    native::Renderer* device{};
    std::unique_ptr<native::app::ChartRuntime> reference;
    std::unique_ptr<detail::Surface> open(Scene& s) override {
        native::PackScope packScope(s.mounts);
        OwnedWindow owned(nullptr, SDL_DestroyWindow);
        if (!window && width && height && width <= 16384 && height <= 16384)
            owned.reset(SDL_CreateWindow("BBN offscreen", 0, 0, width, height, SDL_WINDOW_HIDDEN | SDL_WINDOW_VULKAN));
        if (!window && !owned)
            throw std::invalid_argument("A Vulkan SDL window is required");
        auto w = window ? window : owned.get();
        std::optional<native::RendererOptions> graphics;
        if (overlayOnly)
            graphics = native::app::sessionOptions(s.settings).rendering;
        auto surface = std::make_unique<WindowSurface>(s, w, std::move(owned), hooks, graphics ? &*graphics : viewer);
        surface->reference = std::move(reference);
        surface->overlayOnly = overlayOnly;
        device = &surface->renderer;
        return surface;
    }
};
} // namespace
RenderTarget sdl::windowTarget(SDL_Window* window) {
    return vulkan::windowTarget(window, {});
}
RenderTarget sdl::overlayTarget(SDL_Window* window) {
    auto target = std::make_shared<WindowTarget>();
    target->window = window;
    target->overlayOnly = true;
    return RenderTarget(target);
}
RenderTarget sdl::offscreenTarget(unsigned width, unsigned height) {
    auto t = std::make_shared<WindowTarget>();
    t->width = width;
    t->height = height;
    return RenderTarget(t);
}
RenderTarget vulkan::windowTarget(SDL_Window* window, Composition hooks) {
    auto t = std::make_shared<WindowTarget>();
    t->window = window;
    t->hooks = hooks;
    return RenderTarget(t);
}
} // namespace chart_api::chart

namespace chart::app {
Renderer& attachViewerSurface(chart_api::chart::Engine& engine, SDL_Window* window, const RendererOptions& options,
                              std::unique_ptr<ChartRuntime> runtime) {
    auto t = std::make_shared<chart_api::chart::WindowTarget>();
    t->window = window;
    t->viewer = &options;
    t->reference = std::move(runtime);
    auto result = engine.rendering().attach(chart_api::chart::RenderTarget(t));
    if (!result)
        throw std::runtime_error(result.error().message);
    return *t->device;
}
} // namespace chart::app
