#include "scene.hpp"
#include <numbers>
namespace chart_api::chart {
namespace {
bool valid(Point p) {
    return std::isfinite(p.x) && std::isfinite(p.y);
}
bool valid(GeoPosition p) {
    return std::abs(p.latitude) <= 90 && std::abs(p.longitude) <= 180;
}
Error invalid() {
    return {ErrorCode::invalidArgument, "Invalid view parameter"};
}
} // namespace
void detail::Scene::push(std::deque<View>& history, View v) {
    if (history.size() == 64)
        history.pop_front();
    history.push_back(v);
}
void detail::Scene::changed(View before, bool remember) {
    auto after = camera.view();
    publishState();
    if (after == before)
        return;
    if (remember) {
        push(past, before);
        future.clear();
        transition.reset();
    }
    settle = Clock::now() + std::chrono::milliseconds(150);
    if (running)
        bus->publish(ViewChanged{after});
    invalidate();
}
void detail::Scene::tick() {
    auto now = Clock::now();
    if (transition) {
        const auto t =
            std::clamp(std::chrono::duration<double>(now - transition->start) / transition->duration, 0., 1.);
        auto before = camera.view(), v = before;
        const auto u = t * t * (3 - 2 * t);
        v.center = {std::lerp(transition->from.x, transition->to.x, u),
                    std::lerp(transition->from.y, transition->to.y, u)};
        camera.restore(v, camera.viewport());
        changed(before, false);
        if (t >= 1)
            transition.reset();
    }
    if (!transition && settle && now >= *settle) {
        settle.reset();
        bus->publish(ViewSettled{camera.view()});
    }
}
View Actions::view() const {
    return scene.snapshot().view;
}
Point Actions::viewport() const {
    return scene.snapshot().viewport;
}
void Actions::setViewport(Point size) {
    if (!valid(size) || size.x <= 0 || size.y <= 0)
        return;
    auto before = view();
    scene.camera.setViewport(size);
    scene.rect.width = size.x;
    scene.rect.height = size.y;
    scene.changed(before, false);
    scene.invalidate();
}
void Actions::fit(Bounds b, Point size, double fraction, double rotation, double tilt) {
    if (!b.valid() || !valid(size) || size.x <= 0 || size.y <= 0 || !std::isfinite(fraction) || fraction <= 0 ||
        !std::isfinite(rotation) || !std::isfinite(tilt))
        return;
    auto before = view();
    scene.rect.width = size.x;
    scene.rect.height = size.y;
    scene.camera.fit(b, size, fraction, rotation, tilt);
    scene.changed(before);
}
void Actions::restore(View v, Point size) {
    if (!valid(v.center) || !valid(size) || size.x <= 0 || size.y <= 0 || !std::isfinite(v.metersPerPixel) ||
        v.metersPerPixel <= 0 || !std::isfinite(v.rotation) || !std::isfinite(v.tilt))
        return;
    auto before = view();
    scene.rect.width = size.x;
    scene.rect.height = size.y;
    scene.camera.restore(v, size);
    scene.changed(before);
}
void Actions::setReliefEnabled(bool enabled) {
    (void)(enabled ? scene.layers.show(Layer::terrain) : scene.layers.hide(Layer::terrain));
}
void Actions::setReliefStyle(ReliefStyle style) {
    auto r = scene.options.replace([&](EngineOptions& o) {
        auto& t = o.terrain;
        t.tiltThreshold = style.tiltThreshold;
        t.landExaggeration = style.landExaggeration;
        t.depthExaggeration = style.depthExaggeration;
        t.mode = static_cast<TerrainMode>(style.mode);
        t.shadeStrength = style.shadeStrength;
        t.lightAzimuth = style.lightAzimuth;
        t.lightElevation = style.lightElevation;
        t.opacity = style.opacity;
        t.lodErrorPixels = style.lodErrorPixels;
        t.showLand = style.showLand;
        t.showWater = style.showWater;
        t.showLabels = style.showLabels;
        t.showAids = style.showAids;
    });
    if (r)
        scene.sync();
}
void Actions::panByPixels(Pixel p) {
    if (!valid(p))
        return;
    auto before = view();
    scene.camera.pan(p);
    scene.changed(before);
}
void Actions::transform(double ratio, Pixel from, Pixel to, double rotation, double tilt) {
    if (!valid(from) || !valid(to) || !(ratio > 0) || !std::isfinite(ratio) || !std::isfinite(rotation) ||
        !std::isfinite(tilt))
        return;
    auto before = view();
    scene.camera.transform(ratio, scene.local(from), scene.local(to), rotation, tilt);
    scene.changed(before);
}
void Actions::orient(double angle, double tilt, Pixel anchor) {
    transform(1, anchor, anchor, angle, tilt);
}
void Actions::zoomAt(Pixel p, double magnification) {
    if (magnification > 0)
        transform(1 / magnification, p, p);
}
void Actions::zoomIn() {
    zoomAt(scene.middle(), std::numbers::sqrt2);
}
void Actions::zoomOut() {
    zoomAt(scene.middle(), 1 / std::numbers::sqrt2);
}
void Actions::setRotation(double angle) {
    rotateBy(angle - view().rotation);
}
void Actions::rotateBy(double angle) {
    orient(angle, 0, scene.middle());
}
void Actions::setTilt(double tilt) {
    orient(0, tilt - view().tilt, scene.middle());
}
Result<void> Actions::centerOn(GeoPosition p) {
    if (!valid(p))
        return invalid();
    auto v = view();
    v.center = ::chart::mercator(p.longitude, p.latitude);
    restore(v, viewport());
    return {};
}
Result<void> Actions::panByDegrees(double latitude, double longitude) {
    auto p = scene.rendering.screenToGeo(scene.middle());
    return centerOn({p.latitude + latitude, std::remainder(p.longitude + longitude, 360.)});
}
Result<void> Actions::zoomAtPosition(GeoPosition p, double factor) {
    if (!valid(p) || !std::isfinite(factor) || factor <= 0)
        return invalid();
    zoomAt(scene.rendering.geoToScreen(p), factor);
    return {};
}
Result<void> Actions::openCell(std::string id) {
    if (id.empty())
        return invalid();
    auto r = scene.options.replace([&](EngineOptions& config) {
        auto& options = config.charts;
        auto& cells = id.find(':') == id.npos ? options.noaaCells : options.remoteCells;
        if (std::ranges::find(cells, id) == cells.end())
            cells.push_back(std::move(id));
    });
    if (!r)
        return r.error();
    scene.sync();
    return reloadVisibleCharts();
}
Result<void> Actions::setScale(double scale) {
    if (!std::isfinite(scale) || scale <= 0)
        return invalid();
    zoomAt(scene.middle(), ::chart::displayedScale(view()) / scale);
    return {};
}
Result<void> Actions::fitBounds(GeoBounds b) {
    if (!valid(GeoPosition{b.south, b.west}) || !valid(GeoPosition{b.north, b.east}) || b.south >= b.north ||
        b.east == b.west || (b.west == 180 && b.east == -180))
        return invalid();
    auto lo = ::chart::mercator(b.west, b.south), hi = ::chart::mercator(b.east, b.north);
    if (hi.x < lo.x)
        hi.x += ::chart::worldWidth;
    fit({lo.x, lo.y, hi.x, hi.y}, viewport(), 1, view().rotation, view().tilt);
    return {};
}
Result<void> Actions::fitWeather() {
    if (scene.closed)
        return Error{ErrorCode::invalidState, "Engine stopped"};
#ifdef CHART_API_CHART_CAMERA_ONLY
    return Error{ErrorCode::unsupported, "Weather unavailable in this build"};
#else
    auto weather = scene.weather.state();
    if (!weather.inventory)
        return Error{ErrorCode::unavailable, "No forecast loaded"};
    if (weather.bounds.east > 180)
        weather.bounds.east -= 360;
    return fitBounds(weather.bounds);
#endif
}
Result<void> Actions::fitChart(const std::string& id) {
    auto item = std::ranges::find(scene.stack, id, &ChartEntry::id);
    if (item == scene.stack.end() || !item->coverage.valid())
        return Error{ErrorCode::noCoverage, "Chart bounds unavailable"};
    fit(item->coverage, viewport());
    return {};
}
void Actions::rememberHome() {
    scene.home = view();
}
void Actions::goHome() {
    restore(scene.home, viewport());
}
void Actions::resetView() {
    fit({-::chart::worldWidth / 2, -::chart::worldWidth / 2, ::chart::worldWidth / 2, ::chart::worldWidth / 2},
        viewport(), 1);
}
bool Actions::previousView() {
    if (scene.past.empty())
        return false;
    cancelTransition();
    auto before = view();
    scene.push(scene.future, before);
    scene.camera.restore(scene.past.back(), viewport());
    scene.past.pop_back();
    scene.changed(before, false);
    return true;
}
bool Actions::nextView() {
    if (scene.future.empty())
        return false;
    cancelTransition();
    auto before = view();
    scene.push(scene.past, before);
    scene.camera.restore(scene.future.back(), viewport());
    scene.future.pop_back();
    scene.changed(before, false);
    return true;
}
Result<void> Actions::transitionTo(GeoPosition p, std::chrono::milliseconds duration) {
    if (!valid(p) || duration.count() < 0)
        return invalid();
    if (!duration.count())
        return centerOn(p);
    auto from = view().center;
    scene.push(scene.past, view());
    scene.future.clear();
    scene.transition =
        detail::Transition{from, ::chart::nearestWorldCopy(::chart::mercator(p.longitude, p.latitude), from.x),
                           detail::Clock::now(), duration};
    scene.invalidate();
    return {};
}
void Actions::cancelTransition() {
    scene.transition.reset();
}
Result<void> Actions::openChart(std::filesystem::path path) {
    if (path.empty())
        return invalid();
    auto r = scene.options.replace([&](EngineOptions& config) {
        auto& o = config.charts;
        o.localInputs.push_back(std::move(path));
        o.automaticRegionalProviders = false;
    });
    if (!r)
        return r.error();
    scene.sync();
    return reloadVisibleCharts();
}
Result<void> Actions::reloadVisibleCharts() {
    if (scene.closed)
        return Error{ErrorCode::invalidState, "Engine stopped"};
    scene.reload = true;
    scene.invalidate();
    return {};
}
ActionState Actions::state(ActionId id) const {
    static constexpr std::array names{
        "zoomIn",      "zoomOut",          "goHome",    "previousView", "nextView", "northUp",     "toggleRelief",
        "refresh",     "cancelTransition", "resetView", "centerOn",     "setScale", "setRotation", "setTilt",
        "panByPixels", "fitBounds",        "fitChart",  "openChart",    "snapshot", "zoomAt",      "openCell",
        "fitWeather"};
    using P = Parameter;
    static constexpr std::array parameters{P::none,    P::none,       P::none,   P::none,   P::none,     P::none,
                                           P::none,    P::none,       P::none,   P::none,   P::position, P::denominator,
                                           P::degrees, P::degrees,    P::pixels, P::bounds, P::chartId,  P::path,
                                           P::path,    P::zoomAnchor, P::cell,   P::none};
    static_assert(names.size() == parameters.size() && names.size() == unsigned(ActionId::count));
    auto index = static_cast<size_t>(id);
    if (index >= names.size())
        return {id, "", false, false, false, false, "Unknown action"};
    bool available = id != ActionId::snapshot || (scene.surface && scene.running);
    bool enabled = !scene.closed && available;
    if (id == ActionId::fitWeather) {
#ifdef CHART_API_CHART_CAMERA_ONLY
        available = enabled = false;
#else
        enabled &= bool(scene.weather.state().inventory);
#endif
    }
    if (id == ActionId::previousView)
        enabled &= !scene.past.empty();
    if (id == ActionId::nextView)
        enabled &= !scene.future.empty();
    if (id == ActionId::cancelTransition)
        enabled &= scene.transition.has_value();
    bool checked = (id == ActionId::northUp && view().rotation == 0) ||
                   (id == ActionId::toggleRelief && scene.layers.status(Layer::terrain).requested);
    return {id,
            std::string("action.") + names[index],
            enabled,
            checked,
            available,
            id == ActionId::refresh && scene.loading,
            enabled ? "" : "Action unavailable in current view",
            parameters[index]};
}
std::vector<ActionState> Actions::registry() const {
    std::vector<ActionState> out;
    for (unsigned i = 0; i < unsigned(ActionId::count); ++i)
        out.push_back(state(ActionId(i)));
    return out;
}
Result<void> Actions::execute(ActionId id, const Argument& arg) {
    auto descriptor = state(id);
    if (!descriptor.enabled)
        return Error{ErrorCode::invalidState, descriptor.disabledReason};
    if (descriptor.parameter == Parameter::none && !std::holds_alternative<std::monostate>(arg))
        return invalid();
    switch (id) {
    case ActionId::resetView:
        resetView();
        break;
    case ActionId::centerOn:
        if (auto p = std::get_if<GeoPosition>(&arg))
            return centerOn(*p);
        return invalid();
    case ActionId::setScale:
        if (auto p = std::get_if<double>(&arg))
            return setScale(*p);
        return invalid();
    case ActionId::setRotation:
    case ActionId::setTilt: {
        auto p = std::get_if<double>(&arg);
        if (!p || !std::isfinite(*p))
            return invalid();
        if (id == ActionId::setTilt)
            setTilt(*p);
        else
            setRotation(*p);
        break;
    }
    case ActionId::panByPixels: {
        auto p = std::get_if<Point>(&arg);
        if (!p || !valid(*p))
            return invalid();
        panByPixels(*p);
        break;
    }
    case ActionId::zoomAt: {
        auto p = std::get_if<ZoomAnchor>(&arg);
        if (!p || !valid(p->pixel) || !std::isfinite(p->factor) || p->factor <= 0)
            return invalid();
        zoomAt(p->pixel, p->factor);
        break;
    }
    case ActionId::fitBounds:
        if (auto p = std::get_if<GeoBounds>(&arg))
            return fitBounds(*p);
        return invalid();
    case ActionId::count:
        return invalid();
    case ActionId::fitWeather:
        return fitWeather();
    case ActionId::fitChart:
        if (auto p = std::get_if<std::string>(&arg))
            return fitChart(*p);
        return invalid();
    case ActionId::openCell:
        if (auto p = std::get_if<std::string>(&arg))
            return openCell(*p);
        return invalid();
    case ActionId::openChart:
        if (auto p = std::get_if<std::filesystem::path>(&arg))
            return openChart(*p);
        return invalid();
    case ActionId::snapshot:
        if (auto p = std::get_if<std::filesystem::path>(&arg))
            return scene.rendering.snapshot(*p);
        return invalid();
    case ActionId::zoomIn:
        zoomIn();
        break;
    case ActionId::zoomOut:
        zoomOut();
        break;
    case ActionId::previousView:
        previousView();
        break;
    case ActionId::nextView:
        nextView();
        break;
    case ActionId::goHome:
        goHome();
        break;
    case ActionId::northUp:
        setRotation(0);
        break;
    case ActionId::toggleRelief:
        return scene.layers.toggle(Layer::terrain);
    case ActionId::refresh:
        return reloadVisibleCharts();
    case ActionId::cancelTransition:
        cancelTransition();
        break;
    }
    return {};
}
} // namespace chart_api::chart
