// Copyright (c) 2026 Mikhail Grushinskiy
#include "internal.hpp"
#include "charts/spatial_metadata.hpp"
#include "enc/chart_observations.hpp"
#include "util/gdal_registration.hpp"
#include <chart_api/chart/coordinates.hpp>
#include <gdal_alg.h>
#include <gdal_priv.h>
#include <ogr_geometry.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <queue>

namespace chart_api::chart::routing {
namespace {
// Proposal only. Raster cells are not observations, and neither proximity
// to a depth area nor a cell-centre test establishes swept hull clearance.
struct Grid {
    int width, height;
    double west, north, dx, dy;
    std::vector<unsigned char> clearance;
    std::unique_ptr<GDALDataset, decltype(&GDALClose)> raster{nullptr, GDALClose};
    size_t tests{};
    std::vector<unsigned char> unknownSpans{};

    static int CPL_STDCALL running(double, const char *, void *data) {
        return !static_cast<std::stop_token *>(data)->stop_requested();
    }

    bool paint(std::vector<OGRGeometryH> &shapes, std::vector<double> &values, std::stop_token stop, bool block) {
        const int band = 1;
        const char *options[]{"ALL_TOUCHED=TRUE", nullptr};
        if (GDALRasterizeGeometries(raster.get(), 1, &band, int(shapes.size()), shapes.data(), nullptr, nullptr,
                                    values.data(), block ? options : nullptr, running, &stop) != CE_None ||
            stop.stop_requested())
            return false;
        clearance.resize(width * height);
        return raster->GetRasterBand(1)->RasterIO(GF_Read, 0, 0, width, height, clearance.data(), width, height,
                                                  GDT_Byte, 0, 0) == CE_None;
    }

    // Retry once with the actual conflicting features from the validator.
    // A bridge, for example, may rule out a much shorter connecting river.
    bool exclude(Queries &q, const RoutingResult &rejected, std::stop_token stop) {
        std::vector<std::unique_ptr<OGRGeometry>> shapes;
        std::vector<OGRGeometryH> blocked;
        size_t bytes{};
        for (const auto &issue : rejected.issues) {
            if (stop.stop_requested() || shapes.size() >= 128)
                break;
            if (!issue.feature)
                continue;
            auto feature = q.feature(*issue.feature, stop);
            if (!feature)
                continue;
            const auto &wkb = feature.value().geometryWkb;
            bytes += wkb.size();
            if (bytes > (8U << 20))
                break;
            OGRGeometry *raw{};
            if (OGRGeometryFactory::createFromWkb(wkb.data(), nullptr, &raw, wkb.size(), wkbVariantIso) != OGRERR_NONE)
                continue;
            shapes.emplace_back(raw);
            blocked.push_back(OGRGeometry::ToHandle(raw));
        }
        std::vector<double> values(blocked.size(), 0.);
        return !blocked.empty() && paint(blocked, values, stop, true);
    }

    int index(GeoPosition p) const { return int((north - p.latitude) / dy) * width + int((p.longitude - west) / dx); }
    GeoPosition centre(int i) const { return {north - (i / width + .5) * dy, west + (i % width + .5) * dx}; }

    bool load(const Stores &stores, const RoutingProfile &vessel, std::stop_token stop) {
        ::chart::registerGdalDrivers();
        auto driver = GetGDALDriverManager()->GetDriverByName("MEM");
        if (!driver)
            return false;
        raster.reset(driver->Create("", width, height, 1, GDT_Byte, nullptr));
        double transform[]{west, dx, 0, north, 0, -dy};
        if (!raster || raster->SetGeoTransform(transform) != CE_None)
            return false;
        const ::chart::FeatureQueryExtent extent{west, north - height * dy, west + width * dx, north};
        const auto required = *vessel.draftMeters + vessel.minimumUnderKeelClearanceMeters +
                              vessel.squatAllowanceMeters + vessel.motionAllowanceMeters +
                              vessel.depthUncertaintyMeters;
        std::vector<std::unique_ptr<OGRGeometry>> shapes;
        std::vector<OGRGeometryH> water, hazards;
        struct Span {
            unsigned scale;
            bool unknown;
            OGRGeometryH geometry;
        };
        std::vector<Span> spans;
        size_t bytes{};
        constexpr std::string_view types[]{"DepthArea",
                                           "DredgedArea",
                                           "LandArea",
                                           "Wreck",
                                           "Obstruction",
                                           "UnderwaterAwashRock",
                                           "Bridge",
                                           "SpanOpening",
                                           "SpanFixed",
                                           "RestrictedArea",
                                           "RestrictedAreaNavigational",
                                           "PylonBridgeSupport",
                                           "ShorelineConstruction",
                                           "Causeway",
                                           "Dam"};
        auto collect = [&](const auto &dataset, const auto &f) {
            const auto &metadata = dataset.metadata;
            bool fixed = false, unknown = false;
            const bool depth = f.type == "DepthArea" || f.type == "DredgedArea";
            // Generalized NOAA shorelines can close an entire river.
            // The validator still sees every installed scale.
            const bool overview = dataset.version.source.starts_with("noaa/") && metadata.compilationScale >= 350000;
            if (overview && (depth || f.type == "LandArea"))
                return true;
            if (depth) {
                auto lower = ::chart::chartNumber(::chart::chartAttribute(f, {"DRVAL1", "depthRangeMinimumValue"}));
                if (!lower || ::chart::chartMetres(*lower, metadata.depthUnits).value_or(-1) < required)
                    return true;
            } else if (f.type == "RestrictedArea" || f.type == "RestrictedAreaNavigational") {
                auto rules = ::chart::chartAttribute(f, {"RESTRN", "restriction"});
                if (!rules || !::chart::encodedObservationCode(&rules->value(),
                                                               [](auto code) { return code == 7 || code == 14; }))
                    return true;
            } else if (f.type == "Bridge" || f.type == "SpanFixed") {
                auto air = ::chart::chartNumber(
                    ::chart::chartAttribute(f, {"VERCLR", "VERCCL", "verticalClearanceFixed.verticalClearanceValue"}));
                auto category = ::chart::chartNumber(::chart::chartAttribute(f, {"CATBRG"}));
                bool high = air && ::chart::chartMetres(*air, metadata.elevationUnits).value_or(-1) >
                                       *vessel.airDraftMeters + vessel.minimumOverheadClearanceMeters +
                                           vessel.heightUncertaintyMeters + vessel.motionAllowanceMeters;
                // A numeric low clearance always goes into hazards.
                fixed = (!air || high) && category == 1 && metadata.compilationScale &&
                        dataset.version.source.starts_with("noaa/");
                unknown = !air;
                if ((!fixed && high) || (unknown && overview))
                    return true;
            }
            bytes += f.geometry.size() + 256;
            if (bytes > (64U << 20))
                return false;
            OGRGeometry *raw{};
            if (OGRGeometryFactory::createFromWkb(f.geometry.data(), nullptr, &raw, f.geometry.size(), wkbVariantIso) !=
                OGRERR_NONE)
                return false;
            shapes.emplace_back(raw);
            if (fixed)
                spans.push_back({metadata.compilationScale, unknown, OGRGeometry::ToHandle(raw)});
            else
                (depth ? water : hazards).push_back(OGRGeometry::ToHandle(raw));
            return true;
        };
        for (auto &store : stores)
            if (!store->visitPlanningFeatures(extent, types, 100000, collect, stop))
                return false;
        if (water.empty() || stop.stop_requested())
            return false;
        // An approach chart can draw the whole bridge without a height
        // while a harbour chart splits it into measured spans. Only the
        // overlapping detail can clear an unknown symbol in this mask.
        // This pass cannot add water, erase hazards or authorize a transit.
        if (!spans.empty()) {
            std::ranges::sort(spans, [](const Span &a, const Span &b) {
                return a.scale != b.scale ? a.scale > b.scale : a.unknown < b.unknown;
            });
            std::vector<OGRGeometryH> bridges;
            std::vector<double> mask;
            for (auto &span : spans) {
                bridges.push_back(span.geometry);
                mask.push_back(span.unknown ? 1. : 0.);
            }
            if (!paint(bridges, mask, stop, true) || raster->GetRasterBand(1)->Fill(0) != CE_None)
                return false;
            unknownSpans = std::move(clearance);
        }
        std::vector<double> values(water.size(), 8.);
        if (!paint(water, values, stop, false))
            return false;
        // Burn even narrow piers and low deck polygons between cell centres.
        values.assign(hazards.size(), 0.);
        return hazards.empty() || paint(hazards, values, stop, true);
    }

    // Distance to dry or unknown cells, capped at eight pixels. Keep a
    // blocked border so all eight neighbours of an open cell are in range.
    void distances() {
        for (int i = 0; i < width * height; ++i) {
            if ((!unknownSpans.empty() && unknownSpans[i]) || i < width || i >= width * (height - 1) ||
                i % width == 0 || i % width == width - 1)
                clearance[i] = 0;
            else if (clearance[i])
                clearance[i] = 1 + std::min<unsigned char>({7, clearance[i - 1], clearance[i - width - 1],
                                                            clearance[i - width], clearance[i - width + 1]});
        }
        for (int i = width * height - width - 1; i >= width; --i)
            if (clearance[i])
                clearance[i] =
                    std::min<int>(clearance[i], 1 + std::min({clearance[i + 1], clearance[i + width - 1],
                                                              clearance[i + width], clearance[i + width + 1]}));
    }

    std::vector<int> search(int start, int goal, const RoutingRequest &request, RoutingStatistics &stats,
                            std::stop_token stop) {
        if (!clearance[start] || !clearance[goal])
            return {};
        // Start at the more confined end of this undirected grid. An
        // open bay otherwise consumes the budget before the search can
        // enter a river. Always validate in the requested direction.
        auto openCells = [&](int i) {
            int count = 0;
            for (int y = std::max(0, i / width - 200); y <= std::min(height - 1, i / width + 200); ++y)
                for (int x = std::max(0, i % width - 200); x <= std::min(width - 1, i % width + 200); ++x)
                    count += clearance[y * width + x] > 0;
            return count;
        };
        bool reverse = openCells(start) > openCells(goal);
        if (reverse)
            std::swap(start, goal);
        using Item = std::pair<unsigned, int>;
        std::priority_queue<Item, std::vector<Item>, std::greater<Item>> queue;
        std::vector<unsigned> cost(clearance.size(), std::numeric_limits<unsigned>::max());
        std::vector<int> previous(clearance.size(), -1);
        cost[start] = 0;
        auto estimate = [&](int i) {
            if (request.algorithm == RoutingAlgorithm::dijkstra)
                return 0;
            int x = std::abs(i % width - goal % width), y = std::abs(i / width - goal / width);
            return 10 * std::max(x, y) + 4 * std::min(x, y);
        };
        queue.emplace(estimate(start), start);
        ++stats.graphVertices;
        while (!queue.empty() && !stop.stop_requested()) {
            auto [score, u] = queue.top();
            queue.pop();
            if (score != cost[u] + estimate(u))
                continue;
            ++stats.searchExpansions;
            if (u == goal) {
                std::vector<int> path;
                for (int v = u; v != -1; v = previous[v])
                    path.push_back(v);
                if (!reverse)
                    std::ranges::reverse(path);
                return path;
            }
            for (int y : {-width, 0, width})
                for (int x : {-1, 0, 1}) {
                    int v = u + x + y;
                    if (v == u || cost[v] <= cost[u] || !clearance[v])
                        continue;
                    // A single pixel can represent a very narrow reach or
                    // a shoreline alias. Strongly prefer a wider connection
                    // while still permitting the sole way into a harbour.
                    int penalty = clearance[v] == 1 && request.mode == RoutingMode::balanced
                                      ? 512
                                      : 24 / (clearance[v] * clearance[v]);
                    unsigned next = cost[u] + (x && y ? 14 : 10) + penalty;
                    if (next >= cost[v])
                        continue;
                    if (++tests > request.edgeBudget)
                        return {};
                    ++stats.visibilityTests;
                    if (x && y && (!clearance[u + x] || !clearance[u + y]))
                        continue;
                    if (previous[v] == -1)
                        ++stats.graphVertices;
                    previous[v] = u;
                    cost[v] = next;
                    queue.emplace(next + estimate(v), v);
                }
        }
        return {};
    }

    bool visible(int a, int b) const {
        int x = a % width, y = a / width, horizontal = b % width - x, vertical = b / width - y;
        int steps = 2 * std::max(std::abs(horizontal), std::abs(vertical));
        for (int i = 1; i < steps; ++i) {
            // An endpoint near a bank should relax the smoothing margin
            // only as the chord approaches it, not along the whole leg.
            int margin = std::min({3, clearance[a] + i / 6, clearance[b] + (steps - i) / 6});
            double t = double(i) / steps;
            if (clearance[int(std::round(y + t * vertical)) * width + int(std::round(x + t * horizontal))] < margin)
                return false;
        }
        return true;
    }
};

std::vector<GeoPosition> simplify(const Grid &grid, const std::vector<int> &path, GeoPosition a, GeoPosition b,
                                  std::stop_token stop) {
    std::vector<GeoPosition> result{a};
    for (size_t i = 0; i + 1 < path.size();) {
        if (stop.stop_requested() || result.size() >= 2048)
            return {};
        size_t j = i + 1;
        // Visibility is not monotonic along a bend. Probe beyond a
        // failed chord to avoid retaining every stair step in a channel.
        for (size_t k = j + 1; k < path.size() && k <= j + 32; ++k)
            if (grid.visible(path[i], path[k]))
                j = k;
        result.push_back(j + 1 == path.size() ? b : grid.centre(path[j]));
        i = j;
    }
    return result;
}
} // namespace

// The magenta line on an ICW chart is a recommended track, not a depth
// assertion. Work from the original chart vertices so a narrow bend cannot
// disappear between pixels. Never join across a break in the charted line.
ChartTrack recommendedTrack(Queries &q, const RoutingRequest &request, std::stop_token stop) try {
    const auto a = request.start, b = request.destination;
    if (std::max(std::abs(a.latitude), std::abs(b.latitude)) > 80 || std::abs(a.longitude - b.longitude) > 180)
        return {};
    auto stores = planningStores(q, request.dataPolicy);
    if (!stores)
        return {};
    const auto pad = std::clamp(std::hypot(a.latitude - b.latitude, a.longitude - b.longitude) * .3, .02, 1.);
    const ::chart::FeatureQueryExtent bounds{std::max(-180., std::min(a.longitude,b.longitude) - pad),
                                             std::min(a.latitude,b.latitude) - pad,
                                             std::min(180., std::max(a.longitude,b.longitude) + pad),
                                             std::max(a.latitude,b.latitude) + pad};
    using Point = std::pair<double, double>;
    using Edge = std::pair<double, Point>;
    std::map<Point, std::vector<Edge>> edges;
    const Point from{a.longitude, a.latitude}, to{b.longitude, b.latitude};
    const double scale = 111320 * std::cos((a.latitude + b.latitude) * std::numbers::pi / 360);
    size_t vertices{};
    const auto collect = [&](const auto &dataset, const auto &f) {
        if (!dataset.version.source.starts_with("noaa/") || dataset.metadata.producer != "550")
            return true;
        if (auto flow = ::chart::chartAttribute(f, {"TRAFIC", "trafficFlow"}); flow && ::chart::chartNumber(flow) != 4)
            return true;
        OGRGeometry *raw{};
        if (f.geometry.empty() ||
            OGRGeometryFactory::createFromWkb(f.geometry.data(), nullptr, &raw, f.geometry.size(), wkbVariantIso) != OGRERR_NONE)
            return false;
        std::unique_ptr<OGRGeometry> shape(raw);
        if (wkbFlatten(shape->getGeometryType()) != wkbLineString)
            return true;
        const auto &line = *shape->toLineString();
        vertices += line.getNumPoints();
        if (vertices > 50000)
            return false;
        for (int i = 1; i < line.getNumPoints(); ++i) {
            const Point u{line.getX(i-1), line.getY(i-1)}, v{line.getX(i), line.getY(i)};
            const double dx = (v.first-u.first)*scale, dy = (v.second-u.second)*111320;
            const auto length = std::hypot(dx, dy);
            if (!(length > 0 && length < 1.e6) || !std::isfinite(u.first) || !std::isfinite(u.second))
                continue;
            edges[u].emplace_back(length, v);
            edges[v].emplace_back(length, u);
            // Only the actual requested endpoints can join a track between
            // vertices. Every connecting chord still needs a corridor check.
            for (auto p : {from, to}) {
                const auto x = (p.first-u.first)*scale, y = (p.second-u.second)*111320;
                const auto t = std::clamp((x*dx + y*dy)/(length*length), 0., 1.);
                if (std::hypot(x-t*dx, y-t*dy) > 30.)
                    continue;
                edges.try_emplace(p);
                for (auto endpoint : {u,v}) {
                    if (p == endpoint)
                        continue;
                    const double cost = std::hypot((p.first-endpoint.first)*scale, (p.second-endpoint.second)*111320);
                    edges[p == from ? p : endpoint].emplace_back(cost, p == from ? endpoint : p);
                }
            }
        }
        return !stop.stop_requested();
    };
    constexpr std::string_view types[]{"RecommendedTrack"};
    for (const auto &store : stores.value())
        if (!store->visitPlanningFeatures(bounds, types, 4096, collect, stop))
            return {};
    if (!edges.contains(from) || !edges.contains(to) || stop.stop_requested())
        return {};
    std::priority_queue<Edge, std::vector<Edge>, std::greater<>> queue;
    std::map<Point, Edge> best;
    best[from] = {0, from};
    queue.emplace(0, from);
    while (!queue.empty() && !stop.stop_requested()) {
        auto [cost, p] = queue.top();
        queue.pop();
        if (p == to)
            break;
        if (cost > best.at(p).first)
            continue;
        for (auto [step, next] : edges[p]) {
            if (best.contains(next) && best.at(next).first <= cost + step)
                continue;
            best[next] = {cost + step, p};
            queue.emplace(cost + step, next);
        }
    }
    if (stop.stop_requested())
        return {};
    if (!best.contains(to))
        return {{}, true};
    ChartTrack track;
    for (auto p = to; p != from; p = best.at(p).second) {
        if (track.points.size() >= 2047)
            return {};
        track.points.push_back({p.second, p.first});
    }
    track.points.push_back(a);
    std::ranges::reverse(track.points);
    return track;
} catch (const std::runtime_error &) {
    return {}; // Optional proposal. Ordinary search still has its own checks.
}

bool regionalRequest(const RoutingRequest &request) {
    auto a = request.start, b = request.destination;
    if (!request.via.empty() || request.alternatives != 1 ||
        (request.mode != RoutingMode::balanced && request.mode != RoutingMode::shortestDistance) ||
        std::abs(a.longitude - b.longitude) > 180 || std::max(std::abs(a.latitude), std::abs(b.latitude)) > 80)
        return false;
    double distance = ::chart::geodesicInverse({a.longitude, a.latitude}, {b.longitude, b.latitude}).distanceMetres;
    // Grid dimensions and the feature budget bound the work independently
    // of distance. Keep the endpoint checks on multistate passages too.
    return distance >= 18 * 1852;
}

std::optional<RoutingResult> gridRoute(Queries &q, const RoutingRequest &request, RoutingStatistics &stats,
                                       std::stop_token stop, std::vector<GeoPosition> *sketch) {
    auto a = request.start, b = request.destination;
    double distance = ::chart::geodesicInverse({a.longitude, a.latitude}, {b.longitude, b.latitude}).distanceMetres;
    // Extend in both directions, including beyond the destination. The
    // nearest connection between two rivers can be well downstream of both.
    double scale = 111320 * std::cos((a.latitude + b.latitude) * std::numbers::pi / 360);
    double pad = std::min(45000., distance * .8);
    double step = std::max(40., (distance + 2 * pad) / 2400);
    Grid grid{int(std::ceil((std::abs(a.longitude - b.longitude) * scale + 2 * pad) / step)),
              int(std::ceil((std::abs(a.latitude - b.latitude) * 111320 + 2 * pad) / step)),
              std::min(a.longitude, b.longitude) - pad / scale,
              std::max(a.latitude, b.latitude) + pad / 111320,
              step / scale,
              step / 111320,
              {}};
    // At most 2500 squared pixels. Even a simple path visiting every
    // pixel costs less than UINT32_MAX including the heuristic.
    if (grid.width > 2500 || grid.height > 2500 || grid.west < -180 || grid.west + grid.width * grid.dx > 180)
        return {};
    ++stats.regions;
    auto stores = planningStores(q, request.dataPolicy);
    if (!stores)
        return {};
    try {
        if (!grid.load(stores.value(), request.vessel, stop))
            return {};
    } catch (const std::runtime_error &) {
        // This optional broad scan can encounter an unrelated unreadable
        // chart. Leave the existing corridor search and its checks intact.
        return {};
    }
    std::vector<GeoPosition> previous;
    for (unsigned attempt = 0; attempt < 2 && !stop.stop_requested(); ++attempt) {
        grid.distances();
        auto path = grid.search(grid.index(a), grid.index(b), request, stats, stop);
        if (path.empty())
            break;
        auto proposal = simplify(grid, path, a, b, stop);
        if (proposal.size() <= 2 || proposal == previous || stop.stop_requested())
            break;
        if (sketch) {
            *sketch = std::move(proposal);
            return {};
        }
        ++stats.validationPasses;
        auto checked = validate(q, proposal, request.vessel, stop, &request);
        if (checked.hasValidatedRoute()) {
            checked.statistics = stats;
            return checked;
        }
        if (attempt || !grid.exclude(q, checked, stop))
            break;
        previous = std::move(proposal);
    }
    return {};
}
} // namespace chart_api::chart::routing
