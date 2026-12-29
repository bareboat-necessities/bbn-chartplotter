#include "internal.hpp"
#include "clearance.hpp"
#include "planner.hpp"
#include "raster.hpp"
#include "charts/spatial_partition.hpp"
#include "charts/navigation_queries.hpp"
#include <chart_api/chart/coordinates.hpp>
#include <chart_api/chart/radius.hpp>
#include <ogr_geometry.h>
#include <ogr_api.h>
#include <algorithm>
#include <cmath>
#include <functional>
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
    Shape water, channels, banks, regulated;
    Vertices vertices;
    std::unique_ptr<std::remove_pointer_t<OGRPreparedGeometryH>, decltype(&OGRDestroyPreparedGeometry)> prepared{
        nullptr, OGRDestroyPreparedGeometry};
    decltype(prepared) channelIndex{nullptr, OGRDestroyPreparedGeometry}, ruleIndex{nullptr, OGRDestroyPreparedGeometry};
    std::set<std::pair<size_t, size_t>> used;
    std::vector<std::vector<signed char>> visible;
    size_t tests{}, expansions{};
    Mesh mesh;
    // Fill the mesh. Only a graph needs it and triangulation is slow.
    std::function<void(Mesh &)> triangulate;
    size_t visibilityVertexBudget{2048}, edgeBudget{500000};
    bool dense{}, expanded{}, preferredSpan{};
    double clearance{};
    double shore{}; // Cost of water close to the edge of the mask.
    double offChannel{};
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

    static double turnCost(const RoutingRequest &request) {
        return request.mode == RoutingMode::fewestTurns ? 100. :
               request.mode == RoutingMode::balanced ? request.turnPenaltyMeters : 0.;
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


    enum class Window { flexible, preferHigherSpan, fixedEndpoints };

    // The window follows the course from its first to its last position.
    bool build(const Observations &data, std::span<const GeoPosition> course, const RoutingProfile &p,
               const PassageConditions *levels, double reach, RoutingMode mode, double channelWeight,
               std::stop_token stop, Window kind = Window::flexible) {
        const auto start = course.front(), end = course.back();
        GeoPoint a{start.longitude, start.latitude}, b{end.longitude, end.latitude};
        auto leg = ::chart::geodesicInverse(a, b);
        projection.centre = ::chart::geodesicDirect(a, leg.initialBearingDegrees, leg.distanceMetres / 2);
        auto &nodes = vertices.points;
        nodes = {projection.project(a), projection.project(b)};
        OGRLineString axis;
        for (auto at : course) {
            const auto pt = projection.project({at.longitude, at.latitude});
            axis.addPoint(pt.x, pt.y);
        }
        Shape window(axis.Buffer(reach, 8));
        if (!window)
            return false;
        OGRGeometryCollection areas, barriers, fairways, regulatedAreas;
        // Adjoining charts can divide a common edge at different vertices.
        constexpr double seam = .25;
        struct Cell {
            const Source *chart{};
            OGRGeometryCollection depth, coverage, gaps, quality;
            Shape detail;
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
            // A long edge is straight in degrees, not in this projection. One
            // across the date line takes the short way.
            if (shape->getDimension() > 0) {
                OGREnvelope bounds;
                shape->getEnvelope(&bounds);
                if (bounds.MaxX - bounds.MinX > 180)
                    shape = ::chart::unwrapSpatialGeometry(*shape, projection.centre.longitude);
                if (!shape)
                    return Shape{};
                shape->segmentize(.005);
            }
            shape->accept(&projection);
            return Shape(shape->Intersection(window.get()));
        };
        for (const auto &source : data.coverageSources)
            cells[{source.source, source.member, source.fingerprint}].chart = &source;
        // Smaller scale features that a larger scale chart can replace.
        std::vector<std::pair<const Feature *, Shape>> overview;
        std::vector<const Feature *> bridges, lanes;
        size_t processed = 0;
        for (auto &f : data.features) {
            if (++processed % 32 == 0)
                std::this_thread::yield();
            if (stop.stop_requested())
                return false;
            // A contour bounds depth areas that are tested themselves. Over a
            // whole window its survey quality is often unresolved. One that is
            // known to be too shallow still saves a failed proposal.
            const auto problem = exclusion(f, p, levels);
            const bool contour = f.id.type == "DEPCNT" || f.id.type == "DepthContour";
            bool blocked = problem && (!contour || problem->status == RouteStatus::insufficientDepth) &&
                           !(problem->status == RouteStatus::insufficientEvidence && provisionalWater(f, p, levels));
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
            const bool assessed = assessedSurvey(f);
            const bool avoid = !blocked && avoidable(f);
            if (deckFairway(f) && !generations.superseded(f.chart))
                lanes.push_back(&f);
            if (!blocked && chartedSpan(f))
                bridges.push_back(&f);
            if (!blocked && !depth && !channel && !coverage && !assessed && !avoid)
                continue;
            Shape local = localShape(f);
            if (!local)
                return false;
            // An area around either end cannot be avoided.
            if (avoid && !depth) {
                OGRPoint ends[]{{nodes[0].x, nodes[0].y}, {nodes[1].x, nodes[1].y}};
                if (local->getDimension() == 2 && !local->Intersects(&ends[0]) && !local->Intersects(&ends[1]) &&
                    regulatedAreas.addGeometry(local.get()) != OGRERR_NONE)
                    return false;
                continue;
            }
            if (channel && !blocked && !depth) {
                if (!local->IsEmpty() && local->getDimension() == 2 && fairways.addGeometry(local.get()) != OGRERR_NONE)
                    return false;
                continue;
            }
            if (local->IsEmpty())
                continue;
            if (blocked) {
                if (generalized(f) && scaledChart(f.chart))
                    overview.emplace_back(&f, std::move(local));
                else if (barriers.addGeometry(local.get()) != OGRERR_NONE)
                    return false;
                continue;
            }
            if (coverage && generations.superseded(f.chart))
                continue;
            auto &cell = cells[{f.id.source, f.id.member, f.id.fingerprint}];
            auto &shapes = depth ? cell.depth : assessed ? cell.quality : excludedCoverage(f) ? cell.gaps : cell.coverage;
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
            if (!cell.chart || cell.quality.IsEmpty() || generations.superseded(*cell.chart))
                continue;
            const Shape quality(cell.quality.UnaryUnion());
            Shape detail(quality ? supported->Intersection(quality.get()) : nullptr);
            // Close the seams between adjoining charts.
            cell.detail.reset(detail ? detail->Buffer(seam, 2) : nullptr);
            if (!cell.detail)
                return false;
        }
        if (areas.IsEmpty())
            return false;
        for (const auto *deck : bridges) {
            // Only the first proposal prefers the higher opening. The
            // regular search and exact GPX validation keep every legal span.
            if (kind == Window::preferHigherSpan && mode == RoutingMode::balanced && hasHigherSpan(*deck, bridges)) {
                auto local = localShape(*deck);
                if (!local)
                    return false;
                overview.emplace_back(deck, std::move(local));
                preferredSpan = true;
                continue;
            }
            auto closed = *deck;
            const auto wkb = closedDeck(*deck, lanes);
            if (wkb && wkb->empty())
                continue;
            if (wkb)
                closed.geometryWkb = *wkb;
            auto local = localShape(closed);
            if (!local)
                return false;
            overview.emplace_back(deck, std::move(local));
        }
        // Validation applies the same rule to the corridor of the proposal.
        for (auto &[f, local] : overview) {
            if (stop.stop_requested())
                return false;
            for (const auto &[id, cell] : cells) {
                if (local->IsEmpty())
                    break;
                if (!cell.detail || !decidesOver(*cell.chart, f->chart) || !cell.detail->Intersects(local.get()))
                    continue;
                if (f->overhead && std::ranges::none_of(data.features, [&](const Feature &other) {
                        return other.id.fingerprint == cell.chart->fingerprint && samePassage(*f, other);
                    }))
                    continue;
                local.reset(local->Difference(cell.detail.get()));
                if (!local)
                    return false;
            }
            if (!local->IsEmpty() && barriers.addGeometry(local.get()) != OGRERR_NONE)
                return false;
        }
        Shape region(areas.UnaryUnion());
        if (region)
            region.reset(region->Buffer(seam, 2));
        if (!region)
            return false;
        auto margin = radius(p) + std::max(1., radius(p) * .05);
        water.reset(region->Buffer(-margin - seam, 8));
        // The margin already keeps the water off everything outside the
        // region. Only what stands within it takes away more.
        Shape within(water ? region->Buffer(-seam - .5, 2) : nullptr);
        const std::unique_ptr<std::remove_pointer_t<OGRPreparedGeometryH>, decltype(&OGRDestroyPreparedGeometry)> zone{
            within ? OGRCreatePreparedGeometry(OGRGeometry::ToHandle(within.get())) : nullptr, OGRDestroyPreparedGeometry};
        if (!zone)
            return false;
        OGRGeometryCollection hazards;
        for (const auto *hazard : barriers)
            if (OGRPreparedGeometryIntersects(zone.get(), OGRGeometry::ToHandle(const_cast<OGRGeometry *>(hazard))) &&
                hazards.addGeometry(hazard) != OGRERR_NONE)
                return false;
        // A large island can split a narrow window in two even before
        // applying vessel clearance. Erosion and extra hazards can only
        // remove water. Skip the expensive buffer and try a wider window
        // if the mandatory endpoints are already in different components.
        // Section portals and nearby-water searches can move their ends.
        if (kind == Window::fixedEndpoints && hazards.getNumGeometries() == 1 &&
            wkbFlatten(hazards.getGeometryRef(0)->getGeometryType()) == wkbPolygon) {
            const Shape pieces(water->Difference(hazards.getGeometryRef(0)));
            if (pieces && wkbFlatten(pieces->getGeometryType()) == wkbMultiPolygon) {
                const OGRPoint first(nodes[0].x, nodes[0].y), last(nodes[1].x, nodes[1].y);
                const auto *parts = pieces->toMultiPolygon();
                if (std::ranges::none_of(*parts, [&](const auto *part) {
                        return part->Intersects(&first) && part->Intersects(&last);
                    }))
                    return false;
            }
        }
        if (!hazards.IsEmpty()) {
            Shape forbidden(hazards.Buffer(margin, 8));
            if (!forbidden)
                return false;
            water.reset(water->Difference(forbidden.get()));
        }
        if (!water || water->IsEmpty())
            return false;
        prepared.reset(OGRCreatePreparedGeometry(OGRGeometry::ToHandle(water.get())));
        if (!prepared)
            return false;
        offChannel = mode == RoutingMode::balanced ? channelWeight : 1.;
        shore = mode == RoutingMode::balanced ? 1. : 0.;
        if (!fairways.IsEmpty() && !(channels = Shape(fairways.UnaryUnion())))
            return false;
        if (!regulatedAreas.IsEmpty() && !(regulated = Shape(regulatedAreas.UnaryUnion())))
            return false;
        clearance = margin;
        struct Count : OGRDefaultConstGeometryVisitor {
            size_t points{};
            using OGRDefaultConstGeometryVisitor::visit;
            void visit(const OGRPoint *) override { ++points; }
        } count;
        water->accept(&count);
        dense = count.points > std::max<size_t>(2048, visibilityVertexBudget) && mode != RoutingMode::fastestPassage &&
                mode != RoutingMode::greatestClearance;
        return true;
    }

    // Vertices and edges of the visibility graph.
    bool expand(RoutingMode mode, std::stop_token stop) {
        if (expanded)
            return !vertices.points.empty();
        expanded = true;
        if (triangulate)
            triangulate(mesh);
        auto &nodes = vertices.points;
        const double margin = clearance;
        // Generate waypoints slightly inside the permitted region so visibility tests
        // never depend on boundary equality. Final validation uses original WKB.
        Shape inside(water->Buffer(-0.5, 4));
        if (!inside)
            return false;
        Shape reduced(inside->SimplifyPreserveTopology(std::max(.25, margin * .01)));
        if (!reduced)
            return false;
        reduced->accept(&vertices);
        if (channels) {
            channelIndex.reset(OGRCreatePreparedGeometry(OGRGeometry::ToHandle(channels.get())));
            Shape usable(channels->Intersection(inside.get()));
            if (usable) {
                Shape guide(usable->SimplifyPreserveTopology(std::max(1., margin)));
                if (guide)
                    guide->accept(&vertices);
            }
        }
        if (regulated) {
            ruleIndex.reset(OGRCreatePreparedGeometry(OGRGeometry::ToHandle(regulated.get())));
            Shape clear(regulated->Buffer(margin, 2));
            Shape border(clear ? clear->Intersection(inside.get()) : nullptr);
            Shape guide(border ? border->SimplifyPreserveTopology(std::max(1., margin)) : nullptr);
            if (!guide)
                return false;
            guide->accept(&vertices);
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

    bool spent() const { return tests > edgeBudget; }
    bool sees(XY a, XY b) {
        if (spent() || ++tests > edgeBudget)
            return false;
        OGRLineString line;
        line.addPoint(a.x, a.y);
        line.addPoint(b.x, b.y);
        return OGRPreparedGeometryContains(prepared.get(), OGRGeometry::ToHandle(&line)) == 1;
    }

    // Detailed charts leave too many corners for a visibility graph. Find
    // the cheapest way over a grid of cells that lie wholly in the water, and
    // pull it tight with the exact mask.
    struct Lattice {
        Raster grid;
        std::vector<std::uint8_t> room;
        std::vector<bool> outside, avoided;
        std::vector<float> cost;
        std::vector<std::uint8_t> from;
        static constexpr std::array<std::pair<int, int>, 8> steps{
            {{1, 0}, {1, 1}, {0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1}}};

        XY centre(size_t i) const {
            return {grid.west + (i % grid.columns + .5) * grid.dx, grid.south + (i / grid.columns + .5) * grid.dy};
        }
        std::optional<size_t> at(XY p) const {
            const double x = std::floor((p.x - grid.west) / grid.dx), y = std::floor((p.y - grid.south) / grid.dy);
            if (!(x >= 0 && y >= 0 && x < grid.columns && y < grid.rows))
                return {};
            return size_t(y) * grid.columns + size_t(x);
        }
        // Open cells around a position, the nearest first.
        std::vector<size_t> around(XY p) const {
            std::vector<std::pair<double, size_t>> closest;
            const int x = int((p.x - grid.west) / grid.dx), y = int((p.y - grid.south) / grid.dy);
            for (int v = std::max(0, y - 12); v <= std::min(grid.rows - 1, y + 12); ++v)
                for (int u = std::max(0, x - 12); u <= std::min(grid.columns - 1, x + 12); ++u)
                    if (const auto i = size_t(v) * grid.columns + u; room[i])
                        closest.emplace_back(centre(i).distance(p), i);
            const auto limit = std::min<size_t>(closest.size(), 24);
            std::ranges::partial_sort(closest, closest.begin() + limit);
            std::vector<size_t> cells;
            for (size_t i = 0; i < limit; ++i)
                cells.push_back(closest[i].second);
            return cells;
        }
    };
    std::map<int, Lattice> lattices;

    double weight(const Lattice &l, size_t i) const {
        constexpr std::array crowded{.5, .5, .25, .1, 0.};
        return 1 + shore * crowded[l.room[i]] + (!l.outside.empty() && l.outside[i] ? offChannel : 0.) +
               (!l.avoided.empty() && l.avoided[i] ? 1. : 0.);
    }

    Lattice *lattice(int level, std::stop_token stop) {
        auto [entry, added] = lattices.try_emplace(level);
        auto &l = entry->second;
        if (added) {
            OGREnvelope box;
            water->getEnvelope(&box);
            const double wide = box.MaxX - box.MinX, high = box.MaxY - box.MinY;
            const double finest = level ? 3 : 8, cells = level ? 6e6 : 1.5e6;
            const double size = std::max(finest, std::sqrt(wide * high / cells));
            l.grid = {box.MinX, box.MinY, size, size, int(std::ceil(wide / size)), int(std::ceil(high / size))};
            std::vector<bool> open(l.grid.count());
            l.grid.fill(*water, [&](size_t i) { open[i] = true; });
            l.grid.trace(*water, [&](size_t i) { open[i] = false; });
            l.room = clearanceGrid(l.grid.columns, l.grid.rows, 4, [&](size_t i) { return bool(open[i]); }, stop);
            if (l.room.empty())
                return nullptr;
            if (channels) {
                l.outside.assign(l.grid.count(), true);
                l.grid.fill(*channels, [&](size_t i) { l.outside[i] = false; });
            }
            if (regulated) {
                l.avoided.assign(l.grid.count(), false);
                l.grid.fill(*regulated, [&](size_t i) { l.avoided[i] = true; });
            }
        }
        return l.room.empty() ? nullptr : &l;
    }

    // Cost of a straight leg in the water, sampled over the cells.
    double legCost(const Lattice &l, XY a, XY b, double turn) const {
        const double length = a.distance(b);
        const int n = std::max(1, int(length / l.grid.dx));
        double sum = 0;
        for (int i = 0; i < n; ++i) {
            const double t = (i + .5) / n;
            const auto cell = l.at({std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t)});
            sum += cell ? weight(l, *cell) : 1;
        }
        return length * sum / n + turn;
    }

    std::vector<XY> tighten(const Lattice &l, const std::vector<XY> &way, double turn, std::stop_token stop) {
        if (way.size() < 3)
            return way;
        // Farthest visible point from each corner in turn.
        std::vector<size_t> kept{0};
        while (kept.back() + 1 < way.size() && !stop.stop_requested() && !spent()) {
            const auto i = kept.back();
            size_t good = i + 1, bad = way.size();
            for (size_t step = 2; i + step < way.size(); step *= 2) {
                if (!sees(way[i], way[i + step])) {
                    bad = i + step;
                    break;
                }
                good = i + step;
            }
            if (bad == way.size() && sees(way[i], way.back()))
                good = way.size() - 1;
            while (bad - good > 1) {
                const auto middle = std::midpoint(good, bad);
                (middle < way.size() && sees(way[i], way[middle]) ? good : bad) = middle;
            }
            kept.push_back(good);
        }
        // The best sequence of these corners and of samples along the way.
        // A navigator prefers few of them to the last metre of distance.
        const double corner = std::max(turn, 40.);
        const size_t samples = 48;
        for (size_t i = 1; i < samples; ++i)
            kept.push_back(way.size() * i / samples);
        std::ranges::sort(kept);
        kept.erase(std::unique(kept.begin(), kept.end()), kept.end());
        std::vector<double> cost(kept.size(), std::numeric_limits<double>::infinity());
        std::vector<size_t> from(kept.size());
        cost[0] = 0;
        for (size_t j = 1; j < kept.size() && !stop.stop_requested() && !spent(); ++j)
            for (size_t i = j; i--;) {
                const auto a = way[kept[i]], b = way[kept[j]];
                if (cost[i] + a.distance(b) + corner >= cost[j])
                    continue;
                const auto price = cost[i] + legCost(l, a, b, corner);
                if (price < cost[j] && sees(a, b)) {
                    cost[j] = price;
                    from[j] = i;
                }
            }
        if (!std::isfinite(cost.back()) || spent())
            return {};
        std::vector<XY> tight{way[kept.back()]};
        for (size_t i = kept.size() - 1; i;)
            tight.push_back(way[kept[i = from[i]]]);
        std::ranges::reverse(tight);
        return tight;
    }

    // The cheapest way to each goal from any start, given the cost of the
    // starts. Pairs of a start and the positions after it, empty if there
    // is no way.
    std::vector<std::pair<size_t, Path>> sweep(std::span<const std::pair<GeoPosition, double>> starts,
                                               std::span<const GeoPosition> goals, int level, double turn,
                                               std::stop_token stop) {
        std::vector<std::pair<size_t, Path>> found(goals.size());
        auto *l = lattice(level, stop);
        if (!l)
            return found;
        l->cost.assign(l->grid.count(), std::numeric_limits<float>::infinity());
        l->from.assign(l->grid.count(), 8);
        using Item = std::pair<float, std::uint32_t>;
        std::priority_queue<Item, std::vector<Item>, std::greater<>> queue;
        std::map<size_t, size_t> origin;
        const auto local = [&](GeoPosition p) { return projection.project({p.longitude, p.latitude}); };
        for (size_t k = 0; k < starts.size(); ++k)
            for (const auto i : l->around(local(starts[k].first))) {
                const auto at = local(starts[k].first);
                const auto price = float(starts[k].second + at.distance(l->centre(i)) * weight(*l, i));
                if (price < l->cost[i] && sees(at, l->centre(i))) {
                    l->cost[i] = price;
                    origin[i] = k;
                    queue.emplace(price, std::uint32_t(i));
                }
            }
        std::vector<std::vector<size_t>> ends;
        std::map<size_t, int> wanted;
        for (const auto &goal : goals) {
            auto &cells = ends.emplace_back();
            for (const auto i : l->around(local(goal)))
                if (cells.size() < 6 && sees(l->centre(i), local(goal))) {
                    cells.push_back(i);
                    ++wanted[i];
                }
        }
        size_t missing = spent() ? 0 : wanted.size();
        for (size_t n = 0; missing && !queue.empty(); ++n) {
            if (n % 2048 == 0) {
                if (stop.stop_requested())
                    return found;
                if (n)
                    std::this_thread::yield();
            }
            const auto [price, i] = queue.top();
            queue.pop();
            if (price > l->cost[i])
                continue;
            ++expansions;
            missing -= wanted.contains(i);
            const int x = int(i % l->grid.columns), y = int(i / l->grid.columns);
            for (std::uint8_t s = 0; s < l->steps.size(); ++s) {
                const auto [dx, dy] = l->steps[s];
                if (x + dx < 0 || y + dy < 0 || x + dx >= l->grid.columns || y + dy >= l->grid.rows)
                    continue;
                const size_t j = size_t(y + dy) * l->grid.columns + x + dx;
                if (!l->room[j])
                    continue;
                const auto next = float(price + (dx && dy ? std::numbers::sqrt2 : 1.) * l->grid.dx * weight(*l, j));
                if (next < l->cost[j]) {
                    l->cost[j] = next;
                    l->from[j] = s;
                    queue.emplace(next, std::uint32_t(j));
                }
            }
        }
        for (size_t g = 0; g < goals.size() && !stop.stop_requested() && !spent(); ++g) {
            const auto goal = local(goals[g]);
            double best = std::numeric_limits<double>::infinity();
            size_t last{};
            for (const auto i : ends[g])
                if (const double price = l->cost[i] + goal.distance(l->centre(i)) * weight(*l, i); price < best)
                    best = price, last = i;
            if (!std::isfinite(best))
                continue;
            std::vector<XY> way{goal};
            size_t i = last;
            for (; l->from[i] != 8;) {
                way.push_back(l->centre(i));
                const auto [dx, dy] = l->steps[l->from[i]];
                i = size_t(std::ptrdiff_t(i) - dy * l->grid.columns - dx);
            }
            way.push_back(l->centre(i));
            const auto start = origin.at(i);
            way.push_back(local(starts[start].first));
            std::ranges::reverse(way);
            const auto tight = tighten(*l, way, turn, stop);
            if (tight.size() < 2)
                continue;
            found[g].first = start;
            for (size_t k = 1; k + 1 < tight.size(); ++k)
                found[g].second.push_back(projection.inverse(tight[k]));
            found[g].second.push_back(goals[g]);
        }
        return found;
    }

    // Open water around the first position, the nearest first. Leave out
    // basins that are small beside the largest part of the window.
    Path nearest(std::stop_token stop) {
        const auto *l = lattice(0, stop);
        if (!l)
            return {};
        std::vector<const OGRGeometry *> parts;
        double largest = 0;
        const auto collect = [&](auto &self, const OGRGeometry &shape) -> void {
            if (wkbFlatten(shape.getGeometryType()) == wkbPolygon) {
                parts.push_back(&shape);
                largest = std::max(largest, shape.toPolygon()->get_Area());
            } else if (OGR_GT_IsSubClassOf(shape.getGeometryType(), wkbGeometryCollection))
                for (const auto *part : *shape.toGeometryCollection())
                    self(self, *part);
        };
        collect(collect, *water);
        const auto origin = vertices.points.front();
        std::vector<std::pair<double, size_t>> cells;
        for (const auto *part : parts)
            if (part->toPolygon()->get_Area() * 4 >= largest)
                l->grid.fill(*part, [&](size_t i) {
                    if (l->room[i] > 1)
                        cells.emplace_back(l->centre(i).distance(origin), i);
                });
        // Only the first six separated positions can be offered. Avoid
        // sorting every water cell in a large bay to retrieve those six.
        std::ranges::make_heap(cells, std::greater{});
        std::vector<XY> chosen;
        while (!cells.empty() && chosen.size() < 6 && !stop.stop_requested()) {
            std::ranges::pop_heap(cells, std::greater{});
            const auto at = l->centre(cells.back().second);
            cells.pop_back();
            if (std::ranges::all_of(chosen, [&](XY other) { return other.distance(at) > 40; }))
                chosen.push_back(at);
        }
        Path found;
        for (const auto at : chosen)
            found.push_back(projection.inverse(at));
        return found;
    }

    Path search(GeoPosition a, GeoPosition b, const RoutingRequest &request, std::stop_token stop) {
        // The first proposal. Alternatives need the graph with its used edges.
        if (dense && used.empty()) {
            const std::array starts{std::pair{a, 0.}};
            const std::array goals{b};
            for (int level : {0, 1})
                if (auto way = std::move(sweep(starts, goals, level, turnCost(request), stop).front().second); !way.empty()) {
                    way.insert(way.begin(), a);
                    used.emplace(0, 0);
                    return way;
                }
        }
        // A graph of so many corners has no way through either.
        if (stop.stop_requested() || (dense && used.empty()) || !expand(request.mode, stop))
            return {};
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
        for (size_t n = 0; !queue.empty() && !stop.stop_requested(); ++n) {
            if (n && n % 32 == 0)
                std::this_thread::yield();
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
                            turnCost(request);
                if (next >= cost[v])
                    continue;
                OGRLineString line;
                line.addPoint(nodes[u].x, nodes[u].y);
                line.addPoint(nodes[v].x, nodes[v].y);
                if (sparseGraph) {
                    if (++tests > edgeBudget || stop.stop_requested())
                        return {};
                    if (OGRPreparedGeometryContains(prepared.get(), OGRGeometry::ToHandle(&line)) != 1)
                        continue;
                } else if (visible[u][v] < 0) {
                    if (++tests > edgeBudget || stop.stop_requested())
                        return {};
                    visible[u][v] = visible[v][u] =
                        OGRPreparedGeometryContains(prepared.get(), OGRGeometry::ToHandle(&line)) == 1;
                }
                if (!sparseGraph && !visible[u][v])
                    continue;
                // All penalties are nonnegative. Distance stays an admissible lower bound.
                // A single regulated area can cover an entire river. Only
                // edges crossing a boundary need a geometric overlay.
                const auto portion = [&](const Shape &area, OGRPreparedGeometryH index, bool inside) {
                    auto segment = OGRGeometry::ToHandle(&line);
                    if (index && !OGRPreparedGeometryIntersects(index, segment))
                        return inside ? 0. : length;
                    if (index && OGRPreparedGeometryContains(index, segment))
                        return inside ? length : 0.;
                    Shape part(inside ? line.Intersection(area.get()) : line.Difference(area.get()));
                    return part && !part->IsEmpty() ? std::max(0., OGR_G_Length(OGRGeometry::ToHandle(part.get()))) : 0.;
                };
                if (channels)
                    next += offChannel * portion(channels, channelIndex.get(), false);
                // Go around a security zone or a caution area if that is
                // no more than twice as far as through it.
                if (regulated)
                    next += portion(regulated, ruleIndex.get(), true);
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

// A course measured along its geodesic legs.
class Course {
    Path points;
    std::vector<double> stations;
    auto leg(size_t i) const {
        return ::chart::geodesicInverse({points[i - 1].longitude, points[i - 1].latitude},
                                        {points[i].longitude, points[i].latitude});
    }

public:
    explicit Course(Path path) : points(std::move(path)), stations{0} {
        for (size_t i = 1; i < points.size(); ++i)
            stations.push_back(stations.back() + leg(i).distanceMetres);
    }
    double length() const { return stations.back(); }
    bool direct() const { return points.size() == 2; }
    // Position and true bearing at a distance from the start.
    std::pair<GeoPosition, double> at(double metres) const {
        const size_t i = std::clamp<size_t>(std::ranges::upper_bound(stations, metres) - stations.begin(), 1,
                                            points.size() - 1);
        const auto edge = leg(i);
        const GeoPoint from{points[i - 1].longitude, points[i - 1].latitude};
        const auto here = ::chart::geodesicDirect(from, edge.initialBearingDegrees, metres - stations[i - 1]);
        const auto rest = ::chart::geodesicInverse(here, {points[i].longitude, points[i].latitude});
        return {{here.latitude, here.longitude},
                rest.distanceMetres > .01 ? rest.initialBearingDegrees : edge.finalBearingDegrees};
    }
    Path between(double from, double to) const {
        Path part{from > 0 ? at(from).first : points.front()};
        for (size_t i = 1; i + 1 < points.size(); ++i)
            if (stations[i] > from + 1 && stations[i] < to - 1)
                part.push_back(points[i]);
        part.push_back(to < length() ? at(to).first : points.back());
        return part;
    }
};

// The shortest known path to a position.
struct Prefix {
    double length;
    Path path;
};

// Extend the known paths through one section of a course, to each portal at
// its far end that has a way through the window.
std::vector<Prefix> crossSection(Queries &q, const StorageOptions &storage, const RoutingRequest &request,
                                 const Path &section, double reach, Path portals, const std::vector<Prefix> &frontier,
                                 bool provisional, RoutingStatistics &stats, std::stop_token stop) {
    ++stats.regions;
    auto survey = provisional ? q.provisionalEvidence(section, reach, stop, request.dataPolicy)
                              : q.routingEvidence(section, reach, stop, request.dataPolicy);
    if (!survey || !survey.value().complete)
        return {};
    Graph graph;
    graph.visibilityVertexBudget = request.visibilityVertexBudget;
    graph.edgeBudget = request.edgeBudget;
    graph.triangulate = [&](Mesh &mesh) { (void)prepareGeometry(survey.value(), storage, stop, &mesh); };
    if (!graph.build(survey.value(), section, request.vessel, request.accountForTides ? &*request.conditions : nullptr,
                     reach, request.mode, request.channelWeight, stop,
                     provisional ? Graph::Window::preferHigherSpan : Graph::Window::flexible))
        return {};
    graph.addPortals(portals, request.portalBudget);
    const auto extend = [](Prefix known, const Path &way) {
        for (const auto &point : way) {
            const auto last = known.path.back();
            known.length += ::chart::geodesicInverse({last.longitude, last.latitude}, {point.longitude, point.latitude})
                                .distanceMetres;
            known.path.push_back(point);
        }
        return known;
    };
    std::vector<Prefix> following;
    if (graph.dense) {
        std::vector<std::pair<GeoPosition, double>> starts;
        for (const auto &partial : frontier)
            starts.emplace_back(partial.path.back(), partial.length);
        for (int level = 0; level < 2 && following.empty(); ++level)
            for (const auto &[from, way] : graph.sweep(starts, portals, level, Graph::turnCost(request), stop))
                if (!way.empty() && frontier[from].path.size() + way.size() <= 2048)
                    following.push_back(extend(frontier[from], way));
    } else {
        if (!graph.expand(request.mode, stop))
            return {};
        for (auto v : portals) {
            Prefix best{std::numeric_limits<double>::infinity(), {}};
            for (const auto &partial : frontier) {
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
                local.erase(local.begin());
                if (auto candidate = extend(partial, local); candidate.length < best.length)
                    best = std::move(candidate);
            }
            if (!best.path.empty())
                following.push_back(std::move(best));
        }
    }
    stats.graphVertices += graph.vertices.points.size();
    stats.visibilityTests += graph.tests;
    stats.searchExpansions += graph.expansions;
    stats.meshTriangles += graph.mesh.size();
    return following;
}

// Split a long course into overlapping local charts and probe water intervals
// at each section boundary. Retain the shortest path to each
// reachable portal while releasing the previous chart and visibility graph.
// A section without a way through is searched again in a wider window.
Path regionalPath(Queries &q, const StorageOptions &storage, const RoutingRequest &request, const Course &course,
                  std::span<const double> reaches, bool provisional, RoutingStatistics &stats, std::stop_token stop) {
    const auto count = static_cast<unsigned>(std::ceil(course.length() / 18520.));
    if ((course.direct() && count < 2) || count > 64 || radius(request.vessel) * 4 >= reaches.front())
        return {};
    std::vector<Prefix> frontier{{0., {request.start}}};
    for (unsigned i = 1; i <= count; ++i) {
        const auto section = course.between(course.length() * (i - 1) / count, course.length() * i / count);
        const auto next = section.back();
        Path portals{next};
        if (i < count) {
            const auto direction = course.at(course.length() * i / count).second;
            for (double side : {-90., 90.}) {
                auto point = ::chart::geodesicDirect({next.longitude, next.latitude}, direction + side,
                                                     reaches.front() * .65);
                portals.push_back({point.latitude, point.longitude});
            }
        }
        std::vector<Prefix> following;
        for (double reach : reaches)
            if (following.empty() && !stop.stop_requested())
                following = crossSection(q, storage, request, section, reach, portals, frontier, provisional, stats, stop);
        if (following.empty() || stop.stop_requested() || stats.visibilityTests > 1000000)
            return {};
        frontier = std::move(following);
    }
    return std::move(frontier.front().path);
}

void add(RoutingStatistics &total, const RoutingStatistics &part) {
    total.graphVertices += part.graphVertices;
    total.visibilityTests += part.visibilityTests;
    total.regions += part.regions;
    total.validationPasses += part.validationPasses;
    total.searchExpansions += part.searchExpansions;
    total.meshTriangles += part.meshTriangles;
}

// The nearest position in open water that passes the check of a required one.
std::optional<GeoPosition> nearbyWater(Queries &q, const RoutingRequest &request, GeoPosition from, Planner *planner,
                                       RoutingStatistics &stats, std::stop_token stop) {
    const auto usable = [&](GeoPosition at) {
        ++stats.validationPasses;
        return validate(q, {at, at}, request.vessel, stop, &request, true).hasValidatedRoute();
    };
    constexpr double farthest = 4000;
    if (planner) {
        for (const auto at : planner->nearby(from, farthest))
            if (usable(at))
                return at;
        return {};
    }
    const std::array here{from, from};
    for (double reach : {1000., farthest}) {
        if (stop.stop_requested() || radius(request.vessel) * 4 >= reach)
            continue;
        const auto survey = q.provisionalEvidence(here, reach, stop, request.dataPolicy);
        Graph graph;
        if (!survey || !graph.build(survey.value(), here, request.vessel,
                                    request.accountForTides && request.conditions ? &*request.conditions : nullptr, reach,
                                    RoutingMode::shortestDistance, 0, stop))
            continue;
        for (const auto at : graph.nearest(stop))
            if (usable(at))
                return at;
    }
    return {};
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
    const bool sectioned = request.mode == RoutingMode::balanced || request.mode == RoutingMode::shortestDistance;
    const bool single = request.alternatives == 1 && sectioned;
    // Maps of the charted water show most passages without a survey of them.
    std::optional<Planner> planner;
    if (single && valid(profile) && (!request.accountForTides || request.conditions))
        planner.emplace(q, request, points, stop);
    const bool mapped = planner && planner->usable();
    unsigned passes = 0;
    auto endpoints = [&]() -> std::optional<RoutingResult> {
        std::optional<RoutingResult> blocked;
        bool sketch = preflight;
        for (size_t i = 0; i < points.size(); ++i) {
            ++passes;
            // A zero-length native corridor has the same metric cap as
            // either end of a moving leg. Search cannot move these points.
            auto cap = validate(q, {points[i], points[i]}, profile, stop, &request, true);
            if (cap.hasValidatedRoute())
                continue;
            // Only offer a map sketch for operational conditions or a
            // potential conflict with a generalized NOAA overview. Never
            // treat these as resolved or override detailed shoals or land.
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
            // A berth or an anchorage in shoal water is often a little way
            // from water that qualifies.
            cap.statistics.validationPasses = 0;
            const auto closest = nearbyWater(q, request, points[i], mapped ? &*planner : nullptr, cap.statistics, stop);
            passes += cap.statistics.validationPasses;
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
        if (blocked) {
            blocked->statistics.validationPasses = passes;
            if (sketch && !stop.stop_requested())
                gridRoute(q, request, blocked->statistics, stop, &blocked->unverifiedSketch);
        }
        return blocked;
    };
    if (preflight && !mapped)
        if (auto blocked = endpoints())
            return std::move(*blocked);
    RoutingResult report;
    std::vector<Conflict> conflicts;
    const auto straight = [&] {
        ++passes;
        conflicts.clear();
        report = validate(q, points, profile, stop, &request, false, &storage, false, mapped ? &conflicts : nullptr);
    };
    const bool direct = !mapped || planner->direct();
    if (direct)
        straight();
    // A short straight line may already clear a side span. Try a local
    // detour before accepting it, and retain it if the main opening is
    // inaccessible or would lead to a lower clearance elsewhere.
    if (report.hasValidatedRoute() && request.mode == RoutingMode::balanced && request.alternatives == 1 &&
        points.size() == 2 && report.preferred().distanceNauticalMiles <= 10 && !stop.stop_requested() &&
        std::ranges::any_of(report.preferred().crossings, [](const auto &c) { return c.feature.type == "BRIDGE"; })) {
        constexpr double reach = 1000.;
        auto survey = q.provisionalEvidence(points, reach, stop, request.dataPolicy);
        Graph graph;
        graph.visibilityVertexBudget = request.visibilityVertexBudget;
        graph.edgeBudget = request.edgeBudget;
        if (survey && survey.value().complete &&
            graph.build(survey.value(), points, profile, request.accountForTides ? &*request.conditions : nullptr,
                        reach, request.mode, request.channelWeight, stop, Graph::Window::preferHigherSpan) &&
            graph.preferredSpan) {
            auto path = graph.search(points.front(), points.back(), request, stop);
            if (path.size() > 2) {
                ++passes;
                auto checked = validate(q, path, profile, stop, &request);
                if (checked.hasValidatedRoute() && !checked.preferred().crossings.empty() &&
                    checked.preferred().minimumOverheadClearanceMeters > report.preferred().minimumOverheadClearanceMeters)
                    report = std::move(checked);
            }
            report.statistics.graphVertices = graph.vertices.points.size();
            report.statistics.visibilityTests = graph.tests;
            report.statistics.searchExpansions = graph.expansions;
            report.statistics.regions = 1;
        }
    }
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
    RoutingStatistics stats;
    bool disconnectedTracks = false;
    const auto noWay = [&] {
        report.status = RouteStatus::searchLimitReached;
        // The other issues concern the direct line only.
        RouteIssue summary{report.status, "No way around found. Add a point where you would pass", {}};
        if (disconnectedTracks)
            summary.reason = "No connected charted track found. Check shorter legs and add via points";
        if (!report.issues.empty())
            summary.position = report.issues.front().position;
        report.issues.insert(report.issues.begin(), std::move(summary));
    };
    const auto complete = [&](RoutingResult result) {
        result.statistics = stats;
        result.statistics.validationPasses += passes;
        result.statistics.searchExpansions += planner->expansions();
        result.statistics.visibilityTests += planner->legs();
        return result;
    };
    // A passage along connected charted tracks.
    const auto tracked = [&]() -> std::optional<RoutingResult> {
        auto track = recommendedTrack(q, request, stop);
        disconnectedTracks = track.disconnected;
        if (track.points.size() < 3 || stop.stop_requested())
            return {};
        ++passes;
        auto checked = validate(q, track.points, profile, stop, &request);
        if (!checked.hasValidatedRoute())
            return {};
        return checked;
    };
    const auto lacksInputs = [](const RoutingResult &result) {
        // A missing crossing observation blocks that feature, not every path.
        return result.status == RouteStatus::missingEnvironmentalData &&
               std::ranges::any_of(result.issues, [](const RouteIssue &i) { return !i.feature; });
    };
    // Propose a passage, check it, and avoid what the check finds. Nothing if
    // that does not settle whether there is one.
    const auto planned = [&]() -> std::optional<RoutingResult> {
        if (direct && !planner->learn(conflicts))
            return {};
        if (points.size() == 2 && request.mode == RoutingMode::balanced)
            if (auto result = tracked())
                return result;
        constexpr int rounds = 12;
        for (int round = 0; round < rounds && !stop.stop_requested(); ++round) {
            Path path;
            const auto outcome = planner->propose(path);
            if (stop.stop_requested() || outcome == Planner::Outcome::unsettled)
                return {};
            if (outcome == Planner::Outcome::unreachable) {
                if (auto blocked = endpoints())
                    return blocked;
                if (!direct)
                    straight();
                if (!report.hasValidatedRoute())
                    noWay();
                return report;
            }
            ++stats.regions;
            progress(.1 + .8 * round / rounds);
            ++passes;
            conflicts.clear();
            auto checked = validate(q, path, profile, stop, &request, false, nullptr, false, &conflicts);
            if (checked.hasValidatedRoute())
                return checked;
            if (lacksInputs(checked) || !planner->learn(conflicts))
                return {};
        }
        return {};
    };
    if (mapped && !report.hasValidatedRoute() && !lacksInputs(report) && !stop.stop_requested()) {
        if (auto result = planned())
            return complete(std::move(*result));
        if (!direct)
            straight();
    }
    const bool preferUnscheduled = request.mode == RoutingMode::avoidOpeningBridges ||
        request.mode == RoutingMode::avoidLocks || request.mode == RoutingMode::minimumWaitingTime;
    const bool optimize = preferUnscheduled ||
        request.mode == RoutingMode::preferredChannels || request.mode == RoutingMode::greatestClearance;
    if (lacksInputs(report) || report.status == RouteStatus::failed || !valid(profile) || stop.stop_requested() ||
        (report.hasValidatedRoute() && !optimize && request.alternatives == 1)) {
        report.statistics.validationPasses = passes;
        return report;
    }
    if ((mapped || !preflight) && !report.hasValidatedRoute())
        if (auto blocked = endpoints())
            return std::move(*blocked);
    stats.validationPasses = passes;
    if (!mapped && !report.hasValidatedRoute() && points.size() == 2 && request.alternatives == 1 &&
        (request.mode == RoutingMode::balanced || request.mode == RoutingMode::preferredChannels) &&
        std::ranges::any_of(report.sources, scaledChart))
        if (auto result = tracked()) {
            stats.validationPasses = passes;
            result->statistics = stats;
            return std::move(*result);
        }
    // Water between two distant places can lead far away from the line
    // between them. One search window cannot hold all of it.
    constexpr double longLeg = 18520, narrowWindow = 1000;
    const bool distant = std::ranges::adjacent_find(points, [](GeoPosition a, GeoPosition b) {
        return Course({a, b}).length() > longLeg;
    }) != points.end();
    // Each leg between required stops on its own, then the whole passage.
    const auto legwise = [&]() -> std::optional<RoutingResult> {
        Path path{points.front()};
        for (size_t i = 1; i < points.size() && !stop.stop_requested(); ++i) {
            auto leg = request;
            leg.via.clear();
            leg.start = points[i - 1];
            leg.destination = points[i];
            auto part = calculate(q, storage, leg, stop, progress);
            add(stats, part.statistics);
            if (!part.hasValidatedRoute()) {
                for (auto &issue : part.issues)
                    if (issue.leg)
                        issue.leg = i - 1;
                part.statistics = stats;
                return part;
            }
            const auto &found = part.preferred().waypoints;
            path.insert(path.end(), found.begin() + 1, found.end());
        }
        ++stats.validationPasses;
        auto whole = validate(q, path, profile, stop, &request);
        if (!whole.hasValidatedRoute())
            return {};
        whole.statistics = stats;
        return whole;
    };
    const auto follow = [&](const Course &course, std::initializer_list<double> reaches, bool provisional) {
        auto path = regionalPath(q, storage, request, course, reaches, provisional, stats, stop);
        if (path.empty() || stop.stop_requested())
            return false;
        ++stats.validationPasses;
        auto result = validate(q, path, profile, stop, &request);
        if (!result.hasValidatedRoute())
            return false;
        result.statistics = stats;
        report = std::move(result);
        return true;
    };
    // Let the charts suggest a course and search along it. Once they could be
    // drawn, a wider window over the same water has nothing to add.
    const auto suggested = [&] {
        const double length = Course(points).length();
        bool drawn = false;
        for (double margin : {.35 * length + 20000, length + 60000}) {
            const auto rough = roughCourse(q, request, margin, stop);
            if (!rough)
                continue;
            drawn = true;
            if (rough->size() < 2)
                continue;
            if (sectioned)
                for (bool provisional : {true, false})
                    if (follow(Course(*rough), {1000., 3000.}, provisional))
                        return true;
            return sectioned;
        }
        return drawn;
    };
    std::optional<bool> sketched;
    if (!report.hasValidatedRoute() && regional) {
        // A broad grid merges the scales. On overlapping NOAA charts it
        // can spend two full corridor checks on shortcuts across shoals.
        // Try the scale-aware course first and keep the grid as fallback.
        if (std::ranges::any_of(report.sources, overviewChart)) {
            sketched = suggested();
            if (report.hasValidatedRoute())
                return report;
        }
        if (auto result = gridRoute(q, request, stats, stop))
            return std::move(*result);
    }
    if (!report.hasValidatedRoute() && single && distant) {
        if (!request.via.empty()) {
            if (auto result = legwise())
                return std::move(*result);
        } else {
            if (!sketched)
                sketched = suggested();
            const Course straight(points);
            for (double reach : {narrowWindow, 5000., 20000.})
                if (report.hasValidatedRoute() || (*sketched && reach > narrowWindow) || follow(straight, {reach}, false))
                    break;
            if (report.hasValidatedRoute())
                return report;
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
        if (reach > narrowWindow && !report.hasValidatedRoute()) {
            if (request.via.empty()) {
                if (!sketched)
                    sketched = suggested();
                // One more window can show alternatives to a short passage.
                if (*sketched && (single || distant || !report.hasValidatedRoute()))
                    break;
            } else if (single) {
                if (!distant)
                    if (auto result = legwise())
                        return std::move(*result);
                break;
            }
        }
        std::vector<Graph> graphs(points.size() - 1);
        bool ready = true;
        for (size_t i = 0; i < graphs.size(); ++i) {
            if (stop.stop_requested())
                return report;
            ++stats.regions;
            auto survey = q.routingEvidence(std::span(points).subspan(i, 2), reach, stop, request.dataPolicy);
            graphs[i].visibilityVertexBudget = request.visibilityVertexBudget;
            graphs[i].edgeBudget = request.edgeBudget;
            if (!survey ||
                !graphs[i].build(survey.value(), std::span(points).subspan(i, 2), profile,
                                 request.accountForTides && request.conditions ? &*request.conditions : nullptr, reach,
                                 request.mode, request.channelWeight, stop, Graph::Window::fixedEndpoints)) {
                ready = false;
                break;
            }
            graphs[i].triangulate = [&storage, stop, data = std::make_shared<Observations>(std::move(survey).value())](
                                        Mesh &mesh) { (void)prepareGeometry(*data, storage, stop, &mesh); };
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
    // Alternatives between required stops need one window for each leg.
    if (!report.hasValidatedRoute() && request.alternatives > 1 && sectioned && !request.via.empty() &&
        !stop.stop_requested()) {
        auto one = request;
        one.alternatives = 1;
        auto result = calculate(q, storage, one, stop, progress);
        add(result.statistics, stats);
        return result;
    }
    if (!report.hasValidatedRoute())
        noWay();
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
