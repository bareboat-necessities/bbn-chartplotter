#include "ui/navigation_layout.hpp"
#include "ui/language.hpp"
#include "ui/viewer_ui.hpp"
#include "core/coordinates.hpp"
#include <format>
#include <numbers>

namespace chart::app {
using namespace navigation;

void ViewerUi::suspendFollow() {
    if (!layers_.follow) return;
    layers_.follow = false;
    layerMenu_.setEntries(layers_.entries(options_));
}

bool ViewerUi::vesselInput(const SDL_Event& e, Point size) {
    if (crosshair_.detailsOpen() || statusBar_.expanded()) return false;
    if (e.type == SDL_KEYDOWN) {
        const auto k = e.key.keysym;
        if (k.mod & (KMOD_ALT | KMOD_GUI | KMOD_SHIFT)) return false;
        const bool ctrl = k.mod & KMOD_CTRL;
        if (!ctrl && k.sym == SDLK_n) { if (!e.key.repeat) orientation.cycle(); }
        else {
            bool* value = ctrl && k.sym == SDLK_i ? &layers_.gps :
                ctrl && k.sym == SDLK_n ? &layers_.compass :
                !ctrl && k.sym == SDLK_SPACE ? &layers_.follow : nullptr;
            if (!value) return false;
            if (!e.key.repeat) *value = !*value;
            layerMenu_.setEntries(layers_.entries(options_));
        }
        return true;
    }
    if ((e.type == SDL_FINGERUP || e.type == SDL_MOUSEBUTTONUP) && consumedTap_)
        return std::exchange(consumedTap_, false);
    Point p;
    if (e.type == SDL_FINGERDOWN) p = {e.tfinger.x * size.x, e.tfinger.y * size.y};
    else if (e.type == SDL_MOUSEBUTTONDOWN && e.button.which != SDL_TOUCH_MOUSEID &&
             e.button.button == SDL_BUTTON_LEFT) p = {double(e.button.x), double(e.button.y)};
    else return false;
    if (size.x < 240 || size.y < 160 || (layers_.geoPanel && size.x < 510)) return false;
    const NavigationLayout layout(size.x, layers_.gps, layers_.compass);
    switch (layout.hit(p.x, p.y)) {
    case NavigationLayout::Target::compass: orientation.cycle(); break;
    case NavigationLayout::Target::gps: inspectFix_ = !inspectFix_; break;
    default: return false;
    }
    consumedTap_ = true;
    return true;
}

bool ViewerUi::tick(Interaction& input, const NavigationState* feed, bool& moved) {
    const auto now = Clock::now();
    const auto generation = vessel.generation;
    bool controlsChanged{};
    DisplayRequests pending;
    if (feed && feed->tryRead(vessel,&pending) && !menuOpen()) {
        constexpr bool ViewerLayers::* flags[]{
            &ViewerLayers::showUnits, &ViewerLayers::showZoom, &ViewerLayers::compass,
            &ViewerLayers::gps, &ViewerLayers::ownship, &ViewerLayers::predictor,
            &ViewerLayers::headingLine, &ViewerLayers::accuracy, &ViewerLayers::outline,
            &ViewerLayers::tides, &ViewerLayers::currents, &ViewerLayers::geoPanel,
            &ViewerLayers::landLine, &ViewerLayers::depths
        };
        static_assert(std::size(flags)==static_cast<unsigned>(navigation::Overlay::count));
        for (std::size_t i=0;i<std::size(flags);++i)
            controlsChanged |= applied_.visible[i].consume(pending.visible[i],layers_.*flags[i]);
        controlsChanged |= applied_.follow.consume(pending.follow,layers_.follow);
        controlsChanged |= applied_.orientation.consume(pending.orientation,orientation.mode);
        controlsChanged |= applied_.smoothingSeconds.consume(pending.smoothingSeconds,orientation.smoothingSeconds);
        if (applied_.lookAheadSeconds.consume(pending.lookAheadSeconds,lookAheadSeconds_)) {
            layers_.lookAhead = lookAheadSeconds_>0;
            if (!layers_.lookAhead) lookAheadSeconds_=30;
            controlsChanged = true;
        }
        if (controlsChanged) layerMenu_.setEntries(layers_.entries(options_));
    }
    const auto previous = std::exchange(fix, vessel.fix(now));
    bool changed = controlsChanged || previous != fix || generation != vessel.generation;
    if (inspectFix_ && now - lastInfo_ >= Seconds{1}) {
        lastInfo_ = now;
        vesselLayout_.reset();
        changed = true;
    }
    const double dt = Seconds(now - lastTick_).count();
    lastTick_ = now;
    if (input.navigating()) return changed;
    auto view = input.view();
    view.rotation = orientation.step(view.rotation, vessel, fix, dt);
    const auto& s = vessel.state;
    if (following() && s.position && fix != Fix::lost && fix != Fix::stale) {
        GeoPoint point{s.position->longitude, s.position->latitude};
        if (layers_.lookAhead && s.courseTrue && s.speedMetresPerSecond)
            point = geodesicDirect(point, *s.courseTrue, *s.speedMetresPerSecond * lookAheadSeconds_);
        view.center = nearestWorldCopy(toProjected(point), view.center.x);
    }
    if (view != input.view()) {
        input.track(view);
        moved = changed = true;
    }
    return changed;
}

namespace {
Point offset(Point p, double angle, double r) {
    const double a = angle * std::numbers::pi / 180.;
    return {p.x + std::sin(a) * r, p.y - std::cos(a) * r};
}
std::vector<Point> disc(Point p, double r) {
    std::vector<Point> points;
    for (int i = 0; i < 40; ++i) points.push_back(offset(p, 9 * i, r));
    return points;
}
}

void ViewerUi::drawVessel(const UiFrame& f) {
    const auto size = f.logical;
    const bool visible = !f.batchMode && size.x >= 240 && size.y >= 160 &&
        !menuOpen() && !crosshair_.detailsOpen() && !statusBar_.expanded();
    const auto& l = layers_;
    const unsigned flags = unsigned(fix) | unsigned(orientation.mode) << 3 | orientation.unavailable << 5 |
        visible << 6 | l.gps << 7 | l.compass << 8 | l.ownship << 9 | inspectFix_ << 10 |
        l.accuracy << 11 | l.headingLine << 12 | l.predictor << 13 | l.outline << 14 | l.follow << 15 | l.geoPanel << 16;
    const auto ruler = measure_.button();
    const auto bottom = size.y - statusHeight() - piano_.height() - measure_.height() - 16;
    auto layout = std::tuple{size, f.view, f.palette, vessel.generation, flags, ruler, bottom};
    if (vesselLayout_ == layout) return;
    constexpr auto first = std::numeric_limits<OverlayId>::max() - 6000;
    OverlayBatch batch;
    const auto ink = f.palette == ChartPalette::night ? color(255, 158, 130) : color(249, 250, 251);
    const auto dark = color(13, 30, 48, 235);
    auto path = [&](std::vector<Point> points, unsigned stroke, unsigned fill = 0) {
        batch.upsert.push_back({first + batch.upsert.size(), OverlayScreenPath{std::move(points), fill != 0},
            {stroke, fill, 2}, {.pickable = false, .zOrder = 91}});
    };
    auto text = [&](Point p, std::string label, double width) {
        const auto left = p.x-3, right = std::min(size.x-2,p.x+width);
        const auto top = p.y-9, bottom = p.y+9;
        path({{left,top},{right,top},{right,bottom},{left,bottom}},dark,dark);
        batch.upsert.push_back({first + batch.upsert.size(), OverlayAnnotation{p, std::move(label), true, width},
            {ink, dark, 1, 13}, {.pickable = false, .zOrder = 92}});
    };
    const auto& s = vessel.state;
    if (visible && l.gps && inspectFix_ && !(l.geoPanel && size.x < 540)) {
        std::vector<std::string> lines;
        auto line = [&](std::string value) { lines.push_back(std::move(value)); };
        if (auto p = s.position) {
            line(std::format("{:.5f}, {:.5f}", p->latitude, p->longitude));
            line(std::format("{} {:.1f} s", ui::tr("Age"), vessel.age(Clock::now())->count()));
            if (p->utc) line(std::format("{:%F %R} UTC", *p->utc));
        }
        if (s.accuracyMetres) line(std::format("{} {:.1f} m", ui::tr("Accuracy"), *s.accuracyMetres));
        if (s.speedMetresPerSecond) line(std::format("SOG {:.2f} m/s", *s.speedMetresPerSecond));
        if (s.courseTrue) line(std::format("COG {:.1f} T", *s.courseTrue));
        if (s.heading()) line(std::format("HDG {:.1f} T", *s.heading()));
        constexpr double spacing = 19;
        Point at{size.x - 228, NavigationLayout(size.x, l.gps, l.compass).unitsTop() + 50};
        double width = 220;
        if (ruler.valid() && ruler.east > at.x && ruler.north > at.y - 9) {
            // Below the ruler button, or beside it in a short window.
            const auto below = ruler.north + 16;
            if (below + spacing * (double(lines.size()) - 1) < bottom) at.y = below;
            else {
                at.x = std::max(8., ruler.west - 8 - width);
                width = ruler.west - 8 - at.x;
            }
        }
        for (auto& value : lines) {
            if (at.y < bottom) text(at, std::move(value), width);
            at.y += spacing;
        }
    }
    if (visible && l.ownship && s.position && std::abs(s.position->latitude) <= 85.05112878) {
        const ChartCoordinates camera(f.view, size, size);
        const GeoPoint geo{s.position->longitude, s.position->latitude};
        const Point p = camera.screenAtGeo(geo);
        const auto at = [&](double a, double metres) { return camera.screenAtGeo(geodesicDirect(geo, a, metres)); };
        const bool lost = fix == Fix::lost || fix == Fix::stale;
        const auto fill = lost ? color(135, 140, 147) : color(242, 79, 50);
        if (p.x >= 0 && p.y >= 0 && p.x <= size.x && p.y <= size.y) {
            if (!lost && l.accuracy && s.accuracyMetres && *s.accuracyMetres > 0) {
                std::vector<Point> circle;
                for (int i = 0; i <= 36; ++i) circle.push_back(at(i * 10, *s.accuracyMetres));
                path(std::move(circle), color(52, 134, 218));
            }
            if (!lost && l.predictor && s.courseTrue && s.speedMetresPerSecond && *s.speedMetresPerSecond > 0)
                path({p, at(*s.courseTrue, *s.speedMetresPerSecond * 360.)}, color(73, 168, 242));
            if (!lost && l.headingLine && s.heading()) path({p, at(*s.heading(), 100)}, fill);
            auto bearing = s.heading();
            if (!bearing) bearing = s.courseTrue;
            if (!bearing || lost) path(disc(p, 8), dark, fill);
            else {
                const auto tip = at(*bearing, 20);
                const double a = std::atan2(tip.x - p.x, p.y - tip.y) * 180 / std::numbers::pi;
                if (l.outline && s.heading() && s.lengthMetres && s.beamMetres && *s.beamMetres > 0 &&
                    *s.lengthMetres > 28 * groundMetresPerPixel(f.view)) {
                    auto hull = [&](double x, double y) {
                        x = x * *s.beamMetres - s.antennaStarboardMetres.value_or(0);
                        y = y * *s.lengthMetres - s.antennaForwardMetres.value_or(0);
                        return at(*bearing + std::atan2(x, y) * 180 / std::numbers::pi, std::hypot(x, y));
                    };
                    path({hull(0,.5), hull(.5,.2), hull(.5,-.5), hull(-.5,-.5), hull(-.5,.2)}, dark, fill);
                } else path({offset(p,a,16), offset(p,a+150,12), offset(p,a-150,12)}, dark, fill);
            }
        }
    }
    for (auto i = batch.upsert.size(); i < 40; ++i) batch.remove.push_back(first + i);
    if (renderer_.applyUiBatch(std::move(batch)).rejected.empty()) vesselLayout_ = layout;
}
}
