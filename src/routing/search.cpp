#include "internal.hpp"
#include "planner.hpp"
#include <chart_api/chart/coordinates.hpp>
#include <chart_api/chart/radius.hpp>
#include <ogr_api.h>
#include <ogr_geometry.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <numbers>
#include <optional>

namespace chart_api::chart::routing {
namespace {
using Path = std::vector<GeoPosition>;

// Whether both tracks lead through the same water. Splitting a straight leg
// makes no difference. Use only for ranking, never for hazard tests.
bool equivalent(const Path &a, const Path &b, double metres) {
    const double north = 111'320, east = north * std::cos(a.front().latitude * std::numbers::pi / 180);
    const auto line = [&](const Path &path) {
        OGRLineString result;
        for (auto p : path)
            result.addPoint(std::remainder(p.longitude - a.front().longitude, 360) * east,
                            (p.latitude - a.front().latitude) * north);
        return result;
    };
    const auto first = line(a), second = line(b);
    const auto follows = [&](const OGRLineString &x, const OGRLineString &y) {
        const std::unique_ptr<OGRGeometry> band(y.Buffer(metres, 8));
        const std::unique_ptr<OGRGeometry> apart(band ? x.Difference(band.get()) : nullptr);
        return apart && (apart->IsEmpty() || OGR_G_Length(OGRGeometry::ToHandle(apart.get())) < .05 * x.get_Length());
    };
    return follows(first, second) && follows(second, first);
}

RoutingProfile fromNavigation(const NavigationSnapshot &nav) {
    RoutingProfile p;
    p.lengthMeters = nav.vessel.lengthMeters;
    p.beamMeters = nav.vessel.beamMeters;
    p.draftMeters = nav.vessel.draftMeters;
    p.airDraftMeters = nav.vessel.airDraftMeters;
    p.horizontalPositionUncertaintyMeters =
        nav.state.horizontalAccuracyMeters.value_or(0) +
        std::hypot(nav.vessel.antennaForwardMeters.value_or(0), nav.vessel.antennaStarboardMeters.value_or(0));
    return p;
}
// Compare only independently checked itineraries. Deeper water has
// diminishing benefit beyond half a draft of reserve. Express time and
// angular effort as equivalent metres, preserving a common cost scale.
double balancedCost(const RouteCandidate &c, const RoutingRequest &r) {
    auto metres = c.distanceNauticalMiles * 1852.;
    auto reserve = *c.minimumUnderKeelClearanceMeters - c.vessel.minimumUnderKeelClearanceMeters;
    auto shallow = std::clamp(1. - 2 * reserve / *c.vessel.draftMeters, 0., 1.);
    double cost = metres * (1. + r.clearanceWeight * shallow);
    if (c.duration && c.vessel.cruisingSpeedKnots)
        cost += r.durationWeight * c.duration->count() * *c.vessel.cruisingSpeedKnots * 1852. / 3600.;
    for (size_t i = 1; i < c.legs.size(); ++i) {
        auto turn = std::abs(std::remainder(c.legs[i].bearingTrue - c.legs[i-1].bearingTrue, 360.));
        cost += r.turnPenaltyMeters * (1. + turn / 90.);
    }
    return cost;
}

bool avoidsScheduled(RoutingMode mode) {
    return mode == RoutingMode::avoidLocks || mode == RoutingMode::avoidOpeningBridges ||
           mode == RoutingMode::minimumWaitingTime;
}
// Locks and bridges on a passage that the mode would rather avoid.
std::vector<FeatureId> scheduled(const RouteCandidate &route, RoutingMode mode) {
    std::vector<FeatureId> result;
    if (mode == RoutingMode::avoidLocks)
        for (const auto &lock : route.locks)
            result.push_back(lock.feature);
    else if (mode == RoutingMode::avoidOpeningBridges) {
        for (const auto &crossing : route.crossings)
            if (crossing.openingRequired)
                result.push_back(crossing.feature);
    } else
        for (const auto &leg : route.legs)
            result.insert(result.end(), leg.operatingPassages.begin(), leg.operatingPassages.end());
    return result;
}
double schedulingCost(const RouteCandidate &route, RoutingMode mode) {
    if (mode != RoutingMode::minimumWaitingTime)
        return double(scheduled(route, mode).size());
    std::chrono::seconds transit{};
    for (const auto &leg : route.legs)
        transit += leg.transitAllowance;
    return double(transit.count());
}

// Proposals for a request on maps of the charted water, each checked against the
// charts themselves.
class Search {
public:
    Search(Queries &q, const RoutingRequest &request, std::stop_token stop, const std::function<void(double)> &progress)
        : q(q), request(request), profile(request.vessel), stop(std::move(stop)), progress(progress), points(request.via) {
        points.insert(points.begin(), request.start);
        points.push_back(request.destination);
    }

    RoutingResult run() {
        auto report = passage();
        if (report.hasValidatedRoute() && planner) {
            // There are no maps near a pole.
            if (planner->usable() && avoidsScheduled(request.mode))
                bypass(report);
            if (planner->usable() && request.alternatives > 1)
                vary(report);
            rank(report);
        }
        if (planner) {
            stats.searchExpansions += planner->expansions();
            stats.visibilityTests += planner->legs();
        }
        report.statistics = stats;
        return report;
    }

private:
    RoutingResult check(const Path &path) {
        ++stats.validationPasses;
        conflicts.clear();
        return validate(q, path, profile, stop, &request, false, false, &conflicts);
    }
    static bool lacksInputs(const RoutingResult &result) {
        // A missing crossing observation blocks that feature, not every path.
        return result.status == RouteStatus::missingEnvironmentalData &&
               std::ranges::any_of(result.issues, [](const RouteIssue &i) { return !i.feature; });
    }

    // The passage that suits the request best.
    RoutingResult passage() {
        // The maps depend on the vessel and the water level.
        if (!valid(profile) || (request.accountForTides && !request.conditions))
            return check(points);
        planner.emplace(q, request, points, stop);
        RoutingResult straight;
        // Channels and wide berths can be worth a detour.
        const bool plain = request.mode != RoutingMode::preferredChannels && request.mode != RoutingMode::greatestClearance;
        const bool direct = !planner->usable() || (plain && planner->direct());
        if (direct) {
            straight = check(points);
            if (straight.hasValidatedRoute())
                return improved(std::move(straight));
            if (lacksInputs(straight) || straight.status == RouteStatus::failed || stop.stop_requested())
                return straight;
            planner->learn(conflicts);
        }
        if (points.size() == 2 && (request.mode == RoutingMode::balanced || request.mode == RoutingMode::preferredChannels))
            if (auto track = recommendedTrack(q, request, stop); track.points.size() > 2) {
                if (auto result = check(track.points); result.hasValidatedRoute())
                    return result;
            } else {
                disconnectedTracks = track.disconnected;
            }
        if (auto result = around())
            return std::move(*result);
        if (stop.stop_requested())
            return straight;
        if (auto blocked = requiredPositions())
            return std::move(*blocked);
        // Name what is in the way of the direct line.
        if (!direct)
            straight = check(points);
        if (!straight.hasValidatedRoute() && !lacksInputs(straight)) {
            RouteIssue summary{RouteStatus::searchLimitReached, "No way around found. Add a point where you would pass", {}};
            if (disconnectedTracks)
                summary.reason = "No connected charted track found. Check shorter legs and add via points";
            if (!straight.issues.empty())
                summary.position = straight.issues.front().position;
            straight.status = summary.status;
            straight.issues.insert(straight.issues.begin(), std::move(summary));
        }
        return straight;
    }

    // Propose a passage, check it, and avoid what the check finds.
    std::optional<RoutingResult> around(double longest = std::numeric_limits<double>::infinity()) {
        constexpr int rounds = 12;
        for (int round = 0; round < rounds && !stop.stop_requested(); ++round) {
            Path path;
            if (!planner->propose(path, longest))
                return {};
            ++stats.regions;
            progress(.1 + .8 * round / rounds);
            auto result = check(path);
            if (result.hasValidatedRoute())
                return result;
            if (lacksInputs(result) || !planner->learn(conflicts))
                return {};
        }
        return {};
    }

    // A direct passage is legal, but another one close to it can be better.
    RoutingResult improved(RoutingResult direct) {
        if (request.mode != RoutingMode::balanced || stop.stop_requested())
            return direct;
        const auto &route = direct.preferred();
        // The line can clear a side span. Prefer the main opening unless it is
        // inaccessible or leads to a lower clearance elsewhere.
        if (planner->usable() && planner->underLowerSpan())
            if (auto other = around(); other && !other->preferred().crossings.empty() &&
                                       other->preferred().minimumOverheadClearanceMeters > route.minimumOverheadClearanceMeters)
                return std::move(*other);
        // If it runs close to the minimum depth, price a second proposal through
        // deeper water. The larger margin only guides this proposal. The original
        // assessment and vessel remain unchanged.
        const double reserve = .25 * *profile.draftMeters;
        if (request.clearanceWeight > 0 &&
            *route.minimumUnderKeelClearanceMeters < profile.minimumUnderKeelClearanceMeters + reserve) {
            auto deeper = request;
            deeper.mode = RoutingMode::shortestDistance;
            deeper.alternatives = 1;
            deeper.vessel.minimumUnderKeelClearanceMeters += reserve;
            Search search(q, deeper, stop, progress);
            const auto option = search.run();
            add(option.statistics);
            if (option.hasValidatedRoute() && option.preferred().waypoints != points)
                if (auto other = check(option.preferred().waypoints);
                    other.hasValidatedRoute() && balancedCost(other.preferred(), request) < balancedCost(route, request))
                    return other;
        }
        return direct;
    }

    // Close one scheduled passage after the other. What gets by with less stays
    // in front.
    void bypass(RoutingResult &report) {
        constexpr size_t most = 16;
        std::vector<FeatureId> tried;
        for (bool found = true; found && !stop.stop_requested() && tried.size() < most;) {
            found = false;
            const auto &route = report.preferred();
            for (const auto &id : scheduled(route, request.mode)) {
                if (std::ranges::any_of(tried, [&](const auto &other) { return sameFeature(id, other); }))
                    continue;
                tried.push_back(id);
                found = true;
                const auto closure = planner->close(id);
                if (!closure)
                    break;
                auto other = around();
                if (other && schedulingCost(other->preferred(), request.mode) < schedulingCost(route, request.mode))
                    include(report, std::move(*other), true);
                else
                    planner->open(*closure);
                break;
            }
        }
    }

    // Ways around the other side of islands and shoals.
    void vary(RoutingResult &report) {
        const double longest = 3 * report.preferred().distanceNauticalMiles;
        unsigned tries = 0;
        for (size_t i = 0; i < report.candidates.size(); ++i)
            for (const auto &gate : planner->gates(report.candidates[i].waypoints)) {
                if (report.candidates.size() >= request.alternatives || ++tries > 2 * request.alternatives ||
                    stop.stop_requested())
                    return;
                const auto closure = planner->close(gate);
                if (!closure)
                    continue;
                if (auto other = around(longest * 1852); other && other->preferred().distanceNauticalMiles <= longest)
                    include(report, std::move(*other), false);
                planner->open(*closure);
            }
    }

    void include(RoutingResult &report, RoutingResult other, bool first) {
        auto &route = other.candidates.front();
        const double apart = std::clamp(.02 * 1852 * route.distanceNauticalMiles, *profile.beamMeters / 2, 200.);
        if (!first && std::ranges::any_of(report.candidates, [&](const auto &known) {
                return equivalent(known.waypoints, route.waypoints, apart);
            }))
            return;
        report.candidates.insert(first ? report.candidates.begin() : report.candidates.end(), std::move(route));
    }

    void rank(RoutingResult &report) {
        auto &routes = report.candidates;
        const auto sort = [&](const auto &cost) { std::ranges::stable_sort(routes, {}, cost); };
        switch (request.mode) {
        case RoutingMode::balanced:
            sort([&](const RouteCandidate &r) { return balancedCost(r, request); });
            break;
        case RoutingMode::fastestPassage:
            sort([](const RouteCandidate &r) { return r.duration; });
            break;
        case RoutingMode::fewestTurns:
            sort([](const RouteCandidate &r) { return 1852 * r.distanceNauticalMiles + 100. * r.legs.size(); });
            break;
        case RoutingMode::shortestDistance:
            sort([](const RouteCandidate &r) { return r.distanceNauticalMiles; });
            break;
        // The others are in order already.
        default:
            if (avoidsScheduled(request.mode))
                sort([&](const RouteCandidate &r) { return schedulingCost(r, request.mode); });
        }
        if (routes.size() > request.alternatives)
            routes.resize(request.alternatives);
        report.sources.clear();
        for (const auto &route : routes)
            for (const auto &source : route.sources)
                if (std::ranges::none_of(report.sources, [&](const Source &other) {
                        return source.source == other.source && source.member == other.member &&
                               source.fingerprint == other.fingerprint;
                    }))
                    report.sources.push_back(source);
    }

    // The nearest position in open water that passes the check of a required one.
    std::optional<GeoPosition> nearbyWater(GeoPosition from) {
        constexpr double farthest = 4000;
        for (const auto at : planner->nearby(from, farthest)) {
            ++stats.validationPasses;
            if (validate(q, {at, at}, profile, stop, &request, true).hasValidatedRoute())
                return at;
        }
        return {};
    }

    // Why the vessel cannot be at one of the required positions, if so. The
    // search does not move them.
    std::optional<RoutingResult> requiredPositions() {
        std::optional<RoutingResult> blocked;
        bool sketch = regionalRequest(request) && !request.accountForTides && !request.accountForCurrents;
        for (size_t i = 0; i < points.size(); ++i) {
            ++stats.validationPasses;
            // A zero-length native corridor has the same metric cap as either end
            // of a moving leg.
            auto cap = validate(q, {points[i], points[i]}, profile, stop, &request, true);
            if (cap.hasValidatedRoute())
                continue;
            // Only offer a map sketch for operational conditions or a potential
            // conflict with a generalized NOAA overview. Never treat these as
            // resolved or override detailed shoals or land.
            sketch = sketch && !cap.issues.empty() && std::ranges::all_of(cap.issues, [](const RouteIssue &issue) {
                if (!issue.feature)
                    return false;
                auto &type = issue.feature->type;
                return (issue.status == RouteStatus::conditional && (type == "RESARE" || type == "CTNARE")) ||
                       (issue.chart && overviewChart(*issue.chart) &&
                        (type == "LNDARE" || type == "DEPARE" || type == "M_QUAL"));
            });
            auto label = i == 0 ? "Departure" : i + 1 == points.size() ? "Destination" : "Via point";
            for (auto &issue : cap.issues)
                issue.reason = std::string(label) + ": " + issue.reason;
            // A berth or an anchorage in shoal water is often a little way from
            // water that qualifies.
            const auto closest = nearbyWater(points[i]);
            if (!blocked)
                blocked = std::move(cap);
            else {
                std::ranges::move(cap.issues, std::back_inserter(blocked->issues));
                std::ranges::move(cap.sources, std::back_inserter(blocked->sources));
            }
            if (closest)
                blocked->nearbyWater.push_back(
                    {i, *closest, ::chart::geodesicInverse({points[i].longitude, points[i].latitude},
                                                        {closest->longitude, closest->latitude}).distanceMetres});
        }
        if (blocked && sketch && !stop.stop_requested()) {
            Planner outline(q, request, points, stop, true);
            if (Path path; outline.propose(path) && path.size() > 2) {
                ++stats.regions;
                blocked->unverifiedSketch = std::move(path);
            }
        }
        return blocked;
    }

    void add(const RoutingStatistics &part) {
        stats.regions += part.regions;
        stats.validationPasses += part.validationPasses;
        stats.visibilityTests += part.visibilityTests;
        stats.searchExpansions += part.searchExpansions;
    }

    Queries &q;
    const RoutingRequest &request;
    const RoutingProfile &profile;
    std::stop_token stop;
    const std::function<void(double)> &progress;
    Path points;
    std::optional<Planner> planner;
    std::vector<Conflict> conflicts;
    RoutingStatistics stats;
    bool disconnectedTracks{};
};
} // namespace

RoutingResult calculate(Queries &q, const RoutingRequest &request, std::stop_token stop,
                        const std::function<void(double)> &progress) {
    return Search(q, request, std::move(stop), progress).run();
}
} // namespace chart_api::chart::routing

namespace chart_api::chart {
// Evaluate each leg against a caller-certified envelope at its actual entry
// time. Conditions must cover the entire spatial corridor and time interval.
// No interpolation between gauges or implicit waiting at a waypoint.
RoutingResult Routing::evaluateItinerary(Queries &q, const RoutingRequest &intent,
                                         const std::vector<GeoPosition> &points, std::stop_token stop) {
    auto generation = intent.forecastRevision ? intent.forecastRevision->load() : 0;
    auto best = evaluateSchedule(q, intent, points, stop, nullptr);
    // An earlier arrival does not dominate a later one when a gate is closed.
    // Evaluate each certified timetable separately, including the no-wait case.
    auto passes = best.statistics.validationPasses;
    auto cost = [&](const RouteCandidate &c) {
        if (intent.mode != RoutingMode::minimumWaitingTime)
            return *c.duration;
        auto delay = std::chrono::seconds::zero();
        for (const auto &leg : c.legs)
            delay += leg.transitAllowance + (leg.waitAfterArrival ? leg.waitAfterArrival->delay : std::chrono::seconds{});
        return delay;
    };
    for (const auto &option : intent.holdingOptions) {
        if (stop.stop_requested() || points.size() < 3 || !routing::valid(intent.vessel))
            break;
        if (std::count(points.begin()+1, points.end()-1, option.waypoint) != 1 ||
            !(option.radiusMeters >= routing::radius(intent.vessel)))
            continue;
        auto alternative = evaluateSchedule(q, intent, points, stop, &option);
        passes += alternative.statistics.validationPasses;
        if (alternative.hasValidatedRoute() &&
            (!best.hasValidatedRoute() || cost(alternative.preferred()) < cost(best.preferred())))
            best = std::move(alternative);
    }
    if ((intent.forecastRevision && generation != intent.forecastRevision->load()) ||
        (best.hasValidatedRoute() && !q.current(best.preferred().revision))) {
        best = {};
        best.status = RouteStatus::insufficientEvidence;
        best.issues.push_back({best.status, "Forecast or chart changed during timetable selection", {}});
    }
    best.statistics.validationPasses = passes;
    return best;
}

RoutingResult Routing::evaluateSchedule(Queries &q, const RoutingRequest &intent,
                                        const std::vector<GeoPosition> &points, std::stop_token stop,
                                        const HoldingOption *hold) {
    using enum RouteStatus;
    RoutingResult out;
    auto fail = [&](RouteStatus status, std::string reason, size_t leg = 0) {
        out.status = status;
        out.issues.push_back({status, std::move(reason), {}, leg});
        return out;
    };
    if (points.size() < 2 || points.size() > 2048 || !routing::valid(intent.vessel) ||
        !intent.departure || !intent.vessel.cruisingSpeedKnots || intent.conditions ||
        !(intent.accountForTides || intent.accountForCurrents))
        return fail(missingEnvironmentalData, "Provide a vessel, speed, departure and one geographic forecast source");
    if (intent.vessel.minimumTurningRadiusMeters > 0 && points.size() > 2)
        return fail(conditional, "A turn straddling separate forecasts requires joint maneuver bounds");
    RouteCandidate combined;
    combined.vessel = intent.vessel;
    combined.intent = intent;
    if (intent.forecastRevision)
        combined.forecastGeneration = intent.forecastRevision->load();
    combined.dataPolicy = intent.dataPolicy;
    combined.via = intent.via;
    combined.waypoints = points;
    // The geographic evaluator below checks an all-heading capsule on every leg.
    combined.sweepAxis = points;
    auto entry = *intent.departure;
    auto latest = UtcTime::max();
    auto lower = [](auto &value, auto other) {
        if (other && (!value || *other < *value))
            value = other;
    };
    for (size_t i = 1; i < points.size(); ++i) {
        if (stop.stop_requested())
            return fail(cancelled, "Forecast evaluation cancelled", i-1);
        auto r = intent;
        r.environment = {};
        r.via.clear();
        r.start = points[i-1];
        r.destination = points[i];
        r.departure = entry;
        if (!(std::abs(r.start.latitude) <= 90 && std::abs(r.start.longitude) <= 180 &&
              std::abs(r.destination.latitude) <= 90 && std::abs(r.destination.longitude) <= 180))
            return fail(failed, "Invalid geographic forecast position", i-1);
        auto c = intent.environment(r.start, r.destination, routing::radius(r.vessel), entry, stop);
        if (!c)
            return fail(missingEnvironmentalData, c.error().message, i-1);
        r.conditions = std::move(c).value();
        if (auto tide = resolveTide(q, r, stop); !tide)
            return fail(missingEnvironmentalData, tide.error().message, i-1);
        // All-heading caps protect the rotating hull at shared waypoints.
        auto result = routing::validate(q, {r.start, r.destination}, r.vessel, stop, &r, false, true);
        ++out.statistics.validationPasses;
        if (!result.hasValidatedRoute()) {
            for (auto &issue : result.issues)
                issue.leg = i-1;
            result.statistics = out.statistics;
            return result;
        }
        auto &part = result.preferred();
        if (!combined.revision) {
            combined.revision = part.revision;
            combined.id = part.id;
            combined.corridorRadiusMeters = part.corridorRadiusMeters;
        }
        if (!q.current(combined.revision) || !q.current(part.revision))
            return fail(insufficientEvidence, "Chart evidence changed during forecast evaluation", i-1);
        auto elapsed = entry - *intent.departure;
        latest = std::min(latest, part.departureWindow->latest - elapsed);
        entry = *part.estimatedArrival;
        auto leg = part.legs.front();
        if (hold && i+1 < points.size() && points[i] == hold->waypoint) {
            // The incoming all-heading capsule includes the stationary disk.
            // Keep its minimum level and current certification throughout the wait.
            if (!leg.operatingPassages.empty() || entry < hold->from ||
                entry > UtcTime::max() - hold->delay - intent.arrivalUncertainty)
                return fail(conditional, "Holding station unavailable on this approach", i-1);
            entry += hold->delay;
            auto until = std::min(hold->until, part.assumptions->until);
            if (entry + intent.arrivalUncertainty > until)
                return fail(missingEnvironmentalData, "Holding interval exceeds certified bounds", i-1);
            latest = std::min(latest, until - (entry - *intent.departure) - intent.arrivalUncertainty);
            leg.waitAfterArrival = *hold;
        }
        if (entry - *intent.departure > std::chrono::hours(24*366))
            return fail(searchLimitReached, "Itinerary duration limit exceeded", i-1);
        combined.sweepRadiiMeters.push_back(part.corridorRadiusMeters);
        combined.legConditions.push_back(*part.assumptions);
        combined.legs.push_back(std::move(leg));
        combined.distanceNauticalMiles += part.distanceNauticalMiles;
        lower(combined.minimumWaterDepthMeters, part.minimumWaterDepthMeters);
        lower(combined.minimumUnderKeelClearanceMeters, part.minimumUnderKeelClearanceMeters);
        lower(combined.minimumOverheadClearanceMeters, part.minimumOverheadClearanceMeters);
        auto append = [](auto &to, const auto &from) { to.insert(to.end(), from.begin(), from.end()); };
        append(combined.crossings, part.crossings);
        append(combined.locks, part.locks);
        append(combined.overviewReplacements, part.overviewReplacements);
        append(combined.sources, part.sources);
        for (auto note : part.advisories) {
            note.leg = i-1;
            routing::addAdvisory(combined.advisories, std::move(note));
        }
    }
    if (intent.forecastRevision && combined.forecastGeneration != intent.forecastRevision->load())
        return fail(missingEnvironmentalData, "Forecast changed while validating itinerary");
    combined.estimatedArrival = entry;
    combined.duration = std::chrono::duration_cast<std::chrono::seconds>(entry - *intent.departure);
    combined.departureWindow = DepartureWindow{*intent.departure, latest};
    out.sources = combined.sources;
    out.candidates.push_back(std::move(combined));
    out.status = validatedCandidate;
    return out;
}

Result<RoutingProfile> Routing::effectiveProfile() const {
    auto saved = activeProfile();
    auto nav = routing::fromNavigation(engine.navigation().snapshot());
    if (!saved) {
        if (saved.error().code != ErrorCode::unavailable)
            return saved.error();
        nav.origin = ProfileOrigin::navigation;
        if (!routing::valid(nav))
            return Error{ErrorCode::unavailable, "Configure a routing profile with complete vessel dimensions"};
        return nav;
    }
    auto &p = saved.value();
    p.horizontalPositionUncertaintyMeters = std::max(p.horizontalPositionUncertaintyMeters,
                                                      nav.horizontalPositionUncertaintyMeters);
    return saved;
}

Result<void> Routing::resolveProfile(RoutingRequest &request) const {
    if (request.holdingOptions.size() > 8 || (!request.holdingOptions.empty() && !request.environment))
        return Error{ErrorCode::invalidArgument, "Holding requires geographic water levels and at most eight options"};
    for (const auto &hold : request.holdingOptions)
        if (hold.authority.empty() || !(hold.radiusMeters > 0 && std::isfinite(hold.radiusMeters)) ||
            !(std::abs(hold.waypoint.latitude) <= 90 && std::abs(hold.waypoint.longitude) <= 180) ||
            hold.from >= hold.until || hold.delay <= std::chrono::seconds{} || hold.delay > std::chrono::hours(24))
            return Error{ErrorCode::invalidArgument, "Invalid holding position, certification or duration"};
    if (request.forecastRevision && !request.environment)
        return Error{ErrorCode::invalidArgument, "Forecast revision requires a refreshable source"};
    if (request.arrivalUncertainty < std::chrono::seconds::zero() ||
        request.arrivalUncertainty > std::chrono::hours(24 * 366))
        return Error{ErrorCode::invalidArgument, "Invalid arrival uncertainty"};
    if (request.vessel == RoutingProfile{}) {
        auto p = effectiveProfile();
        if (!p)
            return p.error();
        request.vessel = p.value();
    }
    if (request.vessel.origin == ProfileOrigin::navigation)
        return Error{ErrorCode::invalidState, "Confirm clearance allowances with an explicit or active profile"};
    if (request.vessel.origin == ProfileOrigin::saved || request.vessel.origin == ProfileOrigin::active) {
        auto current = request.vessel.origin == ProfileOrigin::active ? effectiveProfile() : profile(request.vessel.name);
        if (!current || current.value().profileId != request.vessel.profileId ||
            current.value().revision != request.vessel.revision)
            return Error{ErrorCode::invalidState, "Refresh changed vessel configuration"};
        if (request.vessel.origin == ProfileOrigin::active)
            request.vessel.horizontalPositionUncertaintyMeters = std::max(
                request.vessel.horizontalPositionUncertaintyMeters, current.value().horizontalPositionUncertaintyMeters);
    }
    request.accountForTides |= request.vessel.requireTides;
    request.accountForCurrents |= request.vessel.requireCurrents;
    if (!request.holdingOptions.empty() && !request.accountForTides)
        return Error{ErrorCode::invalidArgument, "Holding requires water level certification"};
    return {};
}

RoutingTask Routing::calculate(RoutingRequest request) const {
    if (auto resolved = resolveProfile(request); !resolved)
        return {resolved.error(), {}};
    auto data = std::make_shared<RoutingResult>();
    auto op = engine.submit([data, &q = engine.queries(), &storage = engine.storage(),
                             settings = engine.options().snapshot(), request = std::move(request)](
                                std::stop_token stop, const auto &progress) mutable -> Result<void> {
        if (request.edgeBudget < 1 || request.edgeBudget > 10000000)
            return Error{ErrorCode::invalidArgument, "Expected 1-10000000 edge tests per window"};
        if (!(request.clearanceWeight >= 0 && request.clearanceWeight <= 100 &&
              request.durationWeight >= 0 && request.durationWeight <= 100 &&
              request.turnPenaltyMeters >= 0 && request.turnPenaltyMeters <= 100000))
            return Error{ErrorCode::invalidArgument, "Invalid routing cost weights"};
        if (request.alternatives < 1 || request.alternatives > 5 || request.via.size() > 32)
            return Error{ErrorCode::invalidArgument, "Expected 1-5 candidates and at most 32 via points"};
        if (request.mode == RoutingMode::fastestPassage && !request.vessel.cruisingSpeedKnots)
            return Error{ErrorCode::invalidArgument, "Cruising speed required for fastest passage"};
        using enum RoutingDataPolicy;
        const bool acquire = request.dataPolicy == acquireMissing || request.dataPolicy == refreshAndAcquire;
        const bool local = request.dataPolicy == allAvailable && !settings.charts.localInputs.empty();
        if ((acquire || local) && routing::valid(request.vessel)) {
            std::vector<GeoPosition> points{request.start};
            points.insert(points.end(), request.via.begin(), request.via.end());
            points.push_back(request.destination);
            for (auto p : points)
                if (!(std::abs(p.latitude) <= 90 && std::abs(p.longitude) <= 180))
                    return Error{ErrorCode::invalidArgument, "Invalid acquisition coordinates"};
            bool need = request.dataPolicy == refreshAndAcquire || local;
            if (!need) {
                // A covered track may still lack continuous qualifying depth.
                const auto evidence = routing::validate(q, points, request.vessel, stop);
                need = evidence.status == RouteStatus::incompleteCoverage || evidence.status == RouteStatus::failed ||
                       evidence.status == RouteStatus::insufficientEvidence;
            }
            if (need && (local || !settings.network.chartsOffline())) {
                if (acquire && !request.acceptNoaaAgreement &&
                    (settings.charts.automaticRegionalProviders ||
                     std::ranges::find(settings.charts.providers, Provider::noaa) != settings.charts.providers.end()))
                    return Error{ErrorCode::agreementRequired,
                                 "Review storage().noaaAgreement() before acquiring NOAA ENC"};
                auto config = settings;
                config.network.offline = local;
                config.network.refresh = request.dataPolicy == refreshAndAcquire;
                config.charts.view.reset();
                config.charts.remoteCells.clear();
                config.charts.noaaCells.clear();
                if (local) {
                    config.charts.area.reset();
                    config.charts.providers = {Provider::local};
                    config.charts.automaticRegionalProviders = false;
                }
                for (size_t i = 1; i < points.size(); ++i) {
                    if (stop.stop_requested())
                        return Error{ErrorCode::cancelled, "Routing cancelled"};
                    if (acquire) {
                        GeoPoint a{points[i - 1].longitude, points[i - 1].latitude},
                            b{points[i].longitude, points[i].latitude};
                        auto leg = ::chart::geodesicInverse(a, b);
                        auto c = ::chart::geodesicDirect(a, leg.initialBearingDegrees, leg.distanceMetres / 2);
                        double nm = leg.distanceMetres / 3704 + std::max(1., routing::radius(request.vessel) / 1852.);
                        if (nm > 500 || std::abs(c.latitude) > 85)
                            return Error{ErrorCode::unsupported, "Route outside acquisition range"};
                        auto box = ::chart::app::radiusSelectionFor(c.longitude, c.latitude, nm, "Routing").bounds;
                        config.charts.area = GeoBounds{box.west, box.south, box.east, box.north};
                    }
                    auto prepared = storage.prepareForRouting(config, stop);
                    if (!prepared)
                        return prepared.error();
                    if (local)
                        break;
                }
            }
        }
        auto begin = std::chrono::steady_clock::now();
        if (request.environment) {
            auto path = request.via;
            path.insert(path.begin(), request.start);
            path.push_back(request.destination);
            auto generation = request.forecastRevision ? request.forecastRevision->load() : 0;
            *data = evaluateItinerary(q, request, path, stop);
            using enum RoutingMode;
            bool optimize = request.mode == fastestPassage || request.mode == minimumWaitingTime ||
                request.mode == avoidLocks || request.mode == avoidOpeningBridges || request.mode == greatestClearance ||
                request.mode == preferredChannels || (request.mode == balanced && data->hasValidatedRoute() &&
                (data->preferred().passageWindow()->expectedWaiting.count() ||
                 data->preferred().passageWindow()->transitAllowance.count() ||
                 *data->preferred().minimumUnderKeelClearanceMeters <
                    request.vessel.minimumUnderKeelClearanceMeters + .25 * *request.vessel.draftMeters));
            // Use static proposals as a bounded spatial frontier. A chart-only
            // proposal is never returned until every leg passes the forecast.
            if ((!data->hasValidatedRoute() || request.alternatives > 1 || optimize) && !stop.stop_requested() &&
                request.departure && request.vessel.minimumTurningRadiusMeters == 0 && !request.conditions) {
                auto seed = request;
                seed.environment = {};
                seed.vessel.requireTides = seed.vessel.requireCurrents = false;
                seed.accountForTides = seed.accountForCurrents = false;
                seed.alternatives = 5;
                auto proposals = routing::calculate(q, seed, stop, progress);
                auto stats = proposals.statistics;
                stats.validationPasses += data->statistics.validationPasses;
                for (const auto &proposal : proposals.candidates) {
                    if (stop.stop_requested())
                        break;
                    if (proposal.waypoints == path)
                        continue;
                    auto verified = evaluateItinerary(q, request, proposal.waypoints, stop);
                    stats.validationPasses += verified.statistics.validationPasses;
                    if (!verified.hasValidatedRoute())
                        continue;
                    if (!data->hasValidatedRoute())
                        *data = std::move(verified);
                    else {
                        data->sources.insert(data->sources.end(), verified.sources.begin(), verified.sources.end());
                        data->candidates.push_back(std::move(verified.candidates.front()));
                    }
                }
                // Preserve the static channel ordering for preferred-channel seeds.
                auto rank = [&](const RouteCandidate &c) -> double {
                    switch (request.mode) {
                    case fastestPassage: return c.duration->count();
                    case minimumWaitingTime: {
                        auto window = c.passageWindow();
                        return (window->expectedWaiting + window->transitAllowance).count();
                    }
                    case avoidLocks: return c.locks.size();
                    case avoidOpeningBridges: return std::ranges::count_if(c.crossings, &OverheadPassage::openingRequired);
                    case greatestClearance: return -*c.minimumUnderKeelClearanceMeters;
                    case balanced: return routing::balancedCost(c, request);
                    case fewestTurns: return c.legs.size();
                    case preferredChannels:
                        for (size_t i=0; i<proposals.candidates.size(); ++i)
                            if (proposals.candidates[i].waypoints == c.waypoints)
                                return i;
                        return proposals.candidates.size();
                    default: return c.distanceNauticalMiles;
                    }
                };
                std::ranges::stable_sort(data->candidates, {}, rank);
                if (data->candidates.size() > request.alternatives)
                    data->candidates.resize(request.alternatives);
                data->statistics = stats;
            }
            if ((request.forecastRevision && generation != request.forecastRevision->load()) ||
                std::ranges::any_of(data->candidates, [&](const auto &c) { return !q.current(c.revision); }))
                return Error{ErrorCode::unavailable, "Forecast or chart changed during passage selection"};
        } else if (auto tide = resolveTide(q, request, stop); !tide) {
            data->status = RouteStatus::missingEnvironmentalData;
            data->issues.push_back({data->status, tide.error().message, {}});
        } else
            *data = routing::calculate(q, request, stop, progress);
        data->statistics.elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin);
        if (!data->statistics.validationPasses)
            data->statistics.validationPasses = 1;
        if (stop.stop_requested())
            return Error{ErrorCode::cancelled, "Routing cancelled"};
        return {};
    });
    return track(std::move(op), data);
}
RoutingTask Routing::alternatives(RoutingRequest request) const {
    if (request.alternatives == 1)
        request.alternatives = 3;
    return calculate(std::move(request));
}

RoutingTask Routing::recalculate(const RouteCandidate &route, GeoPosition current) const {
    return recalculate(route, current, 0, std::chrono::system_clock::now());
}

RoutingTask Routing::recalculate(const RouteCandidate &route, GeoPosition current, size_t activeLeg,
                                 UtcTime departure, std::optional<PassageConditions> refreshed) const {
    if (activeLeg >= route.legs.size() || route.waypoints.size() != route.legs.size() + 1)
        return {Error{ErrorCode::invalidArgument, "Invalid active leg"}, {}};
    auto request = route.intent;
    if (route.vessel.origin == ProfileOrigin::active) {
        auto effective = effectiveProfile();
        if (!effective || effective.value() != route.vessel)
            return {Error{ErrorCode::invalidState, "Confirm changed vessel profile before recalculation"}, {}};
    }
    request.start = current;
    request.destination = route.waypoints.back();
    request.vessel = route.vessel;
    request.dataPolicy = route.dataPolicy;
    request.via = route.via;
    // Only a caller-confirmed leg index establishes progress on a looping itinerary.
    for (size_t i = 1; i <= activeLeg && !request.via.empty(); ++i)
        if (route.waypoints[i] == request.via.front())
            request.via.erase(request.via.begin());
    if (!request.via.empty() && current == request.via.front())
        request.via.erase(request.via.begin());
    request.departure = departure;
    if (refreshed && request.environment)
        return {Error{ErrorCode::invalidArgument, "Update the geographic forecast source"}, {}};
    if (refreshed)
        request.conditions = std::move(refreshed);
    return calculate(std::move(request));
}

RoutingTask Routing::findDepartureWindows(RoutingRequest request, std::vector<PassageConditions> intervals) const {
    if (auto resolved = resolveProfile(request); !resolved)
        return {resolved.error(), {}};
    if (request.environment && intervals.empty() && !request.conditions) {
        if (request.departureSamples == 1)
            return calculate(std::move(request));
        if (!request.departure || request.departureSamples < 1 || request.departureSamples > 24 ||
            request.departureStep <= std::chrono::seconds::zero() || request.departureStep > std::chrono::hours(24) ||
            *request.departure > UtcTime::max() - request.departureStep * (request.departureSamples - 1) ||
            request.via.size() > 32 || request.dataPolicy == RoutingDataPolicy::acquireMissing ||
            request.dataPolicy == RoutingDataPolicy::refreshAndAcquire)
            return {Error{ErrorCode::invalidArgument, "Use 1-24 departures, a positive step up to 24 h and local charts"}, {}};
        auto data = std::make_shared<RoutingResult>();
        auto op = engine.submit([data, &q = engine.queries(), request = std::move(request)]
            (std::stop_token stop, const auto &progress) mutable -> Result<void> {
            auto start = std::chrono::steady_clock::now();
            auto initial = *request.departure;
            auto path = request.via;
            path.insert(path.begin(), request.start);
            path.push_back(request.destination);
            auto revision = request.forecastRevision ? request.forecastRevision->load() : 0;
            // Test independent times, including times after a failed sample.
            // Never infer feasibility in a gap between confirmed intervals.
            for (unsigned i = 0; i < request.departureSamples; ++i) {
                if (stop.stop_requested())
                    return Error{ErrorCode::cancelled, "Window search cancelled"};
                request.departure = initial + request.departureStep * i;
                auto checked = evaluateItinerary(q, request, path, stop);
                data->statistics.validationPasses += checked.statistics.validationPasses;
                if (checked.hasValidatedRoute()) {
                    auto &candidate = checked.candidates.front();
                    if (data->candidates.empty() ||
                        candidate.departureWindow->latest > data->candidates.back().departureWindow->latest) {
                        data->sources.insert(data->sources.end(), checked.sources.begin(), checked.sources.end());
                        data->candidates.push_back(std::move(candidate));
                    }
                    data->status = RouteStatus::validatedCandidate;
                    data->issues.clear();
                } else if (!data->hasValidatedRoute()) {
                    data->status = checked.status;
                    data->issues = std::move(checked.issues);
                }
                progress(double(i+1)/request.departureSamples);
            }
            if ((request.forecastRevision && revision != request.forecastRevision->load()) ||
                std::ranges::any_of(data->candidates, [&](const auto &c) { return !q.current(c.revision); }))
                return Error{ErrorCode::unavailable, "Forecast or chart changed during window search"};
            data->statistics.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start);
            return {};
        });
        return track(std::move(op), data);
    }
    if (request.environment)
        return {Error{ErrorCode::invalidArgument, "Select one forecast source"}, {}};
    if (intervals.empty() && request.conditions)
        intervals.push_back(*request.conditions);
    if (intervals.empty() || intervals.size() > 24 || (!request.accountForTides && !request.accountForCurrents) ||
        request.via.size() > 32 || request.dataPolicy == RoutingDataPolicy::acquireMissing ||
        request.dataPolicy == RoutingDataPolicy::refreshAndAcquire)
        return {Error{ErrorCode::invalidArgument, "Provide 1-24 environmental intervals and local chart evidence"}, {}};
    auto data = std::make_shared<RoutingResult>();
    auto op = engine.submit(
        [data, &q = engine.queries(), request = std::move(request),
         intervals = std::move(intervals)](std::stop_token stop, const auto &progress) mutable -> Result<void> {
            const auto earliest = request.departure;
            request.alternatives = 1;
            data->status = RouteStatus::missingEnvironmentalData;
            for (size_t i = 0; i < intervals.size(); ++i) {
                if (stop.stop_requested())
                    return Error{ErrorCode::cancelled, "Window search cancelled"};
                const auto &interval = intervals[i];
                request.departure = std::max(interval.from, earliest.value_or(interval.from));
                request.conditions = interval;
                if (auto tide = resolveTide(q, request, stop); !tide) {
                    if (!data->hasValidatedRoute()) {
                        data->status = RouteStatus::missingEnvironmentalData;
                        data->issues = {{data->status, tide.error().message, {}}};
                    }
                    continue;
                }
                auto checked = routing::calculate(q, request, stop, [](double) {});
                if (checked.hasValidatedRoute()) {
                    auto &candidate = checked.candidates.front();
                    candidate.departureWindow->earliest = *request.departure;
                    data->candidates.push_back(std::move(candidate));
                    data->status = RouteStatus::validatedCandidate;
                    data->sources.insert(data->sources.end(), checked.sources.begin(), checked.sources.end());
                } else if (!data->hasValidatedRoute()) {
                    data->status = checked.status;
                    data->issues = std::move(checked.issues);
                }
                progress(double(i + 1) / intervals.size());
            }
            if (stop.stop_requested())
                return Error{ErrorCode::cancelled, "Window search cancelled"};
            if (data->hasValidatedRoute()) {
                data->issues.clear();
                std::ranges::sort(data->candidates, {}, [](const auto &r) { return r.departureWindow->earliest; });
            }
            return {};
        });
    return track(std::move(op), data);
}

RoutingTask Routing::calculate(GeoPosition a, GeoPosition b, RoutingProfile p) const {
    RoutingRequest request;
    request.start = a;
    request.destination = b;
    request.vessel = p;
    request.mode = p.preferredMode;
    return calculate(std::move(request));
}
RoutingTask Routing::calculate(GeoPosition a, GeoPosition b) const {
    return calculateVia(a, {}, b);
}
RoutingTask Routing::calculateTo(GeoPosition b) const {
    auto nav = engine.navigation().snapshot();
    if (!nav.state.position || nav.stale || nav.state.fix == FixQuality::lost || nav.state.fix == FixQuality::absent)
        return {Error{ErrorCode::unavailable, "Current ownship fix required"}, {}};
    return calculate(*nav.state.position, b);
}
RoutingTask Routing::calculateVia(GeoPosition a, std::vector<GeoPosition> via, GeoPosition b) const {
    RoutingRequest request;
    request.start = a;
    request.destination = b;
    request.via = std::move(via);
    if (auto resolved = resolveProfile(request); !resolved)
        return {resolved.error(), {}};
    request.mode = request.vessel.preferredMode;
    return calculate(std::move(request));
}
} // namespace chart_api::chart
