#include "navigation_layout.hpp"
#include <chart_api/chart/pose.hpp>
#include <chart_api/chart/language.hpp>
#include "viewer_ui.hpp"
#include <chart_api/chart/coordinates.hpp>
#include "../ui_widgets/shapes.hpp"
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
    const auto input = widgets::pointerEvent(e, size);
    if (!input || input->phase != widgets::PointerEvent::Phase::down || !input->primary()) return false;
    const auto p = input->position;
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
#ifdef CHART_API_CHART_QUERIES
    // Feed the same timestamped fix to the headless route tracker. Display
    // requests must not refresh a retained position.
    if (feed && generation != vessel.generation) {
        const auto& state = vessel.state;
        chart_api::chart::NavigationState update;
        using Quality = chart_api::chart::FixQuality;
        if (state.position) {
            auto& p = *state.position;
            update.position = {p.latitude,p.longitude};
            update.sourceAge = std::max(Seconds::zero(), vessel.age(now).value_or(Seconds{}));
            update.timestamp = p.utc ? chart_api::chart::UtcTime(*p.utc) :
                std::chrono::system_clock::now() - std::chrono::duration_cast<chart_api::chart::UtcTime::duration>(
                    update.sourceAge);
            update.fix = Quality(int(Quality::standard)+int(state.quality.value_or(navigation::Quality::standard)));
        }
        if (state.valid == false) update.fix=Quality::lost;
        if(state.speedMetresPerSecond) update.speedOverGroundKnots=*state.speedMetresPerSecond*3600./1852;
        update.courseOverGroundTrue=state.courseTrue;
        update.horizontalAccuracyMeters=state.accuracyMetres;
        update.magneticVariation=state.variationEast;
        auto& nav=input.engine().navigation();
        (void)nav.setFreshness(vessel.staleAfter);
        (void)nav.update(update);
    }
#endif
    bool changed = controlsChanged || previous != fix || generation != vessel.generation;
    // The shadow moves a quarter of a degree each minute. The clock can also be set.
    changed |= nightDrawn_ && std::chrono::abs(utcNow() - *nightDrawn_) >= std::chrono::minutes{1};
    if (inspectFix_ && now - lastInfo_ >= Seconds{1}) {
        lastInfo_ = now;
        vesselLayout_.reset();
        changed = true;
    }
    changed |= mob_.tick(vessel, now);
    if (mob_.takeShow()) {
        uncoverChart(input);
        mobFramed_ = mobShown_ = changed = true;
    }
    const double dt = Seconds(now - lastTick_).count();
    lastTick_ = now;
    if (input.navigating()) return changed;
    auto view = vesselView(input.view(), &orientation, vessel, fix, dt, following(),
                           layers_.lookAhead ? lookAheadSeconds_ : 0);
    if (following()) mobFramed_ = false;
    // While somebody aims at the chart it must not slip away under the finger.
    if (mob_.placing()) mobShown_ = false;
    else if (mobFramed_ && mob_.panel().valid())
        view = mob_.framed(view, input.viewport(), freeChart(input.viewport()), std::exchange(mobShown_, false));
    if (view != input.view()) {
        input.track(view);
        moved = changed = true;
    }
    return changed;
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
    const auto bottom = size.y - statusHeight() - piano_.height() - mob_.height() - measure_.height() - 16;
    auto layout = std::tuple{size, f.view, f.palette, vessel.generation, flags, ruler, bottom};
    if (vesselLayout_ == layout) return;
    auto paint = vesselOverlays_.painter();
    const auto ink = f.palette == ChartPalette::night ? color(255, 158, 130) : color(249, 250, 251);
    const auto dark = color(13, 30, 48, 235);
    auto path = [&](std::vector<Point> points, unsigned stroke, unsigned fill = 0) {
        paint.add(OverlayScreenPath{std::move(points), fill != 0}, {stroke, fill, 2}, 91);
    };
    auto text = [&](Point p, std::string label, double width) {
        const auto left = p.x-3, right = std::min(size.x-2,p.x+width);
        const auto top = p.y-9, bottom = p.y+9;
        path({{left,top},{right,top},{right,bottom},{left,bottom}},dark,dark);
        paint.add(OverlayAnnotation{p, std::move(label), true, width}, {ink, dark, 1, 13}, 92);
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
        auto place = NavigationLayout(size.x, l.gps, l.compass).details(ruler, bottom, lines.size());
        for (auto& value : lines) {
            if (place.y < bottom) text({place.x, place.y}, std::move(value), place.width);
            place.y += NavigationLayout::Details::spacing;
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
            if (!bearing || lost) path(widgets::circle(p, 8, 40), dark, fill);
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
                } else path({widgets::polar(p,a,16), widgets::polar(p,a+150,12), widgets::polar(p,a-150,12)}, dark, fill);
            }
        }
    }
    if (renderer_.applyUiBatch(vesselOverlays_.replace(std::move(paint))).rejected.empty()) vesselLayout_ = layout;
}
}
