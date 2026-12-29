#include "internal.hpp"
#include <chart_api/chart/coordinates.hpp>
#include <chart_api/chart/radius.hpp>
#include <ogr_geometry.h>
#include <ogr_api.h>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>
#include <queue>
#include <set>
#include <array>
#include <map>

namespace chart_api::chart::routing {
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
// Length inside the other track's tolerance band is insensitive to splitting
// a straight leg. Use only for ranking, never for hazard tests.
bool equivalent(const Path &a, const Path &b, double tolerance) {
    if (a == b)
        return true;
    Projection frame;
    frame.centre = {a.front().longitude, a.front().latitude};
    auto line = [&](const Path &path) {
        OGRLineString result;
        for (auto point : path) {
            auto p = frame.project({point.longitude, point.latitude});
            result.addPoint(p.x, p.y);
        }
        return result;
    };
    auto first = line(a), second = line(b);
    auto overlaps = [&](auto &x, auto &y) {
        Shape band(y.Buffer(tolerance, 8));
        Shape unique(band ? x.Difference(band.get()) : nullptr);
        return unique && (unique->IsEmpty() || OGR_G_Length(OGRGeometry::ToHandle(unique.get())) < x.get_Length() * .05);
    };
    return overlaps(first, second) && overlaps(second, first);
}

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
    size_t tests{}, expansions{};
    Mesh mesh;
    size_t visibilityVertexBudget{2048};
    std::vector<std::vector<size_t>> adjacency;

    // Probe actual connected intervals of the eroded water mask at a
    // boundary. A narrow interval can lie between all three nominal portals.
    void addPortals(Path &portals, size_t budget) const {
        if (portals.size() < 3)
            return;
        OGRLineString cross;
        for (auto i : {1,2}) {
            auto xy = projection.project({portals[i].longitude, portals[i].latitude});
            cross.addPoint(xy.x, xy.y);
        }
        Shape intervals(water->Intersection(&cross));
        if (!intervals)
            return;
        auto collect = [&](auto &self, const OGRGeometry &part) -> void {
            if (portals.size() >= budget)
                return;
            if (wkbFlatten(part.getGeometryType()) == wkbLineString) {
                const auto *line = part.toLineString();
                if (line->get_Length() < 1)
                    return;
                OGRPoint middle;
                line->Value(line->get_Length() / 2, &middle);
                XY candidate{middle.getX(), middle.getY()};
                for (auto p : portals)
                    if (projection.project({p.longitude, p.latitude}).distance(candidate) < 1)
                        return;
                portals.push_back(projection.inverse(candidate));
            } else if (OGR_GT_IsSubClassOf(part.getGeometryType(), wkbGeometryCollection)) {
                for (auto child : *part.toGeometryCollection())
                    self(self, *child);
            }
        };
        collect(collect, *intervals);
    }

    bool sparse(std::stop_token stop) {
        // Identical edge midpoints also join independently prepared cells and
        // packs. Unknown or blocked triangles can never authorize travel.
        auto &nodes = vertices.points;
        auto samples = std::move(nodes);
        nodes.assign(samples.begin(), samples.begin() + 2);
        adjacency.resize(2);
        std::map<std::pair<double,double>,size_t> ids;
        for (const auto &triangle : mesh) {
            if (stop.stop_requested())
                return false;
            if (nodes.size() > 60000)
                break;
            std::array<size_t,3> corners{};
            for (size_t i = 0; i < 3; ++i) {
                auto p = triangle[i];
                auto [it, added] = ids.emplace(std::pair{p.longitude,p.latitude}, nodes.size());
                if (added) {
                    nodes.push_back(projection.project({p.longitude,p.latitude}));
                    adjacency.emplace_back();
                }
                corners[i] = it->second;
            }
            for (auto a : corners)
                for (auto b : corners)
                    if (a != b)
                        adjacency[a].push_back(b);
        }
        // Keep a bounded set of boundary vertices for obstructions that
        // are represented separately from the depth polygons.
        for (size_t i = 2; i < samples.size(); ++i) {
            nodes.push_back(samples[i]);
            adjacency.emplace_back();
        }
        // Unequal edge subdivisions and overlapping cells have no shared
        // midpoint. Join neighbours in four projections. Long links are
        // useful in open water. Every connector gets the same mask test
        // as an original edge when expanded, including inter-pack links.
        std::vector<size_t> order(nodes.size() - 2);
        std::iota(order.begin(), order.end(), 2);
        for (XY axis : {XY{1,0}, XY{0,1}, XY{1,1}, XY{1,-1}}) {
            if (stop.stop_requested())
                return false;
            std::ranges::sort(order, {}, [&](size_t i) {
                return std::pair{nodes[i].x * axis.x + nodes[i].y * axis.y, i};
            });
            for (size_t i = 1; i < order.size(); ++i) {
                auto u = order[i-1], v = order[i];
                adjacency[u].push_back(v);
                adjacency[v].push_back(u);
            }
        }
        for (auto &edges : adjacency) {
            std::ranges::sort(edges);
            edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
        }
        return nodes.size() > 2;
    }

    std::vector<size_t> connectors(size_t endpoint) const {
        auto &nodes = vertices.points;
        std::vector<size_t> near;
        for (size_t i = 2; i < nodes.size(); ++i)
            near.push_back(i);
        auto limit = std::min<size_t>(near.size(), 64);
        std::partial_sort(near.begin(), near.begin() + limit, near.end(), [&](size_t a, size_t b) {
            return nodes[a].distance(nodes[endpoint]) < nodes[b].distance(nodes[endpoint]);
        });
        near.resize(limit);
        return near;
    }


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
        const auto localShape = [&](const Feature &f) {
            OGRGeometry *raw{};
            if (OGRGeometryFactory::createFromWkb(f.geometryWkb.data(), nullptr, &raw, f.geometryWkb.size(),
                                                  wkbVariantIso) != OGRERR_NONE)
                return Shape{};
            Shape shape(raw);
            shape->flattenTo2D();
            shape->accept(&projection);
            return Shape(shape->Intersection(window.get()));
        };
        // Validation lets one detailed chart replace an overview only if it
        // proves the entire corridor. No chart does so for a search window
        // with a shoal or a shore in it, and the overview then closes all of
        // it. Propose tracks from the detailed charts wherever they have
        // coverage. Validation of the proposal applies its own rule.
        std::map<std::tuple<std::string, std::string, std::string, std::string>, Cell> detailed;
        std::set<std::string> referring;
        for (auto &f : data.features)
            if (refersToDetail(f) && overviewChart(f.chart) && !generations.superseded(f.chart))
                referring.insert(f.chart.cell);
        for (auto &f : data.features) {
            if (referring.empty() || stop.stop_requested())
                break;
            if (f.id.type != "M_COVR" || !detailedChart(f.chart) || generations.superseded(f.chart))
                continue;
            auto local = localShape(f);
            if (!local)
                return false;
            auto &cell = detailed[{f.chart.datum, f.id.source, f.id.member, f.id.fingerprint}];
            if (!local->IsEmpty() &&
                (excludedCoverage(f) ? cell.gaps : cell.coverage).addGeometry(local.get()) != OGRERR_NONE)
                return false;
        }
        // A chart's gaps say nothing about its neighbours.
        std::map<std::string, OGRGeometryCollection> covered;
        for (auto &[key, cell] : detailed) {
            if (cell.coverage.IsEmpty())
                continue;
            Shape mask(cell.coverage.UnaryUnion());
            if (mask && !cell.gaps.IsEmpty()) {
                Shape gaps(cell.gaps.UnaryUnion());
                mask.reset(gaps ? mask->Difference(gaps.get()) : nullptr);
            }
            if (!mask || covered[std::get<0>(key)].addGeometry(mask.get()) != OGRERR_NONE)
                return false;
        }
        std::map<std::string, Shape> replacements;
        for (auto &[datum, masks] : covered) {
            Shape mask(masks.UnaryUnion());
            if (!mask)
                return false;
            if (!mask->IsEmpty())
                replacements[datum] = std::move(mask);
        }
        for (auto &f : data.features) {
            if (stop.stop_requested())
                return false;
            // A contour bounds depth areas that are tested themselves. Over a
            // whole window its survey quality is often unresolved. One that is
            // known to be too shallow still saves a failed proposal.
            const auto problem = exclusion(f, p, levels);
            const bool contour = f.id.type == "DEPCNT" || f.id.type == "DepthContour";
            bool blocked = problem && (!contour || problem->status == RouteStatus::insufficientDepth);
            // This changes only proposal generation. A valid direct
            // passage is retained if the preference has no detour.
            const bool lock = f.id.type == "LOKBSN" || f.objectClass == "LOKBSN" ||
                              f.id.type == "LockBasin" || f.objectClass == "LockBasin";
            const bool opening = f.id.type == "SpanOpening" || f.objectClass == "SpanOpening";
            if ((mode == RoutingMode::avoidOpeningBridges && opening) ||
                (mode == RoutingMode::avoidLocks && lock) ||
                (mode == RoutingMode::minimumWaitingTime && (lock || opening)))
                blocked = true;
            bool depth = !f.modeled && !f.id.type.starts_with("osea:") && f.chart.producer != "C-MAP (CM93 v2)" &&
                         std::ranges::any_of(f.depths, [](auto &d) { return d.kind == DepthKind::area; });
            bool channel =
                (mode == RoutingMode::preferredChannels || mode == RoutingMode::balanced) && (f.objectClass == "FAIRWY" || f.id.type == "Fairway" ||
                                                           f.id.type == "FAIRWY" || f.objectClass == "Fairway");
            bool coverage = f.id.type == "DataCoverage" || f.objectClass == "M_COVR" || f.id.type == "M_COVR" ||
                            f.objectClass == "DataCoverage";
            if (!blocked && !depth && !channel && !coverage)
                continue;
            Shape local = localShape(f);
            if (!local)
                return false;
            if (blocked && referring.contains(f.chart.cell))
                if (auto detail = replacements.find(f.chart.datum);
                    detail != replacements.end() && yieldsToDetail(f, f.chart, p, levels)) {
                    local.reset(local->Difference(detail->second.get()));
                    if (!local)
                        return false;
                }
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
        if (nodes.size() > visibilityVertexBudget)
            return sparse(stop);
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
        const bool sparseGraph = !adjacency.empty();
        auto starts = sparseGraph ? connectors(0) : std::vector<size_t>{};
        starts.push_back(1);
        auto finishes = sparseGraph ? connectors(1) : std::vector<size_t>{};
        std::ranges::sort(finishes);
        cost[0] = 0;
        queue.emplace(0, 0);
        while (!queue.empty() && !stop.stop_requested()) {
            auto u = queue.top().second;
            queue.pop();
            if (closed[u])
                continue;
            closed[u] = true;
            ++expansions;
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
            std::vector<size_t> outgoing;
            if (sparseGraph) {
                outgoing = u == 0 ? starts : adjacency[u];
                if (std::ranges::binary_search(finishes, u))
                    outgoing.push_back(1);
            }
            auto count = sparseGraph ? outgoing.size() : nodes.size()-1;
            for (size_t j = 0; j < count; ++j) {
                size_t v = sparseGraph ? outgoing[j] : j+1;
                if (closed[v])
                    continue;
                double length = nodes[u].distance(nodes[v]);
                if (length < .01 && !sparseGraph)
                    continue;
                auto next = cost[u] + length * (used.contains({u, v}) ? 4. : 1.) +
                            (mode == RoutingMode::fewestTurns ? 100. :
                             mode == RoutingMode::balanced ? request.turnPenaltyMeters : 0.);
                if (next >= cost[v])
                    continue;
                OGRLineString line;
                line.addPoint(nodes[u].x, nodes[u].y);
                line.addPoint(nodes[v].x, nodes[v].y);
                if (sparseGraph) {
                    if (++tests > request.edgeBudget || stop.stop_requested())
                        return {};
                    if (OGRPreparedGeometryContains(prepared.get(), OGRGeometry::ToHandle(&line)) != 1)
                        continue;
                } else if (visible[u][v] < 0) {
                    if (++tests > request.edgeBudget || stop.stop_requested())
                        return {};
                    visible[u][v] = visible[v][u] =
                        OGRPreparedGeometryContains(prepared.get(), OGRGeometry::ToHandle(&line)) == 1;
                }
                if (!sparseGraph && !visible[u][v])
                    continue;
                // All penalties are nonnegative. Distance stays an admissible lower bound.
                if (channels) {
                    Shape outside(line.Difference(channels.get()));
                    if (outside && !outside->IsEmpty())
                        next += (mode == RoutingMode::balanced ? request.channelWeight : 1.) *
                                std::max(0., OGR_G_Length(OGRGeometry::ToHandle(outside.get())));
                }
                if (banks) {
                    auto clearance = line.Distance(banks.get());
                    next += length / (1 + std::max(0., clearance) / 10.);
                }
                if (mode == RoutingMode::fastestPassage && request.accountForCurrents && length > 0) {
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

// Split long legs into overlapping local charts and probe water intervals
// at each section boundary. Retain the shortest path to each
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
        Graph graph;
        graph.visibilityVertexBudget = request.visibilityVertexBudget;
        (void)prepareGeometry(survey.value(), storage, stop, &graph.mesh);
        if (!graph.build(survey.value(), previous, next, request.vessel,
                         request.accountForTides ? &*request.conditions : nullptr, reach, request.mode, stop))
            return {};
        graph.addPortals(portals, request.portalBudget);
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
                    if (graph.visible.empty())
                        continue;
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
        stats.searchExpansions += graph.expansions;
        stats.meshTriangles += graph.mesh.size();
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
} // namespace

RoutingResult calculate(Queries &q, const StorageOptions &storage, const RoutingRequest &request, std::stop_token stop,
                        const std::function<void(double)> &progress) {
    Path points = request.via;
    points.insert(points.begin(), request.start);
    points.push_back(request.destination);
    const auto &profile = request.vessel;
    // A long beeline across land can touch thousands of unrelated
    // features. Check the mandatory caps first for regional searches.
    const bool regional = regionalRequest(request);
    const bool preflight = regional && !request.accountForTides && !request.accountForCurrents &&
                           !request.environment && valid(profile);
    unsigned passes = 0;
    auto endpoints = [&]() -> std::optional<RoutingResult> {
        std::optional<RoutingResult> blocked;
        for (size_t i = 0; i < points.size(); ++i) {
            ++passes;
            // A zero-length native corridor has the same metric cap as
            // either end of a moving leg. Search cannot move these points.
            auto cap = validate(q, {points[i], points[i]}, profile, stop, &request, true);
            if (cap.hasValidatedRoute())
                continue;
            auto label = i == 0 ? "Departure" : i + 1 == points.size() ? "Destination" : "Via point";
            for (auto &issue : cap.issues)
                issue.reason = std::string(label) + ": " + issue.reason;
            cap.statistics.validationPasses = passes;
            // Only offer a map sketch for operational conditions or a
            // potential conflict with a generalized NOAA overview. Never
            // treat these as resolved or override detailed shoals or land.
            if (!preflight || stop.stop_requested() || cap.issues.empty() ||
                !std::ranges::all_of(cap.issues, [](const RouteIssue &issue) {
                    if (!issue.feature)
                        return false;
                    auto &type = issue.feature->type;
                    return (issue.status == RouteStatus::conditional && (type == "RESARE" || type == "CTNARE")) ||
                           (issue.chart && overviewChart(*issue.chart) &&
                            (type == "LNDARE" || type == "DEPARE" || type == "M_QUAL"));
                }))
                return cap;
            if (!blocked)
                blocked = std::move(cap);
            else {
                blocked->issues.insert(blocked->issues.end(), cap.issues.begin(), cap.issues.end());
                blocked->sources.insert(blocked->sources.end(), cap.sources.begin(), cap.sources.end());
            }
        }
        if (blocked) {
            blocked->statistics.validationPasses = passes;
            gridRoute(q, request, blocked->statistics, stop, &blocked->unverifiedSketch);
        }
        return blocked;
    };
    if (preflight)
        if (auto blocked = endpoints())
            return std::move(*blocked);
    ++passes;
    auto report = validate(q, points, profile, stop, &request, false, &storage);
    // If a legal direct passage runs close to the minimum depth, price a
    // second proposal through deeper water. The larger margin only guides
    // this proposal. The original assessment and vessel remain unchanged.
    if (report.hasValidatedRoute() && request.mode == RoutingMode::balanced && request.clearanceWeight > 0 &&
        request.alternatives == 1 && !stop.stop_requested() &&
        *report.preferred().minimumUnderKeelClearanceMeters <
            profile.minimumUnderKeelClearanceMeters + .25 * *profile.draftMeters) {
        auto deeper = request;
        deeper.mode = RoutingMode::shortestDistance;
        deeper.vessel.minimumUnderKeelClearanceMeters += .25 * *profile.draftMeters;
        auto option = calculate(q, storage, deeper, stop, progress);
        auto stats = option.statistics;
        stats.validationPasses += passes;
        if (option.hasValidatedRoute() && option.preferred().waypoints != points) {
            auto checked = validate(q, option.preferred().waypoints, profile, stop, &request);
            ++stats.validationPasses;
            if (checked.hasValidatedRoute() && balancedCost(checked.preferred(), request) <
                                               balancedCost(report.preferred(), request))
                report = std::move(checked);
        }
        report.statistics = stats;
        return report;
    }
    const bool preferUnscheduled = request.mode == RoutingMode::avoidOpeningBridges ||
        request.mode == RoutingMode::avoidLocks || request.mode == RoutingMode::minimumWaitingTime;
    const bool optimize = preferUnscheduled ||
        request.mode == RoutingMode::preferredChannels || request.mode == RoutingMode::greatestClearance;
    // A missing crossing observation blocks that feature, not every path.
    const bool missingInputs = report.status == RouteStatus::missingEnvironmentalData &&
                               std::ranges::any_of(report.issues, [](const RouteIssue &i) { return !i.feature; });
    if (missingInputs || report.status == RouteStatus::failed || !valid(profile) || stop.stop_requested() ||
        (report.hasValidatedRoute() && !optimize && request.alternatives == 1)) {
        report.statistics.validationPasses = passes;
        return report;
    }
    if (!preflight && !report.hasValidatedRoute())
        if (auto blocked = endpoints())
            return std::move(*blocked);
    RoutingStatistics stats;
    stats.validationPasses = passes;
    if (!report.hasValidatedRoute() && request.via.empty() && request.alternatives == 1 &&
        (request.mode == RoutingMode::balanced || request.mode == RoutingMode::shortestDistance)) {
        if (regional)
            if (auto result = gridRoute(q, request, stats, stop))
                return std::move(*result);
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
                (void)prepareGeometry(survey.value(), storage, stop, &graphs[i].mesh);
            }
            graphs[i].visibilityVertexBudget = request.visibilityVertexBudget;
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
            auto overlap = std::ranges::find_if(report.candidates, [&](const auto &r) {
                return equivalent(r.waypoints, path, std::max(1., *profile.beamMeters / 2));
            });
            // A short bypass between mandatory stops can avoid the only
            // scheduled crossing on a long and otherwise identical track.
            if (path == points || (overlap != report.candidates.end() &&
                (!preferUnscheduled || overlap->waypoints == path)))
                continue;
            ++stats.validationPasses;
            auto checked = validate(q, path, profile, stop, &request);
            if (!checked.hasValidatedRoute())
                continue;
            if (preferUnscheduled && report.hasValidatedRoute()) {
                auto cost = [&](const RouteCandidate &candidate) -> std::int64_t {
                    if (request.mode == RoutingMode::avoidLocks)
                        return candidate.locks.size();
                    if (request.mode == RoutingMode::avoidOpeningBridges)
                        return std::ranges::count_if(candidate.crossings, &OverheadPassage::openingRequired);
                    std::chrono::seconds transit{};
                    for (const auto &leg : candidate.legs)
                        transit += leg.transitAllowance;
                    return transit.count();
                };
                if (overlap != report.candidates.end()) {
                    if (cost(checked.preferred()) >= cost(*overlap))
                        continue;
                    *overlap = std::move(checked.candidates.front());
                } else {
                    report.candidates.push_back(std::move(checked.candidates.front()));
                }
                std::ranges::stable_sort(report.candidates, {}, cost);
                if (report.candidates.size() > request.alternatives)
                    report.candidates.pop_back();
            } else if (!report.hasValidatedRoute())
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
            stats.searchExpansions += g.expansions;
            stats.meshTriangles += g.mesh.size();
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
    else if (request.mode == RoutingMode::balanced)
        std::ranges::stable_sort(report.candidates, {}, [&](const auto &route) {
            return balancedCost(route, request);
        });
    else if (!optimize)
        std::ranges::sort(report.candidates, {}, &RouteCandidate::distanceNauticalMiles);
    return report;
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
        auto result = routing::validate(q, {r.start, r.destination}, r.vessel, stop, &r, false, nullptr, true);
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
        if (request.visibilityVertexBudget < 2 || request.visibilityVertexBudget > 2048 ||
            request.portalBudget < 3 || request.portalBudget > 32)
            return Error{ErrorCode::invalidArgument, "Expected 2-2048 visibility vertices and 3-32 portals"};
        if (!(request.channelWeight >= 0 && request.channelWeight <= 100 &&
              request.clearanceWeight >= 0 && request.clearanceWeight <= 100 &&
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
                auto proposals = routing::calculate(q, settings.storage, seed, stop, progress);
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
} // namespace chart_api::chart
