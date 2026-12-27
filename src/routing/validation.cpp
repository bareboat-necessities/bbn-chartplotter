#include "internal.hpp"
#include "charts/navigation_queries.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <atomic>
#include <deque>
#include <mutex>

namespace bbn::chart {
struct Routing::History {
    std::mutex mutex;
    std::deque<std::pair<Operation, std::weak_ptr<const RoutingResult>>> entries;
};
Routing::Routing(Engine &e) : history(std::make_shared<History>()), engine(e) {}
RoutingTask Routing::track(Result<Operation> op, std::shared_ptr<RoutingResult> data) const {
    if (op) {
        std::lock_guard lock(history->mutex);
        if (history->entries.size() >= 64)
            history->entries.pop_front();
        history->entries.emplace_back(op.value(), data);
    }
    return {std::move(op), std::move(data)};
}
Result<RouteLeg> Routing::inspectSegment(RouteId route, size_t index) const {
    std::lock_guard lock(history->mutex);
    for (auto &[op, ref] : history->entries) {
        if (op.state() != OperationState::completed)
            continue;
        if (auto result = ref.lock())
            for (auto &item : result->candidates)
                if (item.id == route) {
                    if (index >= item.legs.size())
                        return Error{ErrorCode::invalidArgument, "Invalid segment"};
                    return item.legs[index];
                }
    }
    return Error{ErrorCode::unavailable, "Expired or unknown route"};
}
Result<std::vector<RouteIssue>> Routing::explainFailure(OperationId id) const {
    std::lock_guard lock(history->mutex);
    for (auto &[op, ref] : history->entries)
        if (op.id() == id) {
            if (auto outcome = op.result(); !outcome)
                return outcome.error();
            if (auto result = ref.lock())
                return result->issues;
        }
    return Error{ErrorCode::unavailable, "Expired or unknown routing operation"};
}
Result<std::shared_ptr<const RoutingResult>> RoutingTask::waitForResult() const {
    if (!operation)
        return operation.error();
    auto done = operation.value().wait();
    if (!done)
        return done.error();
    return std::shared_ptr<const RoutingResult>(output);
}

RoutingTask Routing::validate(std::vector<GeoPosition> points, RoutingProfile vessel) const {
    auto data = std::make_shared<RoutingResult>();
    auto op = engine.submit([data, &q = engine.queries(), points = std::move(points),
                             vessel](std::stop_token stop, const auto &) -> Result<void> {
        auto start = std::chrono::steady_clock::now();
        *data = routing::validate(q, points, vessel, stop);
        data->statistics.validationPasses = 1;
        data->statistics.elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
        if (stop.stop_requested())
            return Error{ErrorCode::cancelled, "Validation cancelled"};
        return {};
    });
    return track(std::move(op), data);
}

namespace routing {
using enum RouteStatus;
bool valid(const RoutingProfile &p) {
    for (auto d : {p.lengthMeters, p.beamMeters, p.draftMeters, p.airDraftMeters})
        if (!d || !std::isfinite(*d) || *d <= 0)
            return false;
    for (double x :
         {p.minimumUnderKeelClearanceMeters, p.minimumLateralClearanceMeters, p.minimumOverheadClearanceMeters,
          p.minimumTurningRadiusMeters, p.horizontalPositionUncertaintyMeters, p.chartPositionUncertaintyMeters,
          p.squatAllowanceMeters, p.motionAllowanceMeters, p.depthUncertaintyMeters, p.heightUncertaintyMeters})
        if (!std::isfinite(x) || x < 0)
            return false;
    return radius(p) <= 100000;
}

double radius(const RoutingProfile &p) {
    // Enclose every heading about the vessel centre, including the turn fillet.
    // Pad for the inscribed GEOS round caps and projection refinement.
    return 0.25 + 1.001 * (0.5 * std::hypot(*p.lengthMeters, *p.beamMeters) + p.minimumLateralClearanceMeters +
                           p.horizontalPositionUncertaintyMeters + p.chartPositionUncertaintyMeters +
                           p.minimumTurningRadiusMeters);
}

namespace {
std::optional<double> number(const Feature &f, std::string_view key) {
    for (const auto *attributes : {&f.sourceAttributes, &f.attributes})
        for (const auto &a : *attributes)
            if (a.name == key) {
                double v{};
                auto last = a.value.data() + a.value.size();
                auto r = std::from_chars(a.value.data(), last, v);
                if (r.ec == std::errc{} && r.ptr == last && std::isfinite(v))
                    return v;
                return {};
            }
    return {};
}
bool type(const Feature &f, std::initializer_list<std::string_view> names) {
    return std::ranges::any_of(names, [&](auto n) { return f.id.type == n || f.objectClass == n; });
}
std::optional<double> metres(const DepthEvidence &d) {
    if (d.uncertain || !d.value || !std::isfinite(*d.value) || d.datum.empty())
        return {};
    return ::chart::chartMetres(*d.value, d.units);
}
} // namespace

std::optional<RouteIssue> exclusion(const Feature &f, const RoutingProfile &p, const PassageConditions *water) {
    auto issue = [&](RouteStatus status, std::string reason) { return RouteIssue{status, std::move(reason), f.id}; };
    if (f.barrier || type(f, {"OFSPLF", "OffshorePlatform",
                              "CAUSWY", "Causeway",
                              "FLODOC", "FloatingDock",
                              "MORFAC", "MooringWarpingFacility",
                              "COALNE", "Coastline",
                              "PYLONS", "PylonBridgeSupport",
                              "DAMCON", "Dam",
                              "SLCONS", "ShorelineConstruction",
                              "PONTON", "Pontoon",
                              "HULKES", "Hulk",
                              "CONVYR", "Conveyor",
                              "DRYDOC", "DryDock"}))
        return issue(prohibitedPassage, "Land, obstruction or prohibited passage");
    if (type(f, {"FAIRWY", "Fairway", "NAVLNE", "NavigationLine", "RECTRC", "RecommendedTrack", "ISTZNE",
                 "InshoreTrafficZone"})) {
        auto direction = number(f, "TRAFIC");
        if (!direction)
            direction = number(f, "trafficFlow");
        if (direction && *direction != 4)
            return issue(conditional, "Directional passage requires confirmed traffic flow");
    }
    if (auto level = number(f, "WATLEV"); level && (*level == 2 || *level == 4 || *level == 5))
        return issue(insufficientEvidence, "Exposed or drying feature requires verification");
    if (f.restricted ||
        type(f, {"OSPARE", "OffshoreProductionArea", "DMPGRD", "DumpingGround", "GATCON", "Gate", "LOKBSN", "LockBasin",
                 "PRCARE", "PrecautionaryArea", "MIPARE", "MilitaryPracticeArea"}))
        return issue(conditional, "Restriction or operation needs confirmation");
    if (type(f, {"UNSARE", "UnsurveyedArea"}) || number(f, "CATZOC").value_or(0) >= 5 ||
        number(f, "POSACC").value_or(0) > p.chartPositionUncertaintyMeters)
        return issue(insufficientEvidence, "Unsurveyed or position accuracy outside allowance");
    for (const auto &d : f.depths)
        if (d.horizontalAccuracyMeters.value_or(0.) > p.chartPositionUncertaintyMeters)
            return issue(insufficientEvidence, "Resolved position uncertainty exceeds corridor allowance");
    if (f.overhead) {
        auto width = number(f, "horizontalClearanceFixed.horizontalClearanceValue");
        if (!width)
            width = number(f, "HORCLR");
        if (width &&
            *width < *p.beamMeters + 2 * (p.minimumLateralClearanceMeters + p.horizontalPositionUncertaintyMeters +
                                          p.chartPositionUncertaintyMeters))
            return issue(insufficientWidth, "Insufficient charted width");
        for (auto &d : f.depths) {
            if (d.kind != DepthKind::verticalClearance || d.attribute == "VERCOP" ||
                d.attribute.starts_with("verticalClearanceOpen"))
                continue;
            if (water && (!water->maximumLevelAtCrossingsMeters || water->clearanceDatum != d.datum ||
                          !std::isfinite(*water->maximumLevelAtCrossingsMeters) || d.datum == "24"))
                return issue(missingEnvironmentalData, "Unknown water level relative to crossing datum");
            auto h = metres(d);
            if (!h)
                return issue(insufficientEvidence, "Unknown crossing height or vertical reference");
            double available = *h - (water ? *water->maximumLevelAtCrossingsMeters : 0.);
            if (available < *p.airDraftMeters + p.minimumOverheadClearanceMeters + p.motionAllowanceMeters +
                                std::max({p.heightUncertaintyMeters, d.verticalAccuracyMeters.value_or(0.),
                                          number(f, "VERACC").value_or(0.)}))
                return issue(insufficientHeight, "Insufficient overhead clearance");
        }
        // Never treat a bridge aggregate or an opening span as an individually located fixed span.
        bool fixed = type(f, {"SpanFixed"}) && width && *width >= 2 * radius(p);
        bool safeCable = type(f, {"CBLOHD", "CableOverhead"});
        if (!f.modeled && !f.id.type.starts_with("osea:") && f.chart.producer != "C-MAP (CM93 v2)" &&
            f.depths.size() == 1 && f.associations.empty() && f.supportingText.empty() &&
            !std::ranges::any_of(f.sourceAttributes, [](const auto &a) {
                return a.name == "STATUS" || a.name == "status" || a.name == "INFORM" || a.name == "TXTDSC" ||
                       a.name.starts_with("information") || a.name.starts_with("fixedDateRange");
            })) {
            const auto &d = f.depths.front();
            if (metres(d) && ((fixed && d.attribute == "verticalClearanceFixed.verticalClearanceValue") ||
                              (safeCable && (d.attribute == "VERCSA" ||
                                             d.attribute == "verticalClearanceSafe.verticalClearanceValue"))))
                return {};
        }
        return issue(insufficientEvidence, "Unverified crossing span, reference level or operating status");
    }
    for (auto &d : f.depths) {
        if (d.kind == DepthKind::modeled || d.kind == DepthKind::interpolated)
            continue;
        auto depth = metres(d);
        if (!depth)
            return issue(insufficientEvidence, "Unresolved depth, survey quality, units or datum");
        if (water && (d.datum != water->soundingDatum || d.datum == "24"))
            return issue(missingEnvironmentalData, "Water level reference does not match depth datum");
        if (*depth + (water ? *water->minimumWaterLevelMeters : 0.) <
            *p.draftMeters + p.minimumUnderKeelClearanceMeters + p.squatAllowanceMeters + p.motionAllowanceMeters +
                std::max({p.depthUncertaintyMeters, d.verticalAccuracyMeters.value_or(0.),
                          number(f, "SOUACC").value_or(0.)}))
            return issue(insufficientDepth, "Lower depth bound below requirement");
    }
    return {};
}

RoutingResult validate(Queries &queries, const std::vector<GeoPosition> &points, const RoutingProfile &p,
                       std::stop_token stop, const RoutingRequest *request, bool endpoint) {
    RoutingResult result;
    auto fail = [&](RouteStatus status, std::string message) {
        result.status = status;
        result.issues.push_back({status, std::move(message), {}});
        return std::move(result);
    };
    if (!valid(p))
        return fail(insufficientEvidence, "Supply vessel dimensions and nonnegative margins");
    if (points.size() < 2 || points.size() > 2048)
        return fail(failed, "Expected 2 to 2048 route points");
    ::chart::NavigationQuery corridor;
    corridor.kind = ::chart::NavigationQueryKind::corridor;
    corridor.radiusMetres = radius(p);
    for (auto point : points) {
        if (!(std::abs(point.latitude) <= 90 && std::abs(point.longitude) <= 180))
            return fail(failed, "Invalid position");
        corridor.points.push_back({point.longitude, point.latitude});
    }
    RouteCandidate route;
    static std::atomic<std::uint64_t> nextId{1};
    route.id = RouteId(nextId.fetch_add(1, std::memory_order_relaxed));
    route.vessel = p;
    if (request) {
        route.via = request->via;
        route.dataPolicy = request->dataPolicy;
    }
    route.waypoints = points;
    route.corridorRadiusMeters = corridor.radiusMetres;
    auto conditions = request && request->conditions ? &*request->conditions : nullptr;
    bool tides = request && request->accountForTides;
    bool currents = request && request->accountForCurrents;
    auto water = tides ? conditions : nullptr;
    if (p.cruisingSpeedKnots && !(std::isfinite(*p.cruisingSpeedKnots) && *p.cruisingSpeedKnots > 0))
        return fail(failed, "Expected a positive finite cruising speed");
    if (tides || currents) {
        if (!conditions || !request->departure || !p.cruisingSpeedKnots || *request->departure < conditions->from ||
            *request->departure >= conditions->until)
            return fail(missingEnvironmentalData, "Need departure, speed and applicable UTC conditions");
        if (tides && (!water->minimumWaterLevelMeters || !std::isfinite(*water->minimumWaterLevelMeters) ||
                      water->soundingDatum.empty()))
            return fail(missingEnvironmentalData, "Missing sounding reference or water level");
        if (currents && (!conditions->eastCurrentMetersPerSecond || !conditions->northCurrentMetersPerSecond ||
                         !std::isfinite(*conditions->eastCurrentMetersPerSecond) ||
                         !std::isfinite(*conditions->northCurrentMetersPerSecond)))
            return fail(missingEnvironmentalData, "Missing current vector");
        route.assumptions = *conditions;
    }
    double elapsed{};
    double consumed{};
    for (size_t i = 1; !endpoint && i < points.size(); ++i) {
        auto leg = ::chart::geodesicInverse(corridor.points[i - 1], corridor.points[i]);
        double tangent{};
        if (i + 1 < points.size()) {
            auto next = ::chart::geodesicInverse(corridor.points[i], corridor.points[i + 1]);
            double angle = std::abs(std::remainder(next.initialBearingDegrees - leg.finalBearingDegrees, 360.));
            tangent = p.minimumTurningRadiusMeters * std::tan(angle * std::numbers::pi / 360.);
        }
        if (!(leg.distanceMetres > 0 && leg.distanceMetres >= consumed + tangent))
            return fail(insufficientWidth, "Insufficient leg length for turn or duplicate waypoint");
        consumed = tangent;
        route.distanceNauticalMiles += leg.distanceMetres / 1852.;
        RouteLeg detail;
        detail.start = points[i - 1];
        detail.end = points[i];
        detail.distanceNauticalMiles = leg.distanceMetres / 1852.;
        detail.bearingTrue = leg.initialBearingDegrees;
        if (p.cruisingSpeedKnots) {
            double speed = *p.cruisingSpeedKnots * 1852 / 3600;
            if (currents) {
                double angle = leg.initialBearingDegrees * std::numbers::pi / 180.;
                double east = *conditions->eastCurrentMetersPerSecond, north = *conditions->northCurrentMetersPerSecond;
                double across = east * std::cos(angle) - north * std::sin(angle);
                if (std::abs(across) >= speed)
                    return fail(conditional, "Cannot maintain track against current");
                speed = std::sqrt(speed * speed - across * across) + east * std::sin(angle) + north * std::cos(angle);
            }
            if (!(speed > 0 && std::isfinite(speed)))
                return fail(conditional, "No forward progress");
            elapsed += leg.distanceMetres / speed;
            if (!(elapsed < 366 * 86400.))
                return fail(searchLimitReached, "Passage duration limit exceeded");
            detail.speedOverGroundKnots = speed * 3600 / 1852;
            route.duration = std::chrono::seconds(static_cast<long long>(std::ceil(elapsed)));
            if (request && request->departure) {
                if (*request->departure > UtcTime::max() - *route.duration)
                    return fail(failed, "Invalid arrival time");
                detail.estimatedArrival = *request->departure + *route.duration;
                route.estimatedArrival = detail.estimatedArrival;
                if ((tides || currents) && *route.estimatedArrival > conditions->until)
                    return fail(missingEnvironmentalData, "Passage exceeds environmental interval");
            }
        }
        route.legs.push_back(detail);
    }
    auto survey = queries.routingEvidence(points, corridor.radiusMetres, stop,
                                          request ? request->dataPolicy : RoutingDataPolicy::allAvailable);
    if (!survey)
        return fail(survey.error().code == ErrorCode::resourceLimit ? searchLimitReached : failed,
                    survey.error().message);
    auto &data = survey.value();
    result.sources = std::move(data.coverageSources);
    result.gaps = std::move(data.gaps);
    std::vector<::chart::CorridorEvidence> areas(result.sources.size());
    auto lower = [](std::optional<double> &target, double value) {
        if (!target || value < *target)
            target = value;
    };
    auto legs = [&](const Feature &f) {
        if (endpoint)
            return std::vector<std::size_t>{};
        if (route.legs.size() == 1)
            return std::vector<std::size_t>{0};
        return ::chart::corridorLegs(corridor, f.geometryWkb, stop);
    };
    std::string datum;
    std::optional<LocalDatumOrigin> localOrigin;
    for (auto &f : data.features) {
        if (auto problem = exclusion(f, p, water)) {
            result.issues.push_back(std::move(*problem));
            continue;
        }
        if (f.overhead) {
            auto width = number(f, "horizontalClearanceFixed.horizontalClearanceValue");
            if (type(f, {"SpanFixed"}) && (!width || !::chart::clearsSpanEnds(corridor, f.geometryWkb, *width, stop))) {
                result.issues.push_back({insufficientWidth, "Unconfirmed usable span or pier proximity", f.id});
                continue;
            }
            const auto &d = f.depths.front();
            double available = *metres(d) - (water ? *water->maximumLevelAtCrossingsMeters : 0.);
            route.crossings.push_back({f.id, available, width, d.datum});
            double clearance = available - *p.airDraftMeters - p.motionAllowanceMeters;
            for (auto i : legs(f)) {
                lower(route.legs[i].minimumOverheadClearanceMeters, clearance);
                if (width)
                    lower(route.legs[i].minimumPassageWidthMeters, *width);
            }
            if (!route.minimumOverheadClearanceMeters || clearance < *route.minimumOverheadClearanceMeters)
                route.minimumOverheadClearanceMeters = clearance;
            continue;
        }
        if (f.modeled || f.id.fingerprint.empty() || f.id.type.starts_with("osea:") ||
            f.chart.producer == "C-MAP (CM93 v2)")
            continue;
        auto source = std::ranges::find_if(result.sources, [&](auto &s) {
            return s.source == f.id.source && s.member == f.id.member && s.fingerprint == f.id.fingerprint;
        });
        if (source == result.sources.end())
            continue;
        auto &area = areas[source - result.sources.begin()];
        if (type(f, {"M_COVR", "DataCoverage"})) {
            if (number(f, "CATCOV") == 2 || number(f, "categoryOfCoverage") == 2)
                area.exclusions.push_back(f.geometryWkb);
            else
                area.coverage.push_back(f.geometryWkb);
        }
        for (auto &d : f.depths)
            if (d.kind == DepthKind::area && type(f, {"DEPARE", "DepthArea", "DRGARE", "DredgedArea"})) {
                if (!datum.empty() && (datum != d.datum || localOrigin != d.localOrigin))
                    return fail(insufficientEvidence, "Incompatible depth references");
                datum = d.datum;
                localOrigin = d.localOrigin;
                auto depth = metres(d);
                if (!depth)
                    return fail(insufficientEvidence, "Unknown lower depth bound");
                double charted = *depth;
                if (water)
                    *depth += *water->minimumWaterLevelMeters;
                for (auto i : legs(f)) {
                    auto &detail = route.legs[i];
                    lower(detail.minimumChartedDepthMeters, charted);
                    lower(detail.minimumAvailableDepthMeters, *depth);
                    lower(detail.minimumUnderKeelClearanceMeters,
                          *depth - *p.draftMeters - p.squatAllowanceMeters - p.motionAllowanceMeters);
                    if (std::ranges::none_of(detail.sources, [&](const Source &s) {
                            return s.fingerprint == source->fingerprint && s.source == source->source &&
                                   s.member == source->member;
                        }))
                        detail.sources.push_back(*source);
                }
                area.depths.push_back(f.geometryWkb);
                if (!route.minimumWaterDepthMeters || *depth < *route.minimumWaterDepthMeters)
                    route.minimumWaterDepthMeters = *depth;
            }
    }
    if (!result.issues.empty()) {
        result.status = result.issues.front().status;
        return result;
    }
    if (!data.complete)
        return fail(insufficientEvidence, "Incomplete chart query or metadata");
    if (!::chart::coversCorridor(corridor, areas, false, stop))
        return fail(incompleteCoverage, "Missing continuous chart coverage");
    result.gaps.clear();
    if (!::chart::coversCorridor(corridor, areas, true, stop))
        return fail(insufficientEvidence, "No continuous qualifying depth coverage");
    route.minimumUnderKeelClearanceMeters =
        *route.minimumWaterDepthMeters - *p.draftMeters - p.squatAllowanceMeters - p.motionAllowanceMeters;
    for (auto &leg : route.legs) {
        if (!leg.minimumAvailableDepthMeters)
            return fail(insufficientEvidence, "Incomplete leg depth report");
        leg.coverage = Coverage::covered;
    }
    route.revision = data.revision;
    route.sources = result.sources;
    if (route.assumptions && route.duration)
        route.departureWindow = DepartureWindow{route.assumptions->from, route.assumptions->until - *route.duration};
    result.candidates.push_back(std::move(route));
    result.status = validatedCandidate;
    return result;
}
} // namespace routing
} // namespace bbn::chart

namespace bbn::chart {
Result<QueryTask<RouteSurvey>> Routing::coverage(RoutingRequest r) const { return survey(std::move(r), false); }
Result<QueryTask<RouteSurvey>> Routing::requiredData(RoutingRequest r) const { return survey(std::move(r), true); }
Result<QueryTask<RouteSurvey>> Routing::survey(RoutingRequest r, bool evaluate) const {
    if (auto checked = estimate(r); !checked)
        return checked.error();
    return engine.queries().async<RouteSurvey>(
        [r = std::move(r), evaluate](const Queries &queries, std::stop_token stop) -> Result<RouteSurvey> {
            std::vector<GeoPosition> points{r.start};
            points.insert(points.end(), r.via.begin(), r.via.end());
            points.push_back(r.destination);
            ::chart::NavigationQuery corridor;
            corridor.kind = ::chart::NavigationQueryKind::corridor;
            corridor.radiusMetres = routing::radius(r.vessel);
            for (auto p : points)
                corridor.points.push_back({p.longitude, p.latitude});
            auto observed = queries.routingEvidence(points, corridor.radiusMetres, stop, r.dataPolicy);
            if (!observed)
                return observed.error();
            auto &data = observed.value();
            RouteSurvey out;
            out.sources = std::move(data.coverageSources);
            out.gaps = std::move(data.gaps);
            std::vector<::chart::CorridorEvidence> areas(out.sources.size());
            std::string reference;
            std::optional<LocalDatumOrigin> origin;
            bool compatible = true;
            for (const auto &f : data.features) {
                if (stop.stop_requested())
                    return Error{ErrorCode::cancelled, "Survey cancelled"};
                if (f.modeled || f.id.fingerprint.empty() || f.id.type.starts_with("osea:") ||
                    f.chart.producer == "C-MAP (CM93 v2)")
                    continue;
                auto s = std::ranges::find_if(out.sources, [&](auto &source) {
                    return source.source == f.id.source && source.member == f.id.member &&
                           source.fingerprint == f.id.fingerprint;
                });
                if (s == out.sources.end())
                    continue;
                auto &area = areas[s - out.sources.begin()];
                if (routing::type(f, {"M_COVR", "DataCoverage"})) {
                    if (routing::number(f, "CATCOV") == 2 || routing::number(f, "categoryOfCoverage") == 2)
                        area.exclusions.push_back(f.geometryWkb);
                    else
                        area.coverage.push_back(f.geometryWkb);
                }
                if (routing::type(f, {"DEPARE", "DepthArea", "DRGARE", "DredgedArea"}))
                    for (const auto &d : f.depths)
                        if (d.kind == DepthKind::area && routing::metres(d)) {
                            if (!reference.empty() && (d.datum != reference || d.localOrigin != origin))
                                compatible = false;
                            reference = d.datum;
                            origin = d.localOrigin;
                            area.depths.push_back(f.geometryWkb);
                        }
                if (evaluate) {
                    if (auto issue = routing::exclusion(
                            f, r.vessel,
                            r.accountForTides && r.conditions && r.conditions->minimumWaterLevelMeters ? &*r.conditions
                                                                                                       : nullptr))
                        out.issues.push_back(std::move(*issue));
                }
            }
            if (data.complete) {
                out.coverage = ::chart::coversCorridor(corridor, areas, false, stop) ? Coverage::covered
                               : out.sources.empty()                                 ? Coverage::uncovered
                                                                                     : Coverage::partial;
                if (out.coverage == Coverage::covered) {
                    out.gaps.clear();
                    out.continuousChartedDepth = compatible && ::chart::coversCorridor(corridor, areas, true, stop);
                }
            }
            if (stop.stop_requested())
                return Error{ErrorCode::cancelled, "Survey cancelled"};
            if (evaluate) {
                if (!data.complete)
                    out.issues.push_back({RouteStatus::insufficientEvidence, "Incomplete query or chart metadata", {}});
                if (out.coverage != Coverage::covered)
                    out.issues.push_back({RouteStatus::incompleteCoverage, "Require full chart coverage", {}});
                if (!out.continuousChartedDepth)
                    out.issues.push_back({RouteStatus::insufficientEvidence,
                                          "Require continuous depth areas with compatible references",
                                          {}});
                if ((r.accountForTides || r.accountForCurrents) &&
                    (!r.departure || !r.conditions || !r.vessel.cruisingSpeedKnots ||
                     *r.departure < r.conditions->from || *r.departure >= r.conditions->until ||
                     (r.accountForTides &&
                      (!r.conditions->minimumWaterLevelMeters || r.conditions->soundingDatum.empty())) ||
                     (r.accountForCurrents &&
                      (!r.conditions->eastCurrentMetersPerSecond || !r.conditions->northCurrentMetersPerSecond))))
                    out.issues.push_back({RouteStatus::missingEnvironmentalData,
                                          "Require speed and applicable environmental observations at departure",
                                          {}});
            }
            return out;
        });
}
} // namespace bbn::chart
