#include "pose.hpp"
#include "scene.hpp"
#include <climits>
#include <numbers>
namespace chart_api::chart {
namespace {
namespace nav = ::chart::navigation;
Error bad() {
    return {ErrorCode::invalidArgument, "Invalid navigation data"};
}
Error stopped() {
    return {ErrorCode::invalidState, "Engine stopped"};
}
bool valid(GeoPosition p) {
    return std::abs(p.latitude) <= 90 && std::abs(p.longitude) <= 180;
}
template <class Edit> Result<void> modify(detail::Scene& scene, Edit edit) {
    auto& data = scene.nav;
    {
        std::lock_guard lock(data.mutex);
        if (data.closed)
            return stopped();
        if (!edit(data))
            return bad();
        data.dirty = true;
    }
    scene.bus->publish(NavigationChanged{});
    scene.wake();
    return {};
}
} // namespace
Result<void> Navigation::update(NavigationState s) {
    if (!(s.sourceAge.count() >= 0 && std::isfinite(s.sourceAge.count())) ||
        unsigned(s.fix) > unsigned(FixQuality::enhanced) || (s.position && !valid(*s.position)) ||
        (!s.position && s.fix >= FixQuality::standard))
        return bad();
    auto result = modify(scene, [&](auto& data) {
        nav::State n;
        if (s.timestamp == UtcTime{})
            s.timestamp = std::chrono::system_clock::now();
        if (data.value.route && s.timestamp < data.value.state.timestamp) return false;
        if (s.position)
            n.position = nav::Position{
                s.position->latitude, s.position->longitude,
                std::chrono::time_point_cast<std::chrono::milliseconds>(s.timestamp),
                std::max(s.sourceAge, nav::Seconds(std::chrono::system_clock::now() - s.timestamp))};
        // The feed retains its steady-clock receipt time for the same UTC fix.
        // Preserve the original offset too, including for heading-only changes.
        if (n.position) {
            const auto previous = data.feed.get();
            if (auto &p = previous.state.position; p && p->utc == n.position->utc) {
                const auto elapsed = nav::Seconds(nav::Clock::now() - previous.received);
                n.position->ageAtReceipt = std::max(p->ageAtReceipt, s.sourceAge - elapsed);
            }
        }
        if (s.fix == FixQuality::absent)
            n.position.reset();
        if (s.fix == FixQuality::lost)
            n.valid = false;
        if (s.fix >= FixQuality::standard)
            n.quality = nav::Quality(int(s.fix) - int(FixQuality::standard));
        if (s.speedOverGroundKnots)
            n.speedMetresPerSecond = float(*s.speedOverGroundKnots * 1852 / 3600);
        n.courseTrue = s.courseOverGroundTrue;
        n.headingTrue = s.headingTrue;
        n.headingMagnetic = s.headingMagnetic;
        n.variationEast = s.magneticVariation;
        n.accuracyMetres = s.horizontalAccuracyMeters;
        if (!data.feed.set(n))
            return false;
        if (s.fix >= FixQuality::standard)
            data.value.lastKnown = s.position;
        data.value.state = s;
        return true;
    });
#ifdef CHART_API_CHART_QUERIES
    if (result && scene.engine) scene.engine->routing().refreshTrack();
#endif
    return result;
}
NavigationSnapshot Navigation::snapshot() const {
    auto& data = scene.nav;
    std::lock_guard lock(data.mutex);
    auto result = data.value;
    auto fix = data.feed.get();
    auto now = nav::Clock::now();
    result.stale = fix.fix(now) == nav::Fix::stale;
    result.age = fix.age(now).value_or(nav::Seconds{});
    return result;
}
Result<void> Navigation::clearFix() {
    auto result = modify(scene, [](auto& data) {
        data.feed.clear();
        data.value.state = {};
        return true;
    });
#ifdef CHART_API_CHART_QUERIES
    if (result && scene.engine) scene.engine->routing().refreshTrack();
#endif
    return result;
}
Result<void> Navigation::setVessel(Vessel v) {
    for (auto x : {v.lengthMeters, v.beamMeters, v.draftMeters, v.airDraftMeters})
        if (x && (!std::isfinite(*x) || *x < 0))
            return bad();
    for (auto x : {v.antennaForwardMeters, v.antennaStarboardMeters, v.antennaElevationMeters})
        if (x && !std::isfinite(*x))
            return bad();
    return modify(scene, [&](auto& data) {
        data.value.vessel = v;
        return true;
    });
}
Result<void> Navigation::setOrientation(Orientation o) {
    if (unsigned(o) > unsigned(Orientation::manual))
        return bad();
    auto r = modify(scene, [&](auto& data) {
        data.value.orientation = o;
        data.active = true;
        return true;
    });
    if (r)
        scene.bus->publish(OrientationChanged{o});
    return r;
}
Result<void> Navigation::setFollowMode(FollowMode mode) {
    if (unsigned(mode) > 1)
        return bad();
    auto r = modify(scene, [&](auto& data) {
        data.value.follow = mode;
        return true;
    });
    if (r)
        scene.bus->publish(FollowModeChanged{mode});
    return r;
}
Result<void> Navigation::setSmoothing(nav::Seconds v) {
    if (!(v.count() >= 0 && v.count() <= 60))
        return bad();
    return modify(scene, [&](auto& data) {
        data.smoothing = v;
        return true;
    });
}
Result<void> Navigation::setLookAhead(nav::Seconds v) {
#ifdef CHART_API_CHART_CAMERA_ONLY
    if (v.count() != 0)
        return Error{ErrorCode::unsupported, "Look ahead requires PROJ"};
#endif
    if (!(v.count() >= 0 && v.count() <= 3600))
        return bad();
    return modify(scene, [&](auto& data) {
        data.look = v;
        return true;
    });
}
Result<void> Navigation::setFreshness(nav::Seconds v) {
    if (!(v.count() > 0 && v.count() <= 86400))
        return bad();
    auto result = modify(scene, [&](auto& data) { return data.feed.setFreshness(v); });
#ifdef CHART_API_CHART_QUERIES
    if (result && scene.engine) scene.engine->routing().refreshTrack();
#endif
    return result;
}
Result<void> Navigation::setPredictor(nav::Seconds v) {
#ifdef CHART_API_CHART_CAMERA_ONLY
    if (v.count() != 0)
        return Error{ErrorCode::unsupported, "Predictor requires PROJ"};
#endif
    if (!(v.count() >= 0 && v.count() <= 86400))
        return bad();
    return modify(scene, [&](auto& data) {
        data.predictor = v;
        return true;
    });
}
Result<void> Navigation::setRangeRings(std::vector<double> radii) {
    if (radii.size() > 64 || std::ranges::any_of(radii, [](double r) { return !(r > 0 && r <= 20000000); }))
        return bad();
    return modify(scene, [&](auto& data) {
        data.rings = std::move(radii);
        return true;
    });
}
Result<void> Navigation::setOwnshipStyle(OwnshipStyle style) {
    if (!(style.sizePixels > 0 && style.sizePixels <= 4096))
        return bad();
    return modify(scene, [&](auto& data) {
        data.style = style;
        return true;
    });
}
Result<void> Navigation::centerOnBoat() {
    auto snap = snapshot();
    if (!snap.state.position || snap.state.fix < FixQuality::standard || snap.stale)
        return Error{ErrorCode::unavailable, "No current fix"};
    return scene.actions.centerOn(*snap.state.position);
}
Result<void> Navigation::setCursor(std::optional<GeoPosition> pos) {
    if (pos && !valid(*pos))
        return bad();
    auto r = modify(scene, [&](auto& data) {
        data.cursor = pos;
        return true;
    });
    if (r)
        scene.bus->publish(CursorChanged{pos});
    return r;
}
void detail::Scene::navigate(OverlayBatch& batch) {
    auto now = Clock::now();
    std::unique_lock lock(nav.mutex);
    auto fix = nav.feed.get();
    auto status = fix.fix(now);
    const bool live =
        fix.state.position && status != ::chart::navigation::Fix::lost && status != ::chart::navigation::Fix::stale;
    bool changed = std::exchange(nav.dirty, false);
    bool validity = std::exchange(nav.live, live) != live;
    bool stale = status == ::chart::navigation::Fix::stale;
    bool own = requested[unsigned(Layer::ownship)], rings = requested[unsigned(Layer::rangeRings)];
    if (!changed && !validity && !nav.turning && own == nav.drawn && rings == nav.ringVisible)
        return;
    nav.deadline.reset();
    if (live)
        nav.deadline = fix.received +
                       std::chrono::duration_cast<Clock::duration>(fix.staleAfter - fix.state.position->ageAtReceipt);
    auto info = nav.value;
    auto style = nav.style;
    auto before = camera.view(), v = before;
    auto elapsed = ::chart::navigation::Seconds(now - nav.last).count();
    nav.last = now;
    nav.bearing.mode = ::chart::navigation::Mode(info.orientation);
    nav.bearing.smoothingSeconds = nav.smoothing.count();
    v = ::chart::navigation::vesselView(v, nav.active ? &nav.bearing : nullptr, fix, status, elapsed,
                                        info.follow == FollowMode::boat, nav.look.count());
    nav.turning = nav.bearing.moving;
    auto& state = fix.state;
    GeoPoint position{};
    if (info.lastKnown)
        position = {info.lastKnown->longitude, info.lastKnown->latitude};
    if (v != before)
        camera.restore(v, camera.viewport());
    auto quality = info.state.fix;
    auto first = std::numeric_limits<OverlayId>::max() - 500;
    unsigned count{};
    bool redraw = changed || validity || own != nav.drawn || rings != nav.ringVisible;
    nav.drawn = own;
    nav.ringVisible = rings;
    if (redraw) {
        auto add = [&](OverlayGeometry geometry, bool filled = false) {
            auto color = live ? style.color : 0xff777777U;
            batch.upsert.push_back({first + count++,
                                    std::move(geometry),
                                    {color, filled ? color : 0, 2, style.sizePixels, 1},
                                    {.pickable = false, .zOrder = INT_MAX, .safetyCritical = true}});
        };
        if (own && info.lastKnown) {
            auto bearing = state.heading().value_or(state.courseTrue.value_or(0));
            add(OverlaySymbol{position, bearing}, true);
            if (style.accuracy && live && state.accuracyMetres && *state.accuracyMetres > 0)
                add(OverlayCircle{position, *state.accuracyMetres});
#ifndef CHART_API_CHART_CAMERA_ONLY
            if (live && nav.predictor.count() > 0 && state.speedMetresPerSecond && *state.speedMetresPerSecond > 0 &&
                state.courseTrue)
                add(OverlayPolyline{
                    {position, ::chart::geodesicDirect(position, *state.courseTrue,
                                                       nav.predictor.count() * *state.speedMetresPerSecond)}});
            auto& vessel = info.vessel;
            if (live && style.outline && state.heading() && vessel.lengthMeters.value_or(0) > 0 &&
                vessel.beamMeters.value_or(0) > 0) {
                OverlayPolyline hull;
                for (Point corner : std::array{Point{0, .5}, Point{.5, .25}, Point{.5, -.5}, Point{-.5, -.5},
                                               Point{-.5, .25}, Point{0, .5}}) {
                    double f = corner.y * *vessel.lengthMeters - vessel.antennaForwardMeters.value_or(0);
                    double r = corner.x * *vessel.beamMeters - vessel.antennaStarboardMeters.value_or(0);
                    hull.points.push_back(::chart::geodesicDirect(
                        position, bearing + std::atan2(r, f) * 180 / std::numbers::pi, std::hypot(r, f)));
                }
                add(std::move(hull));
            }
#endif
        }
        if (rings && live)
            for (auto radius : nav.rings)
                add(OverlayCircle{position, radius});
        for (auto i = count; i < nav.previousCount; i++)
            batch.remove.push_back(first + i);
        nav.previousCount = count;
        available[unsigned(Layer::ownship)] = own && info.lastKnown.has_value();
        available[unsigned(Layer::rangeRings)] = rings && live && !nav.rings.empty();
    }
    auto fixChanged = nav.lastFix != quality || nav.stale != stale;
    nav.lastFix = quality;
    nav.stale = stale;
    lock.unlock();
    if (fixChanged)
        bus->publish(FixChanged{quality, stale});
    if (validity) {
        if (live)
            bus->publish(FixRestored{});
        else
            bus->publish(FixLost{});
    }
    this->changed(before, false);
}
} // namespace chart_api::chart
