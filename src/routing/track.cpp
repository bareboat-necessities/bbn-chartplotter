// Copyright (c) 2026 Mikhail Grushinskiy
#include "internal.hpp"
#include "charts/feature_store.hpp"
#include "charts/spatial_metadata.hpp"
#include <chart_api/chart/coordinates.hpp>
#include <ogr_geometry.h>
#include <algorithm>
#include <cmath>
#include <numbers>
#include <queue>

namespace chart_api::chart::routing {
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
            unsigned ends = 0;
            for (auto p : {from, to}) {
                const auto x = (p.first-u.first)*scale, y = (p.second-u.second)*111320;
                const auto t = std::clamp((x*dx + y*dy)/(length*length), 0., 1.);
                if (std::hypot(x-t*dx, y-t*dy) > 30.)
                    continue;
                edges.try_emplace(p);
                ++ends;
                for (auto endpoint : {u,v}) {
                    if (p == endpoint)
                        continue;
                    const double cost = std::hypot((p.first-endpoint.first)*scale, (p.second-endpoint.second)*111320);
                    edges[p == from ? p : endpoint].emplace_back(cost, p == from ? endpoint : p);
                }
            }
            if (ends == 2)
                edges[from].emplace_back(std::hypot((to.first-from.first)*scale, (to.second-from.second)*111320), to);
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
    for (size_t n = 0; !queue.empty() && !stop.stop_requested(); ++n) {
        if (n && n % 2048 == 0)
            std::this_thread::yield();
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

// Long enough that a sketch helps to divide the trip into shorter ones.
bool regionalRequest(const RoutingRequest &request) {
    auto a = request.start, b = request.destination;
    if (!request.via.empty() || request.alternatives != 1 ||
        (request.mode != RoutingMode::balanced && request.mode != RoutingMode::shortestDistance) ||
        std::abs(a.longitude - b.longitude) > 180 || std::max(std::abs(a.latitude), std::abs(b.latitude)) > 80)
        return false;
    double distance = ::chart::geodesicInverse({a.longitude, a.latitude}, {b.longitude, b.latitude}).distanceMetres;
    return distance >= 18 * 1852;
}
} // namespace chart_api::chart::routing
