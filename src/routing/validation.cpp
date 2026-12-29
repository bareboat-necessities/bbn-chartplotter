#include "internal.hpp"
#include "charts/navigation_queries.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <atomic>
#include <deque>
#include <mutex>

namespace chart_api::chart {
struct Routing::History {
    std::mutex mutex;
    std::deque<std::pair<Operation, std::weak_ptr<const RoutingResult>>> entries;
};
std::shared_ptr<Routing::History> Routing::makeHistory() { return std::make_shared<History>(); }
RoutingTask Routing::track(Result<Operation> op, std::shared_ptr<RoutingResult> data) const {
    if (op) {
        std::lock_guard lock(history->mutex);
        if (history->entries.size() >= 64)
            history->entries.pop_front();
        history->entries.emplace_back(op.value(), data);
    }
    return {std::move(op), std::move(data)};
}
Result<std::shared_ptr<const RouteCandidate>> Routing::candidate(RouteId id) const {
    std::lock_guard lock(history->mutex);
    for (auto &[op, ref] : history->entries) {
        if (op.state() != OperationState::completed) continue;
        if (auto result = ref.lock(); result && result->hasValidatedRoute())
            for (const auto &item : result->candidates)
                if (item.id == id) return std::shared_ptr<const RouteCandidate>(result, &item);
    }
    return Error{ErrorCode::unavailable, "Recheck this route before activation"};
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
    RoutingRequest request;
    request.vessel = vessel;
    return validatePassage(std::move(points), std::move(request));
}
RoutingTask Routing::validatePassage(std::vector<GeoPosition> points, RoutingRequest request) const {
    if (request.dataPolicy == RoutingDataPolicy::acquireMissing ||
        request.dataPolicy == RoutingDataPolicy::refreshAndAcquire)
        return {Error{ErrorCode::invalidArgument, "Prepare charts before validation"}, {}};
    if (auto resolved = resolveProfile(request); !resolved)
        return {resolved.error(), {}};
    if (points.size() < 2 || request.via.size() > 32)
        return {Error{ErrorCode::invalidArgument, "Invalid passage or via count"}, {}};
    auto next = points.begin() + 1;
    for (auto stop : request.via) {
        next = std::find(next, points.end() - 1, stop);
        if (next == points.end() - 1)
            return {Error{ErrorCode::invalidArgument, "Mandatory stop missing from passage"}, {}};
        ++next;
    }
    request.start = points.front();
    request.destination = points.back();
    auto data = std::make_shared<RoutingResult>();
    auto op = engine.submit([data, &q = engine.queries(), points = std::move(points),
                             request = std::move(request)](std::stop_token stop, const auto &) mutable -> Result<void> {
        auto start = std::chrono::steady_clock::now();
        if (request.environment)
            *data = evaluateItinerary(q, request, points, stop);
        else if (auto tide = resolveTide(q, request, stop); !tide) {
            data->status = RouteStatus::missingEnvironmentalData;
            data->issues.push_back({data->status, tide.error().message, {}});
        } else
            *data = routing::validate(q, points, request.vessel, stop, &request);
        if (!data->statistics.validationPasses)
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
          p.squatAllowanceMeters, p.motionAllowanceMeters, p.depthUncertaintyMeters, p.heightUncertaintyMeters,
          p.crossTrackLimitMeters})
        if (!std::isfinite(x) || x < 0)
            return false;
    return radius(p) <= 100000;
}

double lateralAllowance(const RoutingProfile &p) {
    return p.minimumLateralClearanceMeters + p.horizontalPositionUncertaintyMeters +
           p.chartPositionUncertaintyMeters + p.crossTrackLimitMeters;
}

double radius(const RoutingProfile &p) {
    // Enclose every heading about the vessel centre, including the turn fillet.
    // Pad for the inscribed GEOS round caps and projection refinement.
    return 0.25 + 1.001 * (0.5 * std::hypot(*p.lengthMeters, *p.beamMeters) + lateralAllowance(p) +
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
bool operationalNotes(const Feature &f, bool allowBoundaryEdges = false) {
    auto flagged = [](const auto &a) {
        return a.name == "STATUS" || a.name == "status" || a.name == "INFORM" || a.name == "TXTDSC" ||
               a.name.starts_with("information") || a.name.starts_with("fixedDateRange") ||
               a.name.starts_with("periodicDateRange") || a.name == "DATEND" || a.name == "DATSTA" ||
               a.name == "PEREND" || a.name == "PERSTA";
    };
    const bool linked = std::ranges::any_of(f.associations, [allowBoundaryEdges](const Association &a) {
        return !allowBoundaryEdges || a.layer != "Edge" || !a.association.empty();
    });
    return linked || !f.supportingText.empty() || std::ranges::any_of(f.sourceAttributes, flagged) ||
           std::ranges::any_of(f.attributes, flagged);
}
const PassageAccess *confirmation(const Feature &f, const PassageConditions *water) {
    if (!water || f.id.fingerprint.empty() || f.id.sourceId.empty() || f.modeled || f.id.type.starts_with("osea:") ||
        f.chart.producer == "C-MAP (CM93 v2)" || operationalNotes(f))
        return nullptr;
    const PassageAccess *found{};
    for (auto &a : water->confirmedOpen) {
        auto &id = a.feature;
        if (id.source != f.id.source || id.member != f.id.member || id.type != f.id.type ||
            id.sourceId != f.id.sourceId || id.fingerprint != f.id.fingerprint)
            continue;
        if (found || !std::isfinite(a.availableWidthMeters) || a.availableWidthMeters <= 0 ||
            a.transitAllowance.count() < 0 || a.transitAllowance > std::chrono::hours(24))
            return nullptr;
        found = &a;
    }
    return found;
}
std::optional<double> spanWidth(const Feature &f, const PassageConditions *water) {
    if (type(f, {"SpanOpening"})) {
        auto a = confirmation(f, water);
        auto w = number(f, "horizontalClearanceOpen.horizontalClearanceValue");
        if (!w)
            w = number(f, "HORCLR");
        if (!w || !a)
            return {};
        return std::min(*w, a->availableWidthMeters);
    }
    auto w = number(f, "horizontalClearanceFixed.horizontalClearanceValue");
    if (!w)
        w = number(f, "HORCLR");
    return w;
}
} // namespace

// An earlier edition cannot fill holes left by an observed replacement.
// Never discard an adverse observation based on this ordering.
namespace {
std::optional<unsigned> versionNumber(const std::string &text) {
    unsigned v{};
    auto end = text.data() + text.size();
    auto read = std::from_chars(text.data(), end, v);
    if (read.ec != std::errc{} || read.ptr != end)
        return {};
    return v;
}
} // namespace

Generations::Generations(const Observations &data) {
    auto observe = [&](const Source &s) {
        if (s.producer.empty() || s.cell.empty())
            return;
        if (auto edition = versionNumber(s.edition)) {
            auto &current = latest[{s.producer, s.cell}];
            current = std::max(current, std::pair{*edition, versionNumber(s.update)});
        }
    };
    for (const auto &s : data.coverageSources)
        observe(s);
    for (const auto &f : data.features)
        observe(f.chart);
}

bool Generations::superseded(const Source &s) const {
    auto it = latest.find({s.producer, s.cell});
    auto edition = versionNumber(s.edition);
    if (it == latest.end() || !edition)
        return false;
    auto [next, revision] = it->second;
    auto update = versionNumber(s.update);
    return next > *edition || (next == *edition && update && revision && *revision > *update);
}

bool excludedCoverage(const Feature &f) { return number(f, "CATCOV") == 2 || number(f, "categoryOfCoverage") == 2; }
static double straightRadius(const RoutingProfile &p) {
    return .25 + 1.001 * (.5 * *p.beamMeters + lateralAllowance(p));
}
static bool fixedDeck(const Feature &f) {
    return type(f, {"BRIDGE"}) && number(f, "CATBRG") == 1 && number(f, "HORCLR") &&
           !operationalNotes(f, true) && f.chart.units == "m" && !f.chart.fingerprint.empty();
}
static bool matchesOrigin(const DepthEvidence &d, const std::optional<GaugeReference> &gauge) {
    if (!gauge)
        return !d.localOrigin && d.datum != "24";
    return d.localOrigin && gauge->origin == *d.localOrigin && !d.localOrigin->fingerprint.empty();
}

std::optional<RouteIssue> exclusion(const Feature &f, const RoutingProfile &p, const PassageConditions *water) {
    auto issue = [&](RouteStatus status, std::string reason) { return RouteIssue{status, std::move(reason), f.id}; };
    // The generic query role "prohibitedArea" also covers activities
    // such as discharge. Keep unconfirmed conditions blocking, but never
    // describe these as an entry ban. Mixed lists retain the strict rule.
    if (f.id.type == "RESARE" && f.restricted) {
        const auto restriction = number(f, "RESTRN");
        if (restriction == 16)
            return issue(conditional, "No-discharge zone. Confirm operating requirements before transit");
        if (restriction == 13)
            return issue(conditional, "No-wake zone. Confirm speed and operating conditions");
        if (restriction == 1 || restriction == 3 || restriction == 5 || restriction == 9 || restriction == 11 ||
            restriction == 18 || restriction == 20 || restriction == 23)
            return issue(conditional, "Activity prohibition requires review for planned operations");
    }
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
    if (f.restricted || type(f, {"OSPARE", "OffshoreProductionArea", "DMPGRD", "DumpingGround", "GATCON", "Gate",
                                 "PRCARE", "PrecautionaryArea", "MIPARE", "MilitaryPracticeArea"}))
        return issue(conditional, "Restriction or operation needs confirmation");
    if (type(f, {"UNSARE", "UnsurveyedArea"}) || number(f, "CATZOC").value_or(0) >= 5 ||
        number(f, "POSACC").value_or(0) > p.chartPositionUncertaintyMeters)
        return issue(insufficientEvidence, "Unsurveyed or position accuracy outside allowance");
    for (const auto &d : f.depths)
        if (d.horizontalAccuracyMeters.value_or(0.) > p.chartPositionUncertaintyMeters)
            return issue(insufficientEvidence, "Resolved position uncertainty exceeds corridor allowance");
    if (type(f, {"LOKBSN", "LockBasin"})) {
        auto a = confirmation(f, water);
        if (!p.allowLocks || !a || !a->minimumSillDepthMeters || !a->chamberLengthMeters ||
            !std::isfinite(*a->minimumSillDepthMeters) || !std::isfinite(*a->chamberLengthMeters) ||
            a->transitAllowance.count() <= 0 || !f.depths.empty())
            return issue(conditional, "Lock requires confirmed chamber, gates, depth and transit allowance");
        if (a->availableWidthMeters < 2 * radius(p) || *a->chamberLengthMeters < 2 * radius(p) ||
            number(f, "HORCLR").value_or(a->availableWidthMeters) < 2 * radius(p))
            return issue(insufficientWidth, "Lock chamber too narrow or short");
        if (*a->minimumSillDepthMeters < *p.draftMeters + p.minimumUnderKeelClearanceMeters + p.squatAllowanceMeters +
                                             p.motionAllowanceMeters + p.depthUncertaintyMeters)
            return issue(insufficientDepth, "Insufficient depth over lock sill");
    }
    if (f.overhead) {
        bool opening = type(f, {"SpanOpening"});
        auto width = spanWidth(f, water);
        if (opening && (!p.allowOpeningBridges || !width || f.depths.size() != 1 ||
                        (f.depths.front().attribute != "VERCOP" &&
                         f.depths.front().attribute != "verticalClearanceOpen.verticalClearanceValue")))
            return issue(insufficientEvidence, "Unconfirmed opening interval or span dimensions");
        if (width && *width < *p.beamMeters + 2 * lateralAllowance(p))
            return issue(insufficientWidth, "Insufficient charted width");
        for (auto &d : f.depths) {
            if (d.kind != DepthKind::verticalClearance)
                continue;
            if (water && (!water->maximumLevelAtCrossingsMeters || water->clearanceDatum != d.datum ||
                          !std::isfinite(*water->maximumLevelAtCrossingsMeters) || !matchesOrigin(d, water->clearanceGauge)))
                return issue(missingEnvironmentalData, "Unknown water level relative to crossing datum");
            auto h = metres(d);
            if (!h)
                return issue(insufficientEvidence, "Unknown crossing height or vertical reference");
            double available = *h - (water ? water->highLevel() : 0.);
            auto error = std::max({p.heightUncertaintyMeters, d.verticalAccuracyMeters.value_or(0.),
                                   number(f, "VERACC").value_or(0.)});
            auto required = *p.airDraftMeters + p.minimumOverheadClearanceMeters + p.motionAllowanceMeters + error;
            if (available < required) {
                auto problem = issue(insufficientHeight, "Insufficient overhead clearance");
                problem.availableMeters = available;
                problem.requiredMeters = required;
                problem.uncertaintyMeters = error;
                problem.datum = d.datum;
                return problem;
            }
        }
        if (opening && *width >= 2 * straightRadius(p) && f.depths.front().kind == DepthKind::verticalClearance)
            return {};
        // Only the subsequent full-deck geometry and endpoint check can qualify a fixed S-57 line.
        if (fixedDeck(f) && width && *width >= 2 * straightRadius(p) && f.depths.size() == 1 &&
            f.depths.front().attribute == "VERCLR" && metres(f.depths.front()) && !f.modeled &&
            !f.id.type.starts_with("osea:") && f.chart.producer != "C-MAP (CM93 v2)")
            return {};
        if (type(f, {"BRIDGE", "Bridge"}))
            return issue(insufficientEvidence, "Need individually located fixed span with full width and resolved height");
        bool fixed = type(f, {"SpanFixed"}) && width && *width >= 2 * straightRadius(p);
        bool safeCable = type(f, {"CBLOHD", "CableOverhead"});
        if (!f.modeled && !f.id.type.starts_with("osea:") && f.chart.producer != "C-MAP (CM93 v2)" &&
            f.depths.size() == 1 && !operationalNotes(f)) {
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
        if (d.kind == DepthKind::verticalClearance)
            return issue(insufficientEvidence, "Unclassified overhead feature");
        auto depth = metres(d);
        if (!depth) {
            if (!d.value)
                return issue(insufficientEvidence, "Missing charted depth lower bound");
            if (d.datum.empty())
                return issue(insufficientEvidence, "Unresolved sounding datum");
            if (!::chart::chartMetres(*d.value, d.units))
                return issue(insufficientEvidence, "Unsupported charted depth units");
            if (d.localOrigin)
                return issue(insufficientEvidence, "Unresolved local sounding reference " + d.datum +
                             " in " + f.chart.cell + ". Verify survey quality and local gauge relationship");
            return issue(insufficientEvidence, "Unresolved survey quality or reference for sounding datum " + d.datum);
        }
        if (water && (d.datum != water->soundingDatum || !matchesOrigin(d, water->soundingGauge)))
            return issue(missingEnvironmentalData, "Water level reference does not match depth datum");
        auto error = std::max({p.depthUncertaintyMeters, d.verticalAccuracyMeters.value_or(0.),
                               number(f, "SOUACC").value_or(0.)});
        auto required = *p.draftMeters + p.minimumUnderKeelClearanceMeters + p.squatAllowanceMeters +
                        p.motionAllowanceMeters + error;
        auto available = *depth + (water ? water->lowLevel() : 0.);
        if (available < required) {
            auto problem = issue(insufficientDepth, "Lower depth bound below requirement");
            problem.availableMeters = available;
            problem.requiredMeters = required;
            problem.uncertaintyMeters = error;
            problem.datum = d.datum;
            return problem;
        }
    }
    return {};
}

namespace {
bool official(const Source &s) {
    return s.producer == "550" && s.cell.starts_with("US") && s.cell.size() == 8 &&
           s.source == "noaa/" + s.cell + ".zip" && !s.fingerprint.empty() && versionNumber(s.edition) &&
           versionNumber(s.update) && (s.datum == "12" || s.datum == "25") && s.units == "m";
}
} // namespace

bool overviewChart(const Source &s) { return official(s) && s.scale >= 350000; }
bool detailedChart(const Source &s) { return official(s) && s.scale > 0 && s.scale <= 90000; }
bool refersToDetail(const Feature &f) {
    return f.id.type == "M_QUAL" && number(f, "CATZOC") == 6 &&
           std::ranges::any_of(f.sourceAttributes, [](const Attribute &a) {
               return a.name == "INFORM" && a.value == "Use Larger Scale ENCs";
           });
}

bool yieldsToDetail(const Feature &f, const Source &overview, const RoutingProfile &p, const PassageConditions *water) {
    if (f.barrier || f.restricted || f.overhead || number(f, "WATLEV") || number(f, "POSACC") || number(f, "SOUACC"))
        return false;
    if (refersToDetail(f))
        return true;
    if (f.id.type != "DEPARE" || f.depths.size() != 1 || operationalNotes(f, true))
        return false;
    const auto &d = f.depths.front();
    return d.kind == DepthKind::area && d.datum == overview.datum && d.units == "m" && metres(d) == 0 &&
           d.upperValue && std::isfinite(*d.upperValue) && !d.verticalAccuracyMeters && !d.horizontalAccuracyMeters &&
           *d.upperValue + (water ? water->lowLevel() : 0.) >
               *p.draftMeters + p.minimumUnderKeelClearanceMeters + p.squatAllowanceMeters +
                   p.motionAllowanceMeters + p.depthUncertaintyMeters;
}

// An explicit NOAA survey referral can transfer responsibility for area depth
// and survey quality only. Require one detailed chart to prove each of the
// three masks over the *entire* requested corridor, before simplification.
std::vector<OverviewReplacement> selectDetail(Observations &data, std::span<const GeoPosition> path, double width,
                                              const RoutingProfile &p, const PassageConditions *water,
                                              std::stop_token stop) {
    std::vector<OverviewReplacement> decisions;
    if (!data.complete || data.coverageSources.size() < 2 || (water && (!water->minimumWaterLevelMeters || water->soundingGauge)))
        return decisions;
    const auto belongs = [](const Feature &f, const Source &s) {
        return !f.modeled && f.id.source == s.source && f.id.member == s.member && f.id.fingerprint == s.fingerprint;
    };
    if (std::ranges::none_of(data.features, refersToDetail))
        return decisions;
    ::chart::NavigationQuery corridor;
    corridor.kind = ::chart::NavigationQueryKind::corridor;
    corridor.radiusMetres = width;
    for (auto point : path)
        corridor.points.push_back({point.longitude, point.latitude});
    const auto covers = [&](const ::chart::CorridorEvidence &cell) {
        return ::chart::coversCorridor(corridor, std::span(&cell, 1), true, stop);
    };
    auto mask = [&](const Source &s, bool overview) {
        ::chart::CorridorEvidence cell;
        std::vector<std::span<const std::uint8_t>> depths;
        for (const auto &f : data.features) {
            if (stop.stop_requested())
                return false;
            if (!belongs(f, s))
                continue;
            if (f.id.type == "M_COVR") {
                if (number(f, "CATCOV") == 1)
                    cell.coverage.push_back(f.geometryWkb);
                else
                    cell.exclusions.push_back(f.geometryWkb);
            } else if (f.id.type == "M_QUAL") {
                auto z = number(f, "CATZOC");
                if (overview ? !refersToDetail(f) : !(z == 1 || z == 2 || z == 3))
                    return false;
                cell.depths.push_back(f.geometryWkb);
            } else if (!overview && f.id.type == "DEPARE" && f.depths.size() == 1 && !exclusion(f, p, water)) {
                const auto &d = f.depths.front();
                if (d.kind == DepthKind::area && d.datum == s.datum && d.units == "m" && metres(d) && d.upperValue &&
                    *d.upperValue >= *d.value)
                    depths.push_back(f.geometryWkb);
            }
        }
        if (!covers(cell))
            return false;
        if (overview)
            return true;
        cell.depths = std::move(depths);
        return covers(cell);
    };
    const Generations generations(data);
    for (const auto &overview : data.coverageSources) {
        if (!overviewChart(overview) || generations.superseded(overview) || !mask(overview, true))
            continue;
        for (const auto &detail : data.coverageSources) {
            if (!detailedChart(detail) || detail.cell == overview.cell || detail.datum != overview.datum ||
                generations.superseded(detail) || !mask(detail, false))
                continue;
            OverviewReplacement decision{detail, {}};
            std::erase_if(data.features, [&](const Feature &f) {
                if (!belongs(f, overview) || !yieldsToDetail(f, overview, p, water))
                    return false;
                decision.features.push_back(f.id);
                return true;
            });
            if (!decision.features.empty())
                decisions.push_back(std::move(decision));
            break;
        }
    }
    return decisions;
}

// Straight translation sweeps a rectangle. Extend its axis at the route ends,
// and enclose the rotating rectangle at each tangent in the arc's round caps.
// During rotation, every corner is within half a diagonal of the centre.
// A chord additionally needs the arc sagitta. Never sample hazards at poses.
struct Sweep {
    std::vector<size_t> owners;
    bool build(::chart::NavigationQuery &query, RouteCandidate &route) {
        auto &p = route.vessel;
        const double r = p.minimumTurningRadiusMeters;
        const double length = *p.lengthMeters;
        const double uncertainty = lateralAllowance(p);
        const double side = straightRadius(p);
        const double turn = .25 + 1.001 * (.5 * std::hypot(length, *p.beamMeters) + uncertainty);
        auto path = query.points;
        auto direct = ::chart::geodesicDirect;
        auto inverse = ::chart::geodesicInverse;
        const auto start = inverse(path[0], path[1]);
        query.points = {direct(path[0], start.initialBearingDegrees + 180, length / 2)};
        query.radiusMetres = side;
        auto append = [&](GeoPoint pt, double width, size_t leg) {
            query.points.push_back(pt);
            query.segmentRadii.push_back(width);
            owners.push_back(leg);
        };
        for (size_t i = 1; i < path.size(); ++i) {
            auto leg = inverse(path[i-1], path[i]);
            if (i+1 == path.size()) {
                append(direct(path[i], leg.finalBearingDegrees, length / 2), side, i-1);
                break;
            }
            auto next = inverse(path[i], path[i+1]);
            const double angle = std::remainder(next.initialBearingDegrees - leg.finalBearingDegrees, 360.);
            const double sign = angle < 0 ? -1. : 1.;
            const double tangent = r * std::tan(std::abs(angle) * std::numbers::pi / 360);
            // Beyond this local projection bound use the original wide corridor.
            if (r > 1000 || tangent > 1000 || length > 500)
                return false;
            auto entry = direct(path[i], leg.finalBearingDegrees + 180, tangent);
            auto exit = direct(path[i], next.initialBearingDegrees, tangent);
            append(entry, side, i-1);
            if (r == 0 || tangent < .01) {
                append(exit, turn + tangent, i-1);
                continue;
            }
            auto centre = direct(entry, inverse(entry, path[i]).initialBearingDegrees + sign * 90, r);
            auto radial = inverse(centre, entry).initialBearingDegrees;
            int count = std::max(1, int(std::ceil(std::abs(angle) / 10)));
            double sagitta = r * (1 - std::cos(angle * std::numbers::pi / (360 * count)));
            for (int k = 1; k <= count; ++k) {
                auto point = k == count ? exit : direct(centre, radial + angle * k / count, r);
                append(point, turn + 1.001 * sagitta, 2*k <= count ? i-1 : i);
            }
        }
        if (!::chart::fitsCorridorBudget(query.points))
            return false;
        for (auto pt : query.points)
            route.sweepAxis.push_back({pt.latitude, pt.longitude});
        route.sweepRadiiMeters = query.segmentRadii;
        route.corridorRadiusMeters = side;
        return true;
    }
};

static const char *gaugeRequirement(const PassageConditions &water, bool tides,
                                    const ::chart::NavigationQuery &corridor) {
    if (!water.soundingGauge && !water.clearanceGauge)
        return nullptr;
    if (!tides || water.station || !water.minimumWaterLevelMeters || !std::isfinite(water.lowLevel()) ||
        (water.clearanceGauge && (!water.maximumLevelAtCrossingsMeters ||
            !std::isfinite(water.highLevel()) || water.clearanceDatum.empty())))
        return "Provide independent gauge bounds and chart references";
    for (const auto *gauge : {&water.soundingGauge, &water.clearanceGauge}) {
        if (!*gauge)
            continue;
        auto &site = **gauge;
        if (site.authority.empty() || site.gauge.empty() || site.origin.fingerprint.empty() ||
            !std::isfinite(site.offsetMeters) || !(site.uncertaintyMeters > 0 && std::isfinite(site.uncertaintyMeters)) ||
            !(site.radiusMeters > 0 && site.radiusMeters <= 50000 &&
              std::abs(site.centre.latitude) <= 90 && std::abs(site.centre.longitude) <= 180))
            return "Unverified gauge transformation";
        GeoPoint centre{site.centre.longitude, site.centre.latitude};
        for (size_t i = 1; i < corridor.points.size(); ++i) {
            auto a = corridor.points[i-1], b = corridor.points[i];
            auto bound = (::chart::geodesicInverse(centre, a).distanceMetres +
                          ::chart::geodesicInverse(centre, b).distanceMetres +
                          ::chart::geodesicInverse(a, b).distanceMetres) * .5;
            if (!(bound + corridor.radiusMetres <= site.radiusMeters))
                return "Outside confirmed gauge reach";
        }
    }
    return nullptr;
}

RoutingResult validate(Queries &queries, const std::vector<GeoPosition> &points, const RoutingProfile &p,
                       std::stop_token stop, const RoutingRequest *request, bool endpoint,
                       const StorageOptions *cache, bool allHeadings) {
    RoutingResult result;
    auto fail = [&](RouteStatus status, std::string message) {
        result.status = status;
        result.issues.push_back({status, std::move(message), {}});
        return std::move(result);
    };
    if ((p.requireTides && (!request || !request->accountForTides)) ||
        (p.requireCurrents && (!request || !request->accountForCurrents)))
        return fail(missingEnvironmentalData, "Vessel requires environmental inputs");
    if (!valid(p))
        return fail(insufficientEvidence, "Supply vessel dimensions and nonnegative margins");
    if (points.size() < 2 || points.size() > 2048)
        return fail(failed, "Expected 2 to 2048 route points");
    ::chart::NavigationQuery corridor;
    corridor.kind = ::chart::NavigationQueryKind::corridor;
    corridor.radiusMetres = endpoint ? straightRadius(p) : radius(p);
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
        route.intent = *request;
        // Tide bounds are derived output. Re-resolve the station for every replay.
        if (route.intent.conditions && route.intent.conditions->station) {
            route.intent.conditions->minimumWaterLevelMeters.reset();
            route.intent.conditions->maximumLevelAtCrossingsMeters.reset();
        }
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
    if (conditions && !conditions->confirmedOpen.empty() && (!tides || conditions->confirmedOpen.size() > 256))
        return fail(missingEnvironmentalData,
                    "Confirmed passages require bounded water levels and at most 256 openings");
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
        if (auto issue = gaugeRequirement(*conditions, tides, corridor))
            return fail(missingEnvironmentalData, issue);
        if (conditions->station) {
            const auto &site = *conditions->station;
            // Every point of a geodesic leg lies within this triangle-inequality bound.
            GeoPoint origin{site.position.longitude, site.position.latitude};
            auto prev = ::chart::geodesicInverse(origin, corridor.points.front()).distanceMetres;
            for (size_t i = 1; i < corridor.points.size(); ++i) {
                auto here = ::chart::geodesicInverse(origin, corridor.points[i]).distanceMetres;
                auto distance = ::chart::geodesicInverse(corridor.points[i - 1], corridor.points[i]).distanceMetres;
                if (!((prev + here + distance) * .5 + corridor.radiusMetres <= site.radiusMeters))
                    return fail(missingEnvironmentalData, "Passage exceeds confirmed station applicability");
                prev = here;
            }
        }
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
            auto knots = *p.cruisingSpeedKnots;
            if ((tides || currents) && conditions->speedThroughWaterKnots) {
                auto local = *conditions->speedThroughWaterKnots;
                if (!(local > 0 && local <= knots))
                    return fail(missingEnvironmentalData, "Invalid operating speed for segment");
                knots = local;
            }
            double speed = knots * 1852 / 3600;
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
    Sweep sweep;
    // Constant-current tracks can require a crab angle. Without heading
    // bounds retain the all-heading envelope.
    bool swept = !endpoint && !currents && !allHeadings;
    if (swept) {
        auto shape = corridor;
        swept = sweep.build(shape, route);
        if (swept)
            corridor = std::move(shape);
    }
    auto &axis = swept ? route.sweepAxis : points;
    auto survey = queries.routingEvidence(axis, corridor.radiusMetres, stop,
                                          request ? request->dataPolicy : RoutingDataPolicy::allAvailable,
                                          corridor.segmentRadii);
    if (!survey)
        return fail(survey.error().code == ErrorCode::resourceLimit ? searchLimitReached : failed,
                    survey.error().message);
    auto &data = survey.value();
    const Generations generations(data);
    route.overviewReplacements = selectDetail(data, axis, swept ? *std::ranges::max_element(corridor.segmentRadii)
                                                                : corridor.radiusMetres, p, water, stop);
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
        auto matched = ::chart::corridorLegs(corridor, f.geometryWkb, stop);
        if (swept) {
            for (auto &i : matched)
                i = sweep.owners.at(i);
            matched.erase(std::unique(matched.begin(), matched.end()), matched.end());
        }
        return matched;
    };
    std::vector<std::chrono::seconds> delays(route.legs.size());
    std::string datum;
    std::optional<LocalDatumOrigin> localOrigin;
    for (auto &f : data.features) {
        if (auto problem = exclusion(f, p, water)) {
            problem->chart = f.chart;
            if (problem->datum.empty() && f.depths.size() == 1)
                problem->datum = f.depths.front().datum;
            if (endpoint)
                problem->position = points.front();
            else if (auto affected = legs(f); !affected.empty()) {
                problem->leg = affected.front();
                // Locate the first conflict on the same metric capsule that
                // failed the check. This is a station on the vessel path, not
                // a claimed survey position of the feature. Bound this extra
                // work to the first diagnostic, outside graph expansion.
                if (result.issues.empty() && !cache && !stop.stop_requested()) {
                    auto matches = ::chart::corridorLegs(corridor, f.geometryWkb, stop);
                    if (!matches.empty()) {
                        auto i = matches.front();
                        auto a = corridor.points[i], b = corridor.points[i + 1];
                        auto axis = ::chart::geodesicInverse(a, b);
                        ::chart::NavigationQuery prefix;
                        prefix.kind = ::chart::NavigationQueryKind::corridor;
                        prefix.radiusMetres = corridor.segmentRadii.empty() ? corridor.radiusMetres
                                                                           : corridor.segmentRadii.at(i);
                        double lo = 0, hi = axis.distanceMetres;
                        for (int n = 0; n < 20 && hi - lo > 1 && !stop.stop_requested(); ++n) {
                            double mid = (lo + hi) / 2;
                            prefix.points = {a, ::chart::geodesicDirect(a, axis.initialBearingDegrees, mid)};
                            if (::chart::corridorLegs(prefix, f.geometryWkb, stop).empty())
                                lo = mid;
                            else
                                hi = mid;
                        }
                        auto at = ::chart::geodesicDirect(a, axis.initialBearingDegrees, hi);
                        problem->position = GeoPosition{at.latitude, at.longitude};
                    }
                }
            }
            result.issues.push_back(std::move(*problem));
            continue;
        }
        if ((f.overhead || type(f, {"LOKBSN", "LockBasin"})) && generations.superseded(f.chart))
            return fail(insufficientEvidence, "Superseded passage needs verification against the current chart");
        bool opening = type(f, {"SpanOpening"});
        bool lock = type(f, {"LOKBSN", "LockBasin"});
        if (!endpoint && (opening || lock)) {
            const auto *access = confirmation(f, water);
            auto affected = legs(f);
            if (!access || affected.empty() || (opening && !f.overhead))
                return fail(insufficientEvidence, "Unresolved scheduled passage");
            // Charge each affected leg to avoid undercounting repeated transits.
            for (auto i : affected) {
                delays[i] += access->transitAllowance;
                if (lock)
                    route.legs[i].operatingPassages.push_back(f.id);
                if (lock) {
                    auto &leg = route.legs[i];
                    lower(leg.minimumPassageWidthMeters, access->availableWidthMeters);
                    lower(leg.minimumAvailableDepthMeters, *access->minimumSillDepthMeters);
                    lower(leg.minimumUnderKeelClearanceMeters, *access->minimumSillDepthMeters - *p.draftMeters -
                                                                   p.squatAllowanceMeters - p.motionAllowanceMeters);
                }
            }
            if (lock) {
                lower(route.minimumWaterDepthMeters, *access->minimumSillDepthMeters);
                route.locks.push_back(*access);
            }
        }
        if (f.overhead) {
            auto width = spanWidth(f, water);
            if ((fixedDeck(f) || type(f, {"SpanFixed", "SpanOpening"})) &&
                (!width || !::chart::clearsSpanEnds(corridor, f.geometryWkb, *width, stop))) {
                result.issues.push_back({insufficientWidth, "Unconfirmed usable span or pier proximity", f.id});
                continue;
            }
            const auto &d = f.depths.front();
            double available = *metres(d) - (water ? water->highLevel() : 0.);
            route.crossings.push_back({f.id, available, width, d.datum, opening});
            double clearance = available - *p.airDraftMeters - p.motionAllowanceMeters;
            for (auto i : legs(f)) {
                route.legs[i].operatingPassages.push_back(f.id);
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
            if (generations.superseded(f.chart))
                continue;
            if (excludedCoverage(f))
                area.exclusions.push_back(f.geometryWkb);
            else
                area.coverage.push_back(f.geometryWkb);
        }
        for (auto &d : f.depths)
            if (d.kind == DepthKind::sounding || d.kind == DepthKind::contour ||
                (d.kind == DepthKind::area && type(f, {"DEPARE", "DepthArea", "DRGARE", "DredgedArea"}))) {
                if (!datum.empty() && (datum != d.datum || localOrigin != d.localOrigin))
                    return fail(insufficientEvidence, "Incompatible depth references");
                datum = d.datum;
                localOrigin = d.localOrigin;
                auto depth = metres(d);
                if (!depth)
                    return fail(insufficientEvidence, "Unknown lower depth bound");
                double charted = *depth;
                if (water)
                    *depth += water->lowLevel();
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
                if (d.kind == DepthKind::area)
                    area.depths.push_back(f.geometryWkb);
                if (!route.minimumWaterDepthMeters || *depth < *route.minimumWaterDepthMeters)
                    route.minimumWaterDepthMeters = *depth;
            }
    }
    // An endpoint may carry operational warnings as well as a coverage
    // gap. Keep both so a warning cannot make an unsurveyed cap eligible
    // for a regional sketch. Preserve the original diagnostic order.
    if (result.issues.empty() || (endpoint && request && regionalRequest(*request))) {
        if (!data.complete)
            result.issues.push_back({insufficientEvidence, "Incomplete chart query or metadata", {}});
        else if (!::chart::coversCorridor(corridor, areas, false, stop))
            result.issues.push_back({incompleteCoverage, "Missing continuous chart coverage", {}});
        else {
            result.gaps.clear();
            if (!::chart::coversCorridor(corridor, areas, true, stop))
                result.issues.push_back({insufficientEvidence, "No continuous qualifying depth coverage", {}});
        }
    }
    if (!result.issues.empty()) {
        result.status = result.issues.front().status;
        return result;
    }
    route.minimumUnderKeelClearanceMeters =
        *route.minimumWaterDepthMeters - *p.draftMeters - p.squatAllowanceMeters - p.motionAllowanceMeters;
    for (auto &leg : route.legs) {
        if (!leg.minimumAvailableDepthMeters)
            return fail(insufficientEvidence, "Incomplete leg depth report");
        leg.coverage = Coverage::covered;
    }
    std::chrono::seconds totalDelay{};
    for (size_t i = 0; i < delays.size(); ++i) {
        if (delays[i] > std::chrono::hours(24 * 366) - totalDelay)
            return fail(searchLimitReached, "Passage delay limit exceeded");
        route.legs[i].transitAllowance = delays[i];
        totalDelay += delays[i];
        if (!totalDelay.count())
            continue;
        auto &eta = route.legs[i].estimatedArrival;
        if (!eta || *eta > UtcTime::max() - totalDelay || *eta + totalDelay > conditions->until)
            return fail(missingEnvironmentalData, "Transit allowance exceeds confirmed opening interval");
        *eta += totalDelay;
        route.estimatedArrival = *eta;
    }
    if (route.duration)
        *route.duration += totalDelay;
    // Keep every predicate above on original WKB. Only after acceptance
    // may preparation replace the working copy with simplified outlines.
    if (cache && !stop.stop_requested())
        (void)prepareGeometry(data, *cache, stop);
    route.revision = data.revision;
    route.sources = result.sources;
    if (route.assumptions && route.duration) {
        auto bound = *route.duration + request->arrivalUncertainty;
        if (*request->departure > UtcTime::max() - bound ||
            *request->departure + bound > route.assumptions->until)
            return fail(missingEnvironmentalData, "Arrival uncertainty exceeds forecast coverage");
        route.departureWindow = DepartureWindow{route.assumptions->from, route.assumptions->until - bound};
    }
    result.candidates.push_back(std::move(route));
    result.status = validatedCandidate;
    return result;
}
} // namespace routing
} // namespace chart_api::chart

namespace chart_api::chart {
Result<QueryTask<RouteSurvey>> Routing::coverage(RoutingRequest r) const { return survey(std::move(r), false); }
Result<QueryTask<RouteSurvey>> Routing::requiredData(RoutingRequest r) const { return survey(std::move(r), true); }
Result<QueryTask<RouteSurvey>> Routing::survey(RoutingRequest r, bool evaluate) const {
    if (auto resolved = resolveProfile(r); !resolved)
        return resolved.error();
    if (auto checked = estimate(r); !checked)
        return checked.error();
    return engine.queries().async<RouteSurvey>(
        [r = std::move(r), evaluate](const Queries &queries, std::stop_token stop) mutable -> Result<RouteSurvey> {
            if (evaluate)
                if (auto tide = resolveTide(queries, r, stop); !tide)
                    return tide.error();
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
            const routing::Generations generations(data);
            out.overviewReplacements =
                routing::selectDetail(data, points, corridor.radiusMetres, r.vessel,
                                      r.accountForTides && r.conditions ? &*r.conditions : nullptr, stop);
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
                    if (generations.superseded(f.chart))
                        continue;
                    if (routing::excludedCoverage(f))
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
                    auto water = r.accountForTides && r.conditions && r.conditions->minimumWaterLevelMeters
                                     ? &*r.conditions : nullptr;
                    if (auto issue = routing::exclusion(f, r.vessel, water))
                        out.issues.push_back(std::move(*issue));
                    else if (routing::fixedDeck(f) || routing::type(f, {"SpanFixed", "SpanOpening"})) {
                        auto width = routing::spanWidth(f, water);
                        if (!width || !::chart::clearsSpanEnds(corridor, f.geometryWkb, *width, stop))
                            out.issues.push_back({RouteStatus::insufficientWidth,
                                                  "Unconfirmed usable span or pier proximity", f.id});
                    }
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
                if (r.conditions) {
                    if (auto issue = routing::gaugeRequirement(*r.conditions, r.accountForTides, corridor))
                        out.issues.push_back({RouteStatus::missingEnvironmentalData, issue, {}});
                }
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
} // namespace chart_api::chart
