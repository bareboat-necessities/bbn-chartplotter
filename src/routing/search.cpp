#include "internal.hpp"
#include <bbn/chart/coordinates.hpp>
#include <bbn/chart/radius.hpp>
#include <ogr_geometry.h>
#include <ogr_api.h>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <queue>
#include <set>
#include <array>
#include <map>

namespace bbn::chart::routing {
namespace {
using Shape = std::unique_ptr<OGRGeometry>;
using Path = std::vector<GeoPosition>;
struct XY {
    double x, y;
    double distance(XY b) const { return std::hypot(x - b.x, y - b.y); }
};
struct Projection : OGRDefaultGeometryVisitor {
    GeoPoint centre;
    using OGRDefaultGeometryVisitor::visit;
    XY project(GeoPoint p) const {
        auto leg = ::chart::geodesicInverse(centre, p);
        double a = leg.initialBearingDegrees * std::numbers::pi / 180;
        return {leg.distanceMetres * std::sin(a), leg.distanceMetres * std::cos(a)};
    }
    GeoPosition inverse(XY p) const {
        auto g = ::chart::geodesicDirect(centre, std::atan2(p.x, p.y) * 180 / std::numbers::pi, std::hypot(p.x, p.y));
        return {g.latitude, g.longitude};
    }
    void visit(OGRPoint *p) override {
        auto xy = project({p->getX(), p->getY()});
        p->setX(xy.x);
        p->setY(xy.y);
    }
};
struct Vertices : OGRDefaultGeometryVisitor {
    std::vector<XY> points;
    using OGRDefaultGeometryVisitor::visit;
    void visit(OGRPoint *p) override {
        if (points.size() <= 2048)
            points.push_back({p->getX(), p->getY()});
    }
};
struct Graph {
    Projection projection;
    Shape water, channels, banks;
    Vertices vertices;
    std::unique_ptr<std::remove_pointer_t<OGRPreparedGeometryH>, decltype(&OGRDestroyPreparedGeometry)> prepared{
        nullptr, OGRDestroyPreparedGeometry};
    std::set<std::pair<size_t, size_t>> used;
    std::vector<std::vector<signed char>> visible;
    size_t tests{};

    bool build(const Observations &data, GeoPosition start, GeoPosition end, const RoutingProfile &p,
               const PassageConditions *levels, double reach, RoutingMode mode, std::stop_token stop) {
        GeoPoint a{start.longitude, start.latitude}, b{end.longitude, end.latitude};
        auto leg = ::chart::geodesicInverse(a, b);
        projection.centre = ::chart::geodesicDirect(a, leg.initialBearingDegrees, leg.distanceMetres / 2);
        auto &nodes = vertices.points;
        nodes = {projection.project(a), projection.project(b)};
        OGRLineString axis;
        for (auto pt : nodes)
            axis.addPoint(pt.x, pt.y);
        Shape window(axis.Buffer(reach, 8));
        if (!window)
            return false;
        OGRGeometryCollection areas, barriers, fairways;
        struct Cell {
            OGRGeometryCollection depth, coverage, gaps;
        };
        std::map<std::tuple<std::string, std::string, std::string>, Cell> cells;
        const Generations generations(data);
        for (auto &f : data.features) {
            if (stop.stop_requested())
                return false;
            bool blocked = exclusion(f, p, levels).has_value();
            bool depth = !f.modeled && !f.id.type.starts_with("osea:") && f.chart.producer != "C-MAP (CM93 v2)" &&
                         std::ranges::any_of(f.depths, [](auto &d) { return d.kind == DepthKind::area; });
            bool channel =
                mode == RoutingMode::preferredChannels && (f.objectClass == "FAIRWY" || f.id.type == "Fairway" ||
                                                           f.id.type == "FAIRWY" || f.objectClass == "Fairway");
            bool coverage = f.id.type == "DataCoverage" || f.objectClass == "M_COVR" || f.id.type == "M_COVR" ||
                            f.objectClass == "DataCoverage";
            if (!blocked && !depth && !channel && !coverage)
                continue;
            OGRGeometry *raw{};
            if (OGRGeometryFactory::createFromWkb(f.geometryWkb.data(), nullptr, &raw, f.geometryWkb.size(),
                                                  wkbVariantIso) != OGRERR_NONE)
                return false;
            Shape shape(raw);
            shape->flattenTo2D();
            shape->accept(&projection);
            Shape local(shape->Intersection(window.get()));
            if (!local)
                return false;
            if (channel && !blocked && !depth) {
                if (!local->IsEmpty() && local->getDimension() == 2 && fairways.addGeometry(local.get()) != OGRERR_NONE)
                    return false;
                continue;
            }
            if (local->IsEmpty())
                continue;
            if (blocked) {
                if (barriers.addGeometry(local.get()) != OGRERR_NONE)
                    return false;
                continue;
            }
            if (coverage && generations.superseded(f.chart))
                continue;
            auto &cell = cells[{f.id.source, f.id.member, f.id.fingerprint}];
            auto &shapes = depth ? cell.depth : excludedCoverage(f) ? cell.gaps : cell.coverage;
            if (shapes.addGeometry(local.get()) != OGRERR_NONE)
                return false;
        }
        for (auto &[id, cell] : cells) {
            if (stop.stop_requested())
                return false;
            if (cell.depth.IsEmpty() || cell.coverage.IsEmpty())
                continue;
            Shape mask(cell.coverage.UnaryUnion()), depths(cell.depth.UnaryUnion());
            if (!mask || !depths)
                return false;
            if (!cell.gaps.IsEmpty()) {
                Shape gaps(cell.gaps.UnaryUnion());
                if (!gaps)
                    return false;
                mask.reset(mask->Difference(gaps.get()));
                if (!mask)
                    return false;
            }
            Shape supported(depths->Intersection(mask.get()));
            if (!supported || areas.addGeometry(supported.get()) != OGRERR_NONE)
                return false;
        }
        if (areas.IsEmpty())
            return false;
        Shape region(areas.UnaryUnion());
        if (!region)
            return false;
        auto margin = radius(p) + std::max(1., radius(p) * .05);
        water.reset(region->Buffer(-margin, 8));
        if (!water)
            return false;
        if (!barriers.IsEmpty()) {
            Shape forbidden(barriers.Buffer(margin, 8));
            if (!forbidden)
                return false;
            water.reset(water->Difference(forbidden.get()));
        }
        if (!water || water->IsEmpty())
            return false;
        prepared.reset(OGRCreatePreparedGeometry(OGRGeometry::ToHandle(water.get())));
        if (!prepared)
            return false;
        // Generate waypoints slightly inside the permitted region so visibility tests
        // never depend on boundary equality. Final validation uses original WKB.
        Shape inside(water->Buffer(-0.5, 4));
        if (!inside)
            return false;
        Shape reduced(inside->SimplifyPreserveTopology(std::max(.25, margin * .01)));
        if (!reduced)
            return false;
        reduced->accept(&vertices);
        if (!fairways.IsEmpty()) {
            channels.reset(fairways.UnaryUnion());
            if (!channels)
                return false;
            Shape usable(channels->Intersection(inside.get()));
            if (usable) {
                Shape guide(usable->SimplifyPreserveTopology(std::max(1., margin)));
                if (guide)
                    guide->accept(&vertices);
            }
        }
        if (mode == RoutingMode::greatestClearance) {
            banks.reset(water->Boundary());
            if (!banks)
                return false;
            Shape wider(water->Buffer(-std::max(5., margin), 3));
            if (wider)
                wider->accept(&vertices);
        }
        if (nodes.size() > 2048)
            return false;
        visible.assign(nodes.size(), std::vector<signed char>(nodes.size(), -1));
        return true;
    }

    Path search(GeoPosition a, GeoPosition b, const RoutingRequest &request, std::stop_token stop) {
        auto mode = request.mode;
        const auto &nodes = vertices.points;
        using Item = std::pair<double, size_t>;
        std::priority_queue<Item, std::vector<Item>, std::greater<Item>> queue;
        std::vector<double> cost(nodes.size(), std::numeric_limits<double>::infinity());
        std::vector<size_t> prev(nodes.size());
        std::vector<bool> closed(nodes.size());
        cost[0] = 0;
        queue.emplace(0, 0);
        while (!queue.empty() && !stop.stop_requested()) {
            auto u = queue.top().second;
            queue.pop();
            if (closed[u])
                continue;
            closed[u] = true;
            if (u == 1) {
                Path result{b};
                while (u) {
                    used.emplace(prev[u], u);
                    u = prev[u];
                    if (u)
                        result.push_back(projection.inverse(nodes[u]));
                }
                result.push_back(a);
                std::ranges::reverse(result);
                return result;
            }
            for (size_t v = 1; v < nodes.size(); ++v) {
                if (closed[v])
                    continue;
                double length = nodes[u].distance(nodes[v]);
                if (length < .01)
                    continue;
                auto next = cost[u] + length * (used.contains({u, v}) ? 4. : 1.) +
                            (mode == RoutingMode::fewestTurns ? 100. : 0.);
                if (next >= cost[v])
                    continue;
                OGRLineString line;
                line.addPoint(nodes[u].x, nodes[u].y);
                line.addPoint(nodes[v].x, nodes[v].y);
                if (visible[u][v] < 0) {
                    if (++tests > 250000 || stop.stop_requested())
                        return {};
                    visible[u][v] = visible[v][u] =
                        OGRPreparedGeometryContains(prepared.get(), OGRGeometry::ToHandle(&line)) == 1;
                }
                if (!visible[u][v])
                    continue;
                // All penalties are nonnegative. Distance stays an admissible lower bound.
                if (channels) {
                    Shape outside(line.Difference(channels.get()));
                    if (outside && !outside->IsEmpty())
                        next += std::max(0., OGR_G_Length(OGRGeometry::ToHandle(outside.get())));
                }
                if (banks) {
                    auto clearance = line.Distance(banks.get());
                    next += length / (1 + std::max(0., clearance) / 10.);
                }
                if (mode == RoutingMode::fastestPassage && request.accountForCurrents) {
                    double east = *request.conditions->eastCurrentMetersPerSecond,
                           north = *request.conditions->northCurrentMetersPerSecond;
                    double dx = (nodes[v].x - nodes[u].x) / length, dy = (nodes[v].y - nodes[u].y) / length;
                    double speed = *request.vessel.cruisingSpeedKnots * 1852. / 3600.;
                    double across = east * dy - north * dx;
                    if (std::abs(across) >= speed)
                        continue;
                    double sog = std::sqrt(speed * speed - across * across) + east * dx + north * dy;
                    if (!(sog > 0))
                        continue;
                    next += length * std::max(0., (speed + std::hypot(east, north)) / sog - 1);
                }
                if (next >= cost[v])
                    continue;
                cost[v] = next;
                prev[v] = u;
                queue.emplace(next + (request.algorithm == RoutingAlgorithm::astar ? nodes[v].distance(nodes[1]) : 0.),
                              v);
            }
        }
        return {};
    }
};

// Split long legs into overlapping local charts. A frontier contains up to
// three portals at each section boundary. Retain the shortest path to each
// reachable portal while releasing the previous chart and visibility graph.
Path regionalPath(Queries &q, const StorageOptions &storage, const RoutingRequest &request, double reach,
                  RoutingStatistics &stats, std::stop_token stop) {
    const auto start = request.start, destination = request.destination;
    const GeoPoint a{start.longitude, start.latitude}, b{destination.longitude, destination.latitude};
    const auto leg = ::chart::geodesicInverse(a, b);
    const auto count = static_cast<unsigned>(std::ceil(leg.distanceMetres / 18520.));
    if (count < 2 || count > 64 || radius(request.vessel) * 4 >= reach)
        return {};
    struct Prefix {
        double length;
        Path path;
    };
    std::vector<Prefix> frontier{{0., {start}}};
    GeoPosition previous = start;
    for (unsigned i = 1; i <= count; ++i) {
        if (stop.stop_requested())
            return {};
        const auto middle = ::chart::geodesicDirect(a, leg.initialBearingDegrees, leg.distanceMetres * i / count);
        GeoPosition next = i == count ? destination : GeoPosition{middle.latitude, middle.longitude};
        Path portals{next};
        if (i < count) {
            auto direction = ::chart::geodesicInverse(middle, b).initialBearingDegrees;
            for (double side : {-90., 90.}) {
                auto point = ::chart::geodesicDirect(middle, direction + side, reach * .65);
                portals.push_back({point.latitude, point.longitude});
            }
        }
        ++stats.regions;
        std::array span{previous, next};
        auto survey = q.routingEvidence(span, reach, stop, request.dataPolicy);
        if (!survey || !survey.value().complete)
            return {};
        (void)selectDetail(survey.value(), span, reach, request.vessel,
                           request.accountForTides ? &*request.conditions : nullptr, stop);
        (void)prepareGeometry(survey.value(), storage, stop);
        Graph graph;
        if (!graph.build(survey.value(), previous, next, request.vessel,
                         request.accountForTides ? &*request.conditions : nullptr, reach, request.mode, stop))
            return {};
        stats.graphVertices += graph.vertices.points.size();
        std::vector<Prefix> following;
        for (auto v : portals) {
            Prefix best{std::numeric_limits<double>::infinity(), {}};
            for (auto &partial : frontier) {
                if (stop.stop_requested())
                    return {};
                const auto u = partial.path.back();
                graph.used.clear();
                // Cached inter-obstacle edges are invariant. Only edges to
                // the two moving endpoint slots need to be invalidated.
                for (size_t j = 0; j < 2; ++j) {
                    auto point = j ? v : u;
                    graph.vertices.points[j] = graph.projection.project({point.longitude, point.latitude});
                    std::ranges::fill(graph.visible[j], -1);
                    for (auto &row : graph.visible)
                        row[j] = -1;
                }
                auto local = graph.search(u, v, request, stop);
                if (local.empty() || partial.path.size() + local.size() > 2049)
                    continue;
                double cost = partial.length;
                for (size_t k = 1; k < local.size(); ++k)
                    cost += ::chart::geodesicInverse({local[k - 1].longitude, local[k - 1].latitude},
                                                     {local[k].longitude, local[k].latitude})
                                .distanceMetres;
                if (cost >= best.length)
                    continue;
                best = partial;
                best.length = cost;
                best.path.insert(best.path.end(), local.begin() + 1, local.end());
            }
            if (!best.path.empty())
                following.push_back(std::move(best));
        }
        stats.visibilityTests += graph.tests;
        if (following.empty() || stats.visibilityTests > 1000000)
            return {};
        previous = next;
        frontier = std::move(following);
    }
    return std::move(frontier.front().path);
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
} // namespace

RoutingResult calculate(Queries &q, const StorageOptions &storage, const RoutingRequest &request, std::stop_token stop,
                        const std::function<void(double)> &progress) {
    Path points = request.via;
    points.insert(points.begin(), request.start);
    points.push_back(request.destination);
    const auto &profile = request.vessel;
    auto report = validate(q, points, profile, stop, &request, false, &storage);
    const bool optimize =
        request.mode == RoutingMode::preferredChannels || request.mode == RoutingMode::greatestClearance;
    // A missing crossing observation blocks that feature, not every path.
    const bool missingInputs = report.status == RouteStatus::missingEnvironmentalData &&
                               std::ranges::any_of(report.issues, [](const RouteIssue &i) { return !i.feature; });
    if (missingInputs || report.status == RouteStatus::failed || !valid(profile) || stop.stop_requested() ||
        (report.hasValidatedRoute() && !optimize && request.alternatives == 1))
        return report;
    // Mandatory endpoints cannot be moved by the search. A zero-length native
    // corridor produces the same metric cap as either end of a moving leg.
    unsigned passes = 1;
    if (!report.hasValidatedRoute()) {
        for (size_t i = 0; i < points.size(); ++i) {
            ++passes;
            auto cap = validate(q, {points[i], points[i]}, profile, stop, &request, true);
            if (!cap.hasValidatedRoute()) {
                auto label = i == 0 ? "Departure" : i + 1 == points.size() ? "Destination" : "Via point";
                for (auto &issue : cap.issues)
                    issue.reason = std::string(label) + ": " + issue.reason;
                cap.statistics.validationPasses = passes;
                return cap;
            }
        }
    }
    RoutingStatistics stats;
    stats.validationPasses = passes;
    if (!report.hasValidatedRoute() && request.via.empty() && request.alternatives == 1 &&
        (request.mode == RoutingMode::balanced || request.mode == RoutingMode::shortestDistance)) {
        for (double reach : {1000., 5000., 20000.}) {
            auto path = regionalPath(q, storage, request, reach, stats, stop);
            if (path.empty() || stop.stop_requested())
                continue;
            ++stats.validationPasses;
            auto result = validate(q, path, profile, stop, &request);
            if (result.hasValidatedRoute()) {
                result.statistics = stats;
                return result;
            }
        }
    }
    // Start close to isolated dangers. A larger planning window can
    // extend into unrelated areas with unresolved survey references.
    const bool localDetour = std::ranges::any_of(report.issues, [](const RouteIssue &issue) {
        if (!issue.feature)
            return false;
        const auto &type = issue.feature->type;
        return type == "WRECKS" || type == "Wreck" || type == "OBSTRN" || type == "Obstruction" ||
               type == "UWTROC" || type == "UnderwaterAwashRock";
    });
    constexpr double limits[] = {50, 250, 1000, 5000, 20000, 90000};
    for (auto reach : limits) {
        if ((!localDetour && reach < 250) || reach <= radius(profile) * 2)
            continue;
        std::vector<Graph> graphs(points.size() - 1);
        bool ready = true;
        for (size_t i = 0; i < graphs.size(); ++i) {
            if (stop.stop_requested())
                return report;
            ++stats.regions;
            auto survey = q.routingEvidence(std::span(points).subspan(i, 2), reach, stop, request.dataPolicy);
            if (survey) {
                (void)selectDetail(survey.value(), std::span(points).subspan(i, 2), reach, profile,
                                   request.accountForTides && request.conditions ? &*request.conditions : nullptr,
                                   stop);
                (void)prepareGeometry(survey.value(), storage, stop);
            }
            if (!survey ||
                !graphs[i].build(survey.value(), points[i], points[i + 1], profile,
                                 request.accountForTides && request.conditions ? &*request.conditions : nullptr, reach,
                                 request.mode, stop)) {
                ready = false;
                break;
            }
        }
        if (!ready)
            continue;
        for (unsigned attempt = 0; attempt < request.alternatives + 2 && !stop.stop_requested(); ++attempt) {
            Path path{points.front()};
            for (size_t i = 0; i < graphs.size(); ++i) {
                auto part = graphs[i].search(points[i], points[i + 1], request, stop);
                if (part.empty()) {
                    path.clear();
                    break;
                }
                path.insert(path.end(), part.begin() + 1, part.end());
            }
            if (path.empty())
                break;
            if (path == points && report.candidates.size() >= request.alternatives)
                break;
            if (path == points || std::ranges::any_of(report.candidates, [&](auto &r) { return r.waypoints == path; }))
                continue;
            ++stats.validationPasses;
            auto checked = validate(q, path, profile, stop, &request);
            if (!checked.hasValidatedRoute())
                continue;
            if (!report.hasValidatedRoute())
                report = std::move(checked);
            else if (optimize && attempt == 0 && report.candidates.front().waypoints == points) {
                report.candidates.insert(report.candidates.begin(), std::move(checked.candidates.front()));
                if (report.candidates.size() > request.alternatives)
                    report.candidates.pop_back();
            } else
                report.candidates.push_back(std::move(checked.candidates.front()));
            if (report.candidates.size() >= request.alternatives)
                break;
        }
        for (auto &g : graphs) {
            stats.graphVertices += g.vertices.points.size();
            stats.visibilityTests += g.tests;
        }
        if (report.hasValidatedRoute())
            break;
        progress(reach / 100000.);
    }
    if (!report.hasValidatedRoute()) {
        report.status = RouteStatus::searchLimitReached;
        report.issues.push_back({report.status, "No verified detour within bounded visibility search", {}});
    }
    // Report the union of the retained candidates, including alternatives
    // selected before a better channel or clearance solution was found.
    if (report.hasValidatedRoute()) {
        report.sources.clear();
        for (const auto &candidate : report.candidates)
            for (const auto &source : candidate.sources)
                if (std::ranges::none_of(report.sources, [&](const Source &other) {
                        return source.source == other.source && source.member == other.member &&
                               source.fingerprint == other.fingerprint;
                    }))
                    report.sources.push_back(source);
    }
    report.statistics = stats;
    if (request.mode == RoutingMode::fastestPassage)
        std::ranges::stable_sort(report.candidates, {}, &RouteCandidate::duration);
    else if (request.mode == RoutingMode::fewestTurns)
        std::ranges::stable_sort(report.candidates, {},
                                 [](auto &r) { return 1852 * r.distanceNauticalMiles + 100 * r.legs.size(); });
    else if (!optimize)
        std::ranges::sort(report.candidates, {}, &RouteCandidate::distanceNauticalMiles);
    return report;
}
} // namespace bbn::chart::routing

namespace bbn::chart {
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
    if (request.vessel == RoutingProfile{}) {
        auto p = effectiveProfile();
        if (!p)
            return p.error();
        request.vessel = p.value();
    }
    if (request.vessel.origin == ProfileOrigin::navigation)
        return Error{ErrorCode::invalidState, "Confirm clearance allowances with an explicit or active profile"};
    request.accountForTides |= request.vessel.requireTides;
    request.accountForCurrents |= request.vessel.requireCurrents;
    return {};
}

RoutingTask Routing::calculate(RoutingRequest request) const {
    if (auto resolved = resolveProfile(request); !resolved)
        return {resolved.error(), {}};
    auto data = std::make_shared<RoutingResult>();
    auto op = engine.submit([data, &q = engine.queries(), &storage = engine.storage(),
                             settings = engine.options().snapshot(), request = std::move(request)](
                                std::stop_token stop, const auto &progress) mutable -> Result<void> {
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
        if (auto tide = resolveTide(q, request, stop); !tide) {
            data->status = RouteStatus::missingEnvironmentalData;
            data->issues.push_back({data->status, tide.error().message, {}});
        } else
            *data = routing::calculate(q, settings.storage, request, stop, progress);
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
    if (refreshed)
        request.conditions = std::move(refreshed);
    return calculate(std::move(request));
}

RoutingTask Routing::findDepartureWindows(RoutingRequest request, std::vector<PassageConditions> intervals) const {
    if (auto resolved = resolveProfile(request); !resolved)
        return {resolved.error(), {}};
    if (intervals.empty() && request.conditions)
        intervals.push_back(*request.conditions);
    if (intervals.empty() || intervals.size() > 24 || (!request.accountForTides && !request.accountForCurrents) ||
        request.via.size() > 32 || request.dataPolicy == RoutingDataPolicy::acquireMissing ||
        request.dataPolicy == RoutingDataPolicy::refreshAndAcquire)
        return {Error{ErrorCode::invalidArgument, "Provide 1-24 environmental intervals and local chart evidence"}, {}};
    auto data = std::make_shared<RoutingResult>();
    auto op = engine.submit(
        [data, &q = engine.queries(), settings = engine.options().snapshot().storage, request = std::move(request),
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
                auto checked = routing::calculate(q, settings, request, stop, [](double) {});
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
} // namespace bbn::chart
