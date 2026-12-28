#include "facade/scene.hpp"
#include <chart_api/chart/coordinates.hpp>
#include <cmath>
#include <numbers>
#include <thread>

namespace chart_api::chart {
namespace {
using namespace std::chrono;
constexpr double rad = std::numbers::pi / 180;
GeoPoint geo(GeoPosition p) {
    return {p.longitude, p.latitude};
}
bool fillet(const RouteCandidate &r) {
    return r.legs.size() > 1 && r.vessel.minimumTurningRadiusMeters > 0;
}
std::optional<seconds> travel(double distance, double knots) {
    if (!(knots > 1e-6))
        return {};
    auto time = distance * 3600 / (1852 * knots);
    if (!(time >= 0 && time < 732 * 86400.))
        return {};
    return seconds(std::llround(time));
}
void limit(std::optional<double> &lowest, std::optional<double> value) {
    if (value && (!lowest || *value < *lowest))
        lowest = value;
}
std::string label(const RoutePoint &p, std::size_t index) {
    return p.name.empty() ? (p.generated ? "T" : "WP") + std::to_string(index) : p.name;
}
void project(const RouteLeg &leg, GeoPosition fix, RouteNavigationState &out) {
    using ::chart::geodesicDirect;
    using ::chart::geodesicInverse;
    auto a = geo(leg.start), b = geo(leg.end), p = geo(fix);
    auto axis = geodesicInverse(a, b);
    if (axis.distanceMetres < .01)
        return;
    auto to = geodesicInverse(p, b);
    auto from = geodesicInverse(a, p);
    // Iterate on the ellipsoid. Keep the unclipped station, including
    // before the start and after the perpendicular arrival line.
    double station = from.distanceMetres * std::cos((from.initialBearingDegrees - axis.initialBearingDegrees) * rad);
    double tangent = axis.initialBearingDegrees, xte = 0;
    for (int i = 0; i < 6; ++i) {
        auto at = geodesicDirect(a, axis.initialBearingDegrees, station);
        tangent =
            geodesicInverse(at, geodesicDirect(a, axis.initialBearingDegrees, station + 5)).initialBearingDegrees;
        auto offset = geodesicInverse(at, p);
        auto angle = (offset.initialBearingDegrees - tangent) * rad;
        xte = offset.distanceMetres * std::sin(angle);
        double correction = offset.distanceMetres * std::cos(angle);
        if (std::abs(correction) < 1e-5)
            break;
        station += correction;
    }
    out.distanceMeters = to.distanceMetres;
    if (to.distanceMetres > .01)
        out.bearingTrue = to.initialBearingDegrees;
    out.desiredTrackTrue = tangent;
    out.crossTrackMeters = xte;
    out.side = std::abs(xte) < .01 ? TrackSide::center : xte > 0 ? TrackSide::starboard : TrackSide::port;
    out.alongTrackMeters = station;
    out.beforeStart = station < -.01;
    out.toArrivalLineMeters = axis.distanceMetres - station;
    out.pastEnd = *out.toArrivalLineMeters < -.01;
    out.remainingMeters = std::clamp(*out.toArrivalLineMeters, 0., axis.distanceMetres);
}
RouteNavigationState evaluate(const RouteCandidate &route, std::size_t index, const NavigationSnapshot &nav,
                              UtcTime now, std::optional<seconds> remainingHold = {}) {
    RouteNavigationState out;
    out.route = route.id;
    out.leg = index;
    out.legCount = route.legs.size();
    out.calculated = now;
    out.plannedArrival = route.estimatedArrival;
    auto &fix = nav.state;
    out.fixTime = fix.timestamp;
    out.quality = fix.fix;
    out.age = nav.age;
    out.accuracyMeters = fix.horizontalAccuracyMeters;
    if (index >= route.legs.size() || fillet(route) ||
        (!route.legConditions.empty() && route.legConditions.size() != route.legs.size())) {
        out.validity = RouteValidity::revalidationRequired;
        out.reason = "Turn tracking unavailable or invalid leg";
        return out;
    }
    const auto &leg = route.legs[index];
    out.waypoint = leg.end;
    if (nav.stale || !fix.position || fix.fix < FixQuality::standard) {
        out.reason = "Fix lost";
        return out;
    }
    project(leg, *fix.position, out);
    if (!out.distanceMeters) {
        out.reason = "Duplicate waypoint";
        out.validity = RouteValidity::revalidationRequired;
        return out;
    }
    out.validity = RouteValidity::current;
    if (fix.fix == FixQuality::degraded ||
        fix.horizontalAccuracyMeters.value_or(0) > route.vessel.horizontalPositionUncertaintyMeters) {
        out.validity = RouteValidity::revalidationRequired;
        out.reason = "Check accuracy";
    }
    if (index + 1 < route.legs.size()) {
        out.nextCourseTrue = route.legs[index + 1].bearingTrue;
        out.courseChange = std::remainder(
            *out.nextCourseTrue - ::chart::geodesicInverse(geo(leg.start), geo(leg.end)).finalBearingDegrees, 360.);
    }
    if (fix.magneticVariation && out.bearingTrue)
        out.bearingMagnetic = std::fmod(*out.bearingTrue - *fix.magneticVariation + 360, 360.);
    if (fix.courseOverGroundTrue) {
        out.courseError = std::remainder(*out.desiredTrackTrue - *fix.courseOverGroundTrue, 360.);
        if (fix.speedOverGroundKnots) {
            out.alongTrackKnots = *fix.speedOverGroundKnots * std::cos(*out.courseError * rad);
            if (out.bearingTrue)
                out.velocityMadeGoodKnots =
                    *fix.speedOverGroundKnots * std::cos((*fix.courseOverGroundTrue - *out.bearingTrue) * rad);
        }
    }
    out.waypointTtg = travel(*out.distanceMeters, out.velocityMadeGoodKnots.value_or(0));
    if (*out.distanceMeters <= .01)
        out.waypointTtg = seconds::zero();
    if (out.waypointTtg && fix.timestamp <= UtcTime::max() - *out.waypointTtg)
        out.waypointEta = fix.timestamp + *out.waypointTtg;
    else if (out.reason.empty())
        out.reason = out.velocityMadeGoodKnots ? "No closing speed" : "Velocity unavailable";
    auto total = out.waypointTtg;
    // Keep conservative bounds separate from the live ETA. A single fast fix
    // cannot shorten a certified transit, nor may waits disappear on later legs.
    double bound = 0;
    bool timed = true;
    for (auto i = index; i < route.legs.size(); ++i) {
        auto &part = route.legs[i];
        limit(out.minimumUnderKeelClearanceMeters, part.minimumUnderKeelClearanceMeters);
        limit(out.minimumOverheadClearanceMeters, part.minimumOverheadClearanceMeters);
        for (auto &op : part.operatingPassages)
            out.operations.push_back(op.sourceId);
        double speed = part.speedOverGroundKnots.value_or(0);
        double distance = part.distanceNauticalMiles * 1852;
        if (i > index) {
            *out.remainingMeters += distance;
            auto duration = travel(distance, speed);
            if (total && duration)
                *total += *duration;
            else
                total.reset();
        } else {
            distance = *out.distanceMeters;
            if (out.velocityMadeGoodKnots)
                speed = speed > 0 ? std::min(speed, *out.velocityMadeGoodKnots) : *out.velocityMadeGoodKnots;
        }
        auto delay = part.transitAllowance;
        seconds hold{};
        if (part.waitAfterArrival) {
            hold = part.waitAfterArrival->delay;
            if (i == index && remainingHold)
                hold = *remainingHold;
            delay += hold;
        }
        if (total)
            *total += delay;
        const auto *window = route.legConditions.empty() ? (route.assumptions ? &*route.assumptions : nullptr)
                                                         : &route.legConditions[i];
        const auto elapsed = seconds(static_cast<long long>(std::ceil(bound)));
        if (now > UtcTime::max() - elapsed)
            timed = false;
        if (window && timed) {
            if (now + elapsed < window->from)
                out.validity = RouteValidity::beforeDepartureWindow;
            if (now + elapsed >= window->until)
                out.validity = RouteValidity::environmentalDataExpired;
        }
        if (distance > .01 && !(speed > 1e-6))
            timed = false;
        if (timed) {
            if (distance > .01)
                bound += distance * 3600 / (1852 * speed);
            bound += delay.count();
            if (!(bound >= 0 && bound < 732 * 86400.)) {
                timed = false;
                bound = 0;
            }
            if (!route.legConditions.empty())
                bound = std::ceil(bound);
        }
        auto latest = seconds(static_cast<long long>(std::ceil(bound))) + route.intent.arrivalUncertainty;
        if (now > UtcTime::max() - latest)
            timed = false;
        if (window && now >= window->until)
            out.validity = RouteValidity::environmentalDataExpired;
        else if ((window || part.waitAfterArrival) && !timed)
            out.validity = RouteValidity::revalidationRequired;
        else if ((window && now + latest > window->until) ||
                 (part.waitAfterArrival &&
                  (now + latest > part.waitAfterArrival->until ||
                   now + latest - route.intent.arrivalUncertainty - hold < part.waitAfterArrival->from)))
            out.validity = RouteValidity::insufficientRemainingTime;
    }
    if (timed)
        out.conservativeArrival = now + seconds(static_cast<long long>(std::ceil(bound)));
    if (route.distanceNauticalMiles > 0)
        out.progress = std::clamp(1 - *out.remainingMeters / (route.distanceNauticalMiles * 1852), 0., 1.);
    if (total && *total < hours(732 * 24) && fix.timestamp <= UtcTime::max() - *total) {
        out.destinationTtg = total;
        out.destinationEta = fix.timestamp + *total;
        if (out.plannedArrival)
            out.scheduleDifference = duration_cast<seconds>(*out.destinationEta - *out.plannedArrival);
    } else if (out.reason.empty())
        out.reason = "Missing planned speed";
    return out;
}

// Numerical tolerance only, for a vessel without a cross-track limit.
constexpr double positionTolerance = .25;
bool outside(const RouteNavigationState &s, const RoutingProfile &vessel) {
    // Validation widens every corridor by the cross-track limit, with round
    // ends. Hull, clearance and uncertainty reserves are not a permissible
    // steering offset. XTE warnings have an independent threshold.
    if (!s.crossTrackMeters)
        return true;
    const double overshoot = std::max({0., -*s.alongTrackMeters, -*s.toArrivalLineMeters});
    return std::hypot(*s.crossTrackMeters, overshoot) > vessel.crossTrackLimitMeters + positionTolerance;
}
Error rejected(std::string reason) {
    return {ErrorCode::invalidState, std::move(reason)};
}
} // namespace

RouteNavigationState projectRoute(const RouteCandidate &route, std::size_t index, const NavigationSnapshot &nav,
                                  UtcTime now) {
    return evaluate(route, index, nav, now);
}

RouteValidity Routing::remainingValidityAt(const RouteCandidate &route, size_t active, GeoPosition pos,
                                           UtcTime utc) const {
    using enum RouteValidity;
    if (auto status = evidenceValidity(route); status != current)
        return status;
    if (!(std::abs(pos.latitude) <= 90 && std::abs(pos.longitude) <= 180))
        return positionUnavailable;
    if (active >= route.legs.size())
        return revalidationRequired;
    if (route.legConditions.empty() && !route.assumptions)
        return current;
    // A saved checkpoint at departure is still allowed on a filleted
    // passage. Only the full, certified schedule applies there.
    if (active == 0 && fillet(route) && pos == route.legs.front().start)
        return validityAt(route, utc);
    NavigationSnapshot nav;
    nav.state.position = pos;
    nav.state.fix = FixQuality::standard;
    nav.state.timestamp = utc;
    auto progress = projectRoute(route, active, nav, utc);
    return outside(progress, route.vessel) ? revalidationRequired : progress.validity;
}

Result<RouteProgress> Routing::monitor(const RouteCandidate &r, size_t leg, UtcTime utc,
                                       std::optional<RouteValidity> previous) const {
    if (leg >= r.legs.size())
        return Error{ErrorCode::invalidArgument, "Invalid monitored leg"};
    auto s = projectRoute(r, leg, engine.navigation().snapshot(), utc);
    RouteProgress report;
    report.validity = s.validity;
    report.offRoute = s.crossTrackMeters && outside(s, r.vessel);
    if (report.validity == RouteValidity::current)
        report.validity = report.offRoute ? RouteValidity::revalidationRequired : evidenceValidity(r);
    report.recalculateSuggested = report.validity != RouteValidity::current;
    if (!report.recalculateSuggested) {
        if (!r.legs[leg].waitAfterArrival && leg + 1 < r.legs.size() &&
            *s.distanceMeters <= r.vessel.crossTrackLimitMeters + positionTolerance)
            report.nextLeg = leg + 1;
        report.estimatedArrival = s.destinationEta;
        report.minimumUnderKeelClearanceMeters = s.minimumUnderKeelClearanceMeters;
        report.minimumOverheadClearanceMeters = s.minimumOverheadClearanceMeters;
        for (size_t i = leg; i < r.legs.size(); ++i) {
            auto &ops = r.legs[i].operatingPassages;
            report.upcomingPassages.insert(report.upcomingPassages.end(), ops.begin(), ops.end());
        }
    }
    if (previous && *previous != report.validity)
        engine.queries().scene.bus->publish(RouteValidityChanged{r.id, *previous, report.validity});
    return report;
}
Result<RouteGuidance> Routing::guidance(const RouteCandidate &r, size_t leg) const {
    if (fillet(r))
        return Error{ErrorCode::unavailable, "Turn tracking unavailable for a filleted route"};
    if (leg >= r.legs.size() || !(r.distanceNauticalMiles > 0))
        return Error{ErrorCode::invalidArgument, "Invalid route leg"};
    auto s = projectRoute(r, leg, engine.navigation().snapshot(), system_clock::now());
    if (s.validity != RouteValidity::current || outside(s, r.vessel) || evidenceValidity(r) != RouteValidity::current)
        return rejected("Revalidate remaining passage");
    if (!s.bearingTrue)
        return Error{ErrorCode::unavailable, "At waypoint"};
    return RouteGuidance{s.waypoint,         *s.bearingTrue,      *s.desiredTrackTrue,
                         *s.distanceMeters,  *s.crossTrackMeters, *s.alongTrackMeters,
                         *s.remainingMeters, *s.progress,         s.velocityMadeGoodKnots,
                         s.waypointTtg,      s.waypointEta};
}

struct Routing::Tracker {
    std::mutex mutex;
    std::shared_ptr<const RouteCandidate> route;
    RouteDraft labels;
    size_t leg{};
    double warning{};
    bool suspended{}, completed{}, closed{}, acceptedArrival{};
    uint64_t revision{}, sequence{};
    std::optional<UtcTime> holdUntil;
    RouteValidity evidence{};
    std::jthread timer;
};

Routing::Routing(Engine &e) : tracker(std::make_shared<Tracker>()), history(makeHistory()), engine(e) {}
void Routing::shutdownTracker() {
    std::jthread worker;
    {
        std::lock_guard lock(tracker->mutex);
        tracker->closed = true;
        worker = std::move(tracker->timer);
    }
}

Result<void> Routing::startGuidance(RouteId id, size_t leg, RouteDraft labels, double warning) {
    auto found = candidate(id);
    if (!found)
        return found.error();
    auto &r = *found.value();
    auto now = system_clock::now();
    if (fillet(r))
        return rejected("Turn tracking unavailable for a filleted route");
    if (!(warning > 0 && std::isfinite(warning)) || leg >= r.legs.size() || r.waypoints.size() != r.legs.size() + 1)
        return rejected("Invalid leg or warning limit");
    RouteEditor editor;
    if (labels.points.empty())
        for (auto p : r.waypoints)
            labels.points.push_back({p});
    if (!editor.apply(std::move(labels)) || editor.points() != r.waypoints)
        return rejected("Draft changed");
    auto fix = engine.navigation().snapshot();
    auto s = projectRoute(r, leg, fix, now);
    if (s.validity != RouteValidity::current || outside(s, r.vessel) || (!leg && !canStart(r, now)) ||
        remainingValidityAt(r, leg, *fix.state.position, now) != RouteValidity::current)
        return rejected("Check position and passage validity");
    auto &t = *tracker;
    {
        std::lock_guard lock(t.mutex);
        if (t.closed || t.route)
            return rejected("Stop active guidance first");
        t.route = found.value();
        t.labels = editor.draft();
        t.leg = leg;
        t.warning = warning;
        t.suspended = t.completed = t.acceptedArrival = false;
        t.holdUntil.reset();
        t.evidence = RouteValidity::current;
        ++t.revision;
        if (!t.timer.joinable())
            t.timer = std::jthread([this](std::stop_token stop) {
                unsigned ticks = 0;
                while (!stop.stop_requested()) {
                    std::this_thread::sleep_for(milliseconds(100));
                    if (!stop.stop_requested())
                        refreshTrack(++ticks % 10 == 0);
                }
            });
    }
    refreshTrack();
    engine.queries().scene.bus->publish(RouteNavigationEvent{id, leg, RouteTransition::started});
    return {};
}

void Routing::refreshTrack(bool check) {
    auto &t = *tracker;
    auto &scene = engine.queries().scene;
    std::unique_lock lock(t.mutex);
    auto r = t.route;
    if (!r || t.closed || t.completed)
        return;
    if (check) {
        auto revision = t.revision;
        lock.unlock();
        auto status = evidenceValidity(*r);
        lock.lock();
        if (t.route != r || t.revision != revision || t.closed || t.completed)
            return;
        t.evidence = status;
    }
    auto nav = engine.navigation().snapshot();
    auto now = system_clock::now();
    auto &prev = nav.route;
    const bool same = prev && prev->revision == t.revision && prev->leg == t.leg;
    std::optional<seconds> remaining;
    if (t.holdUntil)
        remaining = std::max(seconds::zero(), ceil<seconds>(*t.holdUntil - now));
    auto s = evaluate(*r, t.leg, nav, now, remaining);
    s.revision = t.revision;
    auto &target = t.labels.points[t.leg + 1];
    s.waypointId = target.id;
    s.target = label(target, t.leg + 1);
    s.generated = target.generated;
    s.destination = label(t.labels.points.back(), r->legs.size());
    for (auto i = t.leg + 1; i < t.labels.points.size(); ++i)
        if (!t.labels.points[i].generated || i + 1 == t.labels.points.size()) {
            s.nextStop = label(t.labels.points[i], i);
            s.nextStopId = t.labels.points[i].id;
            break;
        }
    s.suspended = t.suspended;
    if (r->intent.forecastRevision && r->forecastGeneration != r->intent.forecastRevision->load())
        t.evidence = RouteValidity::revalidationRequired;
    if (s.validity == RouteValidity::current && t.evidence != RouteValidity::current)
        s.validity = t.evidence;
    s.missed = same && prev->missed;
    const bool fresh = s.crossTrackMeters.has_value();
    const double radius = target.arrivalRadiusMeters;
    const bool reliable = fresh && s.validity == RouteValidity::current && !t.suspended &&
                          s.accuracyMeters && *s.accuracyMeters <= radius;
    bool approach = same && prev->distanceMeters && s.fixTime > prev->fixTime && !prev->suspended &&
                    prev->validity == RouteValidity::current && s.fixTime - prev->fixTime < seconds(10);
    if (fresh) {
        double offset = std::abs(*s.crossTrackMeters);
        s.offTrack = offset > t.warning * (same && prev->offTrack ? .85 : 1.);
        const bool inside = *s.distanceMeters <= radius;
        const bool crossing = approach && *prev->toArrivalLineMeters > 0 && *s.toArrivalLineMeters <= 0;
        s.arrived =
            reliable &&
            ((inside && (t.acceptedArrival || (approach && *prev->distanceMeters > *s.distanceMeters))) ||
             (crossing && offset <= radius));
        s.missed = s.missed || (reliable && s.pastEnd && !s.arrived && (!inside || offset > radius));
        if (outside(s, r->vessel) && s.validity == RouteValidity::current)
            s.validity = RouteValidity::revalidationRequired;
        if (s.validity != RouteValidity::current && s.reason.empty())
            s.reason = "Recheck passage";
        if (s.velocityMadeGoodKnots) {
            s.smoothedVmgKnots = s.velocityMadeGoodKnots;
            if (same && prev->smoothedVmgKnots && s.fixTime >= prev->fixTime &&
                s.fixTime - prev->fixTime < seconds(10)) {
                double alpha = 1 - std::exp(-duration<double>(s.fixTime - prev->fixTime).count() / 5);
                s.smoothedVmgKnots = std::lerp(*prev->smoothedVmgKnots, *s.velocityMadeGoodKnots, alpha);
            }
            if (s.waypointEta)
                if (auto time = travel(*s.distanceMeters, *s.smoothedVmgKnots))
                    s.smoothedWaypointEta = s.fixTime + *time;
        }
    }
    if (auto &wait = r->legs[t.leg].waitAfterArrival; wait) {
        if (!s.arrived || s.validity != RouteValidity::current || *s.distanceMeters > wait->radiusMeters) {
            t.holdUntil.reset();
            s.holdRemaining = wait->delay;
            if (remaining) {
                s.destinationTtg.reset();
                s.destinationEta.reset();
                s.scheduleDifference.reset();
                s.conservativeArrival.reset();
            }
        } else {
            if (!t.holdUntil)
                t.holdUntil = now + wait->delay;
            s.holdRemaining = std::max(seconds::zero(), ceil<seconds>(*t.holdUntil - now));
            if (s.destinationTtg) {
                // The interval already includes only the unserved wait.
                s.destinationEta = now + *s.destinationTtg;
                if (s.plannedArrival)
                    s.scheduleDifference = duration_cast<seconds>(*s.destinationEta - *s.plannedArrival);
            }
        }
    }
    if (s.missed)
        s.arrived = false;
    auto id = r->id;
    auto leg = t.leg;
    std::vector<RouteTransition> events;
    using enum RouteTransition;
    if (same) {
        if (fresh != prev->crossTrackMeters.has_value())
            events.push_back(fresh ? fixRestored : fixLost);
        if (s.offTrack != prev->offTrack && fresh)
            events.push_back(s.offTrack ? offTrack : backOnTrack);
        if (s.arrived && !t.acceptedArrival)
            events.push_back(arrived);
        if (s.missed && !prev->missed)
            events.push_back(missed);
    }
    const bool validityChanged = same && s.validity != prev->validity;
    bool notify = !same || validityChanged || !events.empty() || s.fixTime != prev->fixTime ||
                  s.suspended != prev->suspended || s.holdRemaining != prev->holdRemaining ||
                  s.quality != prev->quality;
    if (!notify && s.velocityMadeGoodKnots == prev->velocityMadeGoodKnots &&
        s.crossTrackMeters == prev->crossTrackMeters && s.accuracyMeters == prev->accuracyMeters &&
        s.calculated - prev->calculated < seconds(1))
        return;
    s.sequence = ++t.sequence;
    {
        std::lock_guard guard(scene.nav.mutex);
        if (scene.nav.value.state.timestamp != nav.state.timestamp)
            return;
        // Loss of a fix blocks advancement but does not undo an observed
        // arrival. A returning fix must still qualify at this waypoint.
        if (reliable)
            t.acceptedArrival = s.arrived;
        scene.nav.value.route = s;
    }
    lock.unlock();
    if (validityChanged)
        scene.bus->publish(RouteValidityChanged{id, prev->validity, s.validity});
    for (auto event : events)
        scene.bus->publish(RouteNavigationEvent{id, leg, event});
    scene.bus->publish(NavigationChanged{});
}
Result<void> Routing::transition(RouteTransition action, uint64_t revision, size_t leg) {
    using enum RouteTransition;
    auto &scene = engine.queries().scene;
    auto &t = *tracker;
    if (action == advanced || action == resumed)
        refreshTrack(true);
    std::unique_lock lock(t.mutex);
    auto nav = engine.navigation().snapshot();
    if (!t.route || !nav.route || t.closed || (t.completed && action != stopped))
        return rejected("No active route");
    auto &s = *nav.route;
    if (action == stopped) {
        t.route.reset();
        std::lock_guard guard(scene.nav.mutex);
        scene.nav.value.route.reset();
    } else if (action == suspended) {
        if (t.suspended)
            return rejected("Already suspended");
        t.suspended = true;
    } else {
        // A boat turning inside the arrival radius can already have left the
        // finished leg. The check of the next leg below decides then.
        const bool turned = action == advanced && s.arrived && t.leg + 1 < t.route->legs.size() &&
                            t.evidence == RouteValidity::current &&
                            projectRoute(*t.route, t.leg, nav, system_clock::now()).validity == RouteValidity::current;
        if ((s.validity != RouteValidity::current && !turned) || nav.stale || nav.state.timestamp != s.fixTime ||
            s.revision != t.revision || s.leg != t.leg || s.missed || s.offTrack)
            return rejected("Recheck passage");
        if (action == resumed) {
            if (!t.suspended)
                return rejected("Already tracking");
            t.suspended = false;
        } else {
            if (revision != t.revision || leg != t.leg || t.suspended || !s.arrived || s.holdRemaining.value_or(seconds{}) > seconds{})
                return rejected("Arrival confirmation unavailable");
            if (t.leg + 1 < t.route->legs.size()) {
                auto next = projectRoute(*t.route, t.leg + 1, nav, system_clock::now());
                if (next.validity != RouteValidity::current || outside(next, t.route->vessel))
                    return rejected("Check next leg");
                ++t.leg;
                t.acceptedArrival = false;
                t.holdUntil.reset();
            } else {
                t.completed = true;
                action = completed;
                std::lock_guard guard(scene.nav.mutex);
                // Keep an arrival record without presenting the last fix's
                // derivatives and predictions as live after the voyage ends.
                RouteNavigationState done;
                done.route = s.route;
                done.revision = s.revision;
                done.sequence = ++t.sequence;
                done.leg = s.leg;
                done.legCount = s.legCount;
                done.waypointId = s.waypointId;
                done.waypoint = s.waypoint;
                done.target = done.destination = s.destination;
                done.fixTime = s.fixTime;
                done.calculated = system_clock::now();
                done.plannedArrival = s.plannedArrival;
                done.completed = done.arrived = true;
                done.remainingMeters = 0;
                done.progress = 1;
                done.validity = s.validity;
                scene.nav.value.route = std::move(done);
            }
        }
    }
    lock.unlock();
    refreshTrack();
    scene.bus->publish(RouteNavigationEvent{s.route, s.leg, action});
    scene.bus->publish(NavigationChanged{});
    return {};
}
Result<void> Routing::suspendGuidance() {
    return transition(RouteTransition::suspended);
}
Result<void> Routing::resumeGuidance() {
    return transition(RouteTransition::resumed);
}
Result<void> Routing::confirmNextLeg(uint64_t revision, size_t leg) {
    return transition(RouteTransition::advanced, revision, leg);
}
void Routing::stopGuidance() {
    (void)transition(RouteTransition::stopped);
}
} // namespace chart_api::chart
