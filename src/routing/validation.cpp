#include "internal.hpp"
#include "charts/navigation_queries.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>

namespace bbn::chart {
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
        *data = routing::validate(q, points, vessel, stop);
        if (stop.stop_requested())
            return Error{ErrorCode::cancelled, "Validation cancelled"};
        return {};
    });
    return {std::move(op), data};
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

std::optional<RouteIssue> exclusion(const Feature &f, const RoutingProfile &p) {
    auto issue = [&](RouteStatus status, std::string reason) { return RouteIssue{status, std::move(reason), f.id}; };
    if (f.barrier || type(f, {"COALNE", "Coastline", "PYLONS", "PylonBridgeSupport", "DAMCON", "Dam", "SLCONS",
                              "ShorelineConstruction", "PONTON", "Pontoon", "HULKES", "Hulk", "CONVYR", "Conveyor",
                              "DRYDOC", "DryDock"}))
        return issue(prohibitedPassage, "Land, obstruction or prohibited passage");
    if (f.restricted || type(f, {"GATCON", "Gate", "LOKBSN", "LockBasin", "PRCARE", "PrecautionaryArea", "MIPARE",
                                 "MilitaryPracticeArea"}))
        return issue(conditional, "Restriction or operation needs confirmation");
    if (type(f, {"UNSARE", "UnsurveyedArea"}) || number(f, "CATZOC").value_or(0) >= 5 ||
        number(f, "POSACC").value_or(0) > p.chartPositionUncertaintyMeters)
        return issue(insufficientEvidence, "Unsurveyed or position accuracy outside allowance");
    for (const auto &d : f.depths)
        if (d.horizontalAccuracyMeters.value_or(0.) > p.chartPositionUncertaintyMeters)
            return issue(insufficientEvidence, "Resolved position uncertainty exceeds corridor allowance");
    if (f.overhead) {
        if (auto width = number(f, "HORCLR");
            width &&
            *width < *p.beamMeters + 2 * (p.minimumLateralClearanceMeters + p.horizontalPositionUncertaintyMeters +
                                          p.chartPositionUncertaintyMeters))
            return issue(insufficientWidth, "Insufficient charted width");
        for (auto &d : f.depths)
            if (d.kind == DepthKind::verticalClearance && d.attribute != "VERCOP")
                if (auto h = metres(d); h && *h < *p.airDraftMeters + p.minimumOverheadClearanceMeters +
                                                      p.motionAllowanceMeters + p.heightUncertaintyMeters)
                    return issue(insufficientHeight, "Insufficient overhead clearance");
        return issue(insufficientEvidence, "Unverified crossing span, reference level or operating status");
    }
    for (auto &d : f.depths) {
        if (d.kind == DepthKind::modeled || d.kind == DepthKind::interpolated)
            continue;
        auto depth = metres(d);
        if (!depth)
            return issue(insufficientEvidence, "Unresolved depth, survey quality, units or datum");
        if (*depth < *p.draftMeters + p.minimumUnderKeelClearanceMeters + p.squatAllowanceMeters +
                         p.motionAllowanceMeters + std::max({p.depthUncertaintyMeters, d.verticalAccuracyMeters.value_or(0.), number(f, "SOUACC").value_or(0.)}))
            return issue(insufficientDepth, "Lower depth bound below requirement");
    }
    return {};
}

RoutingResult validate(Queries &queries, const std::vector<GeoPosition> &points, const RoutingProfile &p,
                       std::stop_token stop) {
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
    route.waypoints = points;
    route.corridorRadiusMeters = corridor.radiusMetres;
    double consumed{};
    for (size_t i = 1; i < points.size(); ++i) {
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
        route.legs.push_back({points[i - 1], points[i], leg.distanceMetres / 1852., leg.initialBearingDegrees});
    }
    auto survey = queries.routingEvidence(points, corridor.radiusMetres, stop);
    if (!survey)
        return fail(survey.error().code == ErrorCode::resourceLimit ? searchLimitReached : failed,
                    survey.error().message);
    auto &data = survey.value();
    result.sources = std::move(data.coverageSources);
    result.gaps = std::move(data.gaps);
    std::vector<::chart::CorridorEvidence> areas(result.sources.size());
    std::string datum;
    std::optional<LocalDatumOrigin> localOrigin;
    for (auto &f : data.features) {
        if (auto problem = exclusion(f, p)) {
            result.issues.push_back(std::move(*problem));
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
    result.candidates.push_back(std::move(route));
    result.status = validatedCandidate;
    return result;
}
} // namespace routing
} // namespace bbn::chart
