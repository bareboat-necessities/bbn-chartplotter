#include "scene.hpp"
#ifndef CHART_API_CHART_CAMERA_ONLY
#include "scheduler/resource_manager.hpp"
#endif

namespace chart_api::chart {
namespace {
using detail::Clock;
Error invalidSurface() {
    return {ErrorCode::invalidArgument, "Invalid surface or viewport"};
}
bool fits(Viewport r, Point size) {
    return r.x >= 0 && r.y >= 0 && r.width >= 1 && r.height >= 1 && r.x + r.width <= size.x && r.y + r.height <= size.y;
}
bool valid(Point size) {
    return size.x >= 1 && size.y >= 1 && size.x <= 131072 && size.y <= 131072;
}
} // namespace
detail::Scene::Scene(Events& e, Options& o) : bus(e.bus), options(o), settings(o.snapshot()) {
    auto& d = settings.display;
    size.logical = size.framebuffer = {double(d.width), double(d.height)};
    rect = {0, 0, size.logical.x, size.logical.y};
    camera.setViewport(size.logical);
    configure(settings, true);
    camera.fit({-::chart::worldWidth / 2, -::chart::worldWidth / 2, ::chart::worldWidth / 2, ::chart::worldWidth / 2},
               size.logical, 1, d.rotation.value_or(0), d.tilt.value_or(0));
    publishState();
    if (settings.charts.view)
        (void)actions.fitBounds(*settings.charts.view);
    home = camera.view();
    past.clear();
    dirty = true;
}
void detail::Scene::configure(const EngineOptions& o, bool initial) {
    auto& d = o.display;
    auto& t = o.terrain;
    auto before = camera.view();
    camera.setReliefEnabled(t.enabled);
    camera.setReliefStyle({t.tiltThreshold, t.landExaggeration, t.depthExaggeration,
                           static_cast<ReliefPresentation>(t.mode), t.shadeStrength, t.lightAzimuth, t.lightElevation,
                           t.opacity, t.lodErrorPixels, t.showLand, t.showWater, t.showLabels, t.showAids});
    if (!initial) {
        if (d.rotation != settings.display.rotation)
            camera.orient(d.rotation.value_or(0) - camera.view().rotation, 0, local(middle()));
        if (d.tilt != settings.display.tilt)
            camera.orient(0, d.tilt.value_or(0) - camera.view().tilt, local(middle()));
        changed(before, false);
        if (o.charts.view != settings.charts.view && o.charts.view)
            (void)actions.fitBounds(*o.charts.view);
        if (o.charts.providers != settings.charts.providers)
            providersChanged = true;
        if (o.charts.area != settings.charts.area || o.charts.rasterScaling != settings.charts.rasterScaling ||
            o.portrayal.mode != settings.portrayal.mode || o.portrayal.language != settings.portrayal.language ||
            o.terrain.providers != settings.terrain.providers || (o.terrain.enabled && !settings.terrain.enabled) ||
            o.basemap.only != settings.basemap.only || (o.basemap.enabled && !settings.basemap.enabled) ||
            o.charts.localInputs != settings.charts.localInputs || o.charts.noaaCells != settings.charts.noaaCells ||
            o.charts.remoteCells != settings.charts.remoteCells ||
            o.network.chartsOffline() != settings.network.chartsOffline() ||
            o.basemap.autoDownload != settings.basemap.autoDownload ||
            o.terrain.autoDownload != settings.terrain.autoDownload ||
            o.storage.cacheDirectory != settings.storage.cacheDirectory)
            reload = true;
    }
    if (initial)
        requested.fill(true);
    for (unsigned i = 0; i <= unsigned(Layer::terrain); i++)
        requested[i] = (d.layers & (1u << i)) != 0;
    requested[unsigned(Layer::terrain)] &= t.enabled;
    requested[unsigned(Layer::underwaterRelief)] = t.showWater;
    requested[unsigned(Layer::soundings)] &= d.soundings;
    requested[unsigned(Layer::nauticalCharts)] = d.nautical && !o.basemap.only;
    requested[unsigned(Layer::basemap)] = o.basemap.enabled;
    requested[unsigned(Layer::graticule)] = d.graticule.value_or(true);
    requested[unsigned(Layer::graticuleFrame)] = d.graticuleFrame;
    requested[unsigned(Layer::nightShadow)] = d.nightShadow.value_or(false);
    requested[unsigned(Layer::tides)] = o.hydro.tides;
    requested[unsigned(Layer::currents)] = o.hydro.currents;
}
void detail::Scene::sync() {
    {
        std::lock_guard lock(bus->mutex);
        if (revision == bus->latestRevision)
            return;
        revision = bus->latestRevision;
    }
    auto o = options.snapshot();
    configure(o, false);
    settings = std::move(o);
    publishState();
    invalidate();
}
void detail::Scene::invalidate() {
    if (!std::exchange(dirty, true) && running)
        bus->publish(RedrawRequested{});
}
void detail::Scene::wake() {
    if (!pending.exchange(true))
        bus->publish(RedrawRequested{});
}
void detail::Scene::close() {
    {
        std::lock_guard lock(overlayState.mutex);
        overlayState.closed = true;
    }
    {
        std::lock_guard lock(nav.mutex);
        nav.closed = true;
    }
#ifndef CHART_API_CHART_CAMERA_ONLY
    weather.shutdown();
#endif
    closed = true;
    running = false;
#ifdef CHART_API_CHART_QUERIES
    queries.enableContexts(false);
#endif
    rendering.detach();
}
Result<void> Rendering::attach(RenderTarget target) {
    if (scene.closed || scene.surface || !target.target)
        return Error{ErrorCode::invalidState, "Cannot attach target"};
    try {
        scene.sync();
        auto surface = target.target->open(scene);
        auto size = surface->size();
        if (auto r = resize(size); !r)
            return r;
        scene.stats = {};
        scene.stats.device = surface->name();
        {
            std::lock_guard lock(scene.nav.mutex);
            scene.nav.dirty = true;
        }
        scene.overlayState.reset = true;
        scene.surface = std::move(surface);
        scene.publishStats();
        scene.publishState();
        scene.invalidate();
        return {};
    } catch (const std::exception& ex) {
        return Error{ErrorCode::rendering, ex.what()};
    }
}
Presentation* Rendering::presentation() const noexcept {
    return scene.surface ? &scene.surface->presentation() : nullptr;
}
void Rendering::detach() {
#ifndef CHART_API_CHART_CAMERA_ONLY
    scene.weather.detach();
#endif
    scene.surface.reset();
    scene.pending = false;
    scene.animating = false;
    {
        std::lock_guard lock(scene.snapshotMutex);
        scene.stack.clear();
        scene.painted = {};
    }
    scene.loading = false;
    scene.available.fill(false);
    scene.reload = false;
    scene.stackChanged = true;
    scene.suspended = false;
    scene.stats = {};
    scene.publishStats();
    scene.publishState();
}
Result<void> Rendering::resize(SurfaceSize size) {
    if (!valid(size.logical) || !valid(size.framebuffer))
        return invalidSurface();
    scene.size = size;
    if (!scene.customRect || !fits(scene.rect, size.logical)) {
        scene.rect = {0, 0, size.logical.x, size.logical.y};
        scene.customRect = false;
    }
    scene.actions.setViewport({scene.rect.width, scene.rect.height});
    if (scene.surface)
        scene.surface->resize();
    scene.invalidate();
    return {};
}
Result<void> Rendering::setViewport(Viewport rect) {
    if (!fits(rect, scene.size.logical))
        return invalidSurface();
    scene.rect = rect;
    scene.customRect = rect != Viewport{0, 0, scene.size.logical.x, scene.size.logical.y};
    scene.actions.setViewport({rect.width, rect.height});
    scene.invalidate();
    return {};
}
Result<void> Rendering::update() {
    if (!scene.running)
        return Error{ErrorCode::invalidState, "Engine not started"};
    try {
        scene.sync();
        scene.pending = false;
        scene.tick();
        const auto view = scene.camera.view();
        auto changes = scene.overlayState.take(::chart::displayedScale(view), view.rotation,
                                               scene.requested[unsigned(Layer::userOverlays)]);
        scene.navigate(changes);
#ifdef CHART_API_CHART_QUERIES
        scene.sample();
#endif
        if (scene.surface && (!changes.upsert.empty() || !changes.remove.empty())) {
            scene.surface->apply(scene, std::move(changes));
            scene.invalidate();
        }
        if (scene.surface) {
            auto size = scene.surface->size();
            scene.suspended = !valid(size.logical) || !valid(size.framebuffer);
            if (size.logical != scene.size.logical || size.framebuffer != scene.size.framebuffer) {
                if (!valid(size.logical) || !valid(size.framebuffer))
                    return {};
                if (auto r = resize(size); !r)
                    return r;
            }
#ifndef CHART_API_CHART_CAMERA_ONLY
            scene.weather.update();
#endif
            scene.surface->update(scene);
        }
        scene.publishState();
        return {};
    } catch (const std::exception& e) {
        scene.bus->publish(RenderingLimited{e.what()});
        return Error{ErrorCode::rendering, e.what()};
    }
}
void Rendering::requestFrame() {
    scene.invalidate();
}
bool Rendering::needsFrame() const {
#ifndef CHART_API_CHART_CAMERA_ONLY
    if (auto expiry = scene.radar.deadline(); scene.running && !scene.suspended && scene.surface &&
        (scene.radar.pending() || (expiry && *expiry <= Clock::now()))) return true;
#endif
    return scene.running && !scene.suspended && scene.surface &&
           (scene.dirty || scene.nav.turning || scene.pending || scene.animating || scene.transition);
}
std::optional<Clock::time_point> Rendering::nextDeadline() const {
    if (needsFrame())
        return Clock::now();
    auto result = scene.settle;
#ifndef CHART_API_CHART_CAMERA_ONLY
    if (auto expiry = scene.radar.deadline(); scene.surface && !scene.suspended && expiry && (!result || *expiry < *result))
        result = expiry;
#endif
    if (scene.nav.deadline && (!result || *scene.nav.deadline < *result))
        result = scene.nav.deadline;
    if (scene.stationDeadline && (!result || *scene.stationDeadline < *result))
        result = scene.stationDeadline;
    auto expiry = scene.overlayState.next;
    if (expiry && (!result || *expiry < *result))
        result = expiry;
    return result;
}
FrameStatistics Rendering::statistics() const {
    std::lock_guard lock(scene.snapshotMutex);
    return scene.presented;
}
Result<bool> Rendering::draw(Image* capture) {
    if (!scene.running || !scene.surface)
        return Error{ErrorCode::invalidState, "No active render target"};
    try {
        if (scene.suspended)
            return false;
        auto start = Clock::now();
#ifndef CHART_API_CHART_CAMERA_ONLY
        scene.weather.update();
#endif
        if (!scene.surface->present(scene, capture))
            return false;
        scene.dirty = false;
        scene.stats.lastFrameMilliseconds = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        scene.stats.lastPresented = scene.camera.view();
        ++scene.stats.presented;
        scene.publishStats();
        scene.publishState();
        scene.bus->publish(FramePresented{scene.stats.presented, *scene.stats.lastPresented});
        return true;
    } catch (const std::exception& e) {
        std::string reason = e.what();
        if (reason.find("DEVICE_LOST") != std::string::npos || reason.find("device lost") != std::string::npos)
            scene.bus->publish(DeviceLost{});
        else
            scene.bus->publish(RenderingLimited{reason});
        return Error{ErrorCode::rendering, reason};
    }
}
#ifndef CHART_API_CHART_CAMERA_ONLY
ResourceUsage Rendering::memory() const {
    if (scene.surface)
        if (auto budget = scene.surface->inspectionBudget()) {
            auto data = budget->snapshot();
            return {data.cpuBytes, data.gpuBytes, data.peakCpuBytes, data.peakGpuBytes};
        }
    return {};
}
#endif
Result<bool> Rendering::renderFrame() {
    return draw(nullptr);
}
Result<Image> Rendering::capture() {
    Image image;
    auto result = draw(&image);
    if (!result)
        return result.error();
    if (!result.value())
        return Error{ErrorCode::unavailable, "No frame presented"};
    return image;
}
Result<void> Rendering::snapshot(const std::filesystem::path& path) {
    auto image = capture();
    if (!image)
        return image.error();
    try {
        scene.surface->save(path, std::move(image).value());
        return {};
    } catch (const std::exception& e) {
        return Error{ErrorCode::storage, e.what()};
    }
}
GeoBounds Rendering::visibleBounds() const {
    auto state = scene.snapshot();
    auto b = ::chart::viewportBounds(state.view, state.viewport);
    auto lo = ::chart::toGeographic({b.west, b.south}), hi = ::chart::toGeographic({b.east, b.north});
    if (b.east - b.west >= ::chart::worldWidth)
        return {-180, lo.latitude, 180, hi.latitude};
    return {lo.longitude, lo.latitude, hi.longitude, hi.latitude};
}
double Rendering::metersPerPixel() const {
    return ::chart::groundMetresPerPixel(scene.snapshot().view);
}
GeoPosition Rendering::screenToGeo(Pixel p, PixelSpace space) const {
    auto state = scene.snapshot();
    auto size = state.size;
    if (space == PixelSpace::framebuffer) {
        p.x *= size.logical.x / size.framebuffer.x;
        p.y *= size.logical.y / size.framebuffer.y;
    }
    auto v = state.viewport;
    auto geo = ::chart::ChartCoordinates(state.view, v, v).geoAtScreen({p.x - state.rect.x, p.y - state.rect.y});
    return {geo.latitude, geo.longitude};
}
Pixel Rendering::geoToScreen(GeoPosition p, PixelSpace space) const {
    auto state = scene.snapshot();
    auto size = state.size;
    auto v = state.viewport;
    auto pixel = ::chart::ChartCoordinates(state.view, v, v).screenAtGeo({p.longitude, p.latitude});
    pixel.x += state.rect.x;
    pixel.y += state.rect.y;
    if (space == PixelSpace::framebuffer) {
        pixel.x *= size.framebuffer.x / size.logical.x;
        pixel.y *= size.framebuffer.y / size.logical.y;
    }
    return pixel;
}
} // namespace chart_api::chart
