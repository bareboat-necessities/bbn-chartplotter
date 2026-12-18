#include "navigation/geography.hpp"
#include <algorithm>
#include <tuple>

namespace chart::navigation {
namespace {
NavigationQuery search(GeoPoint p, double radius, std::string type = {}) {
    NavigationQuery q;
    q.points = {p};
    q.featureClass = std::move(type);
    q.radiusMetres = radius;
    q.kind = radius ? NavigationQueryKind::nearest : NavigationQueryKind::point;
    q.limit = 128;
    q.candidateLimit = 4096;
    return q;
}

bool barrier(const FeatureStore& store, GeoPoint a, GeoPoint b, std::stop_token stop) {
    if (a == b) return false;
    for (auto type : {"LandArea", "Coastline", "LockBasin"}) {
        auto q = search(a, 0, type);
        q.points.push_back(b);
        q.kind = NavigationQueryKind::polyline;
        auto route = queryNavigation(store, q, stop);
        if (!route.matches.empty() || stop.stop_requested()) return true;
    }
    return false;
}
}

Geography geography(const FeatureStore& store, GeoPoint p, double radius, std::stop_token stop) {
    Geography out;
    out.origin = p;
    const auto point = queryNavigation(store, search(p, 0), stop);
    out.coverage = point.coverage;
    out.incomplete = !point.complete() || point.coverage != NavigationCoverageStatus::covered;
    for (const auto& source : point.coverageSources) {
        Depth depth;
        depth.chart = source;
        out.charts.push_back(std::move(depth));
    }
    for (const auto& match : point.matches) {
        for (auto& d : out.charts) {
            if (d.chart.version != match.dataset.version) continue;
            for (const auto& v : match.chartedValues)
                if (v.kind == ChartedValueKind::depthAreaLimits) d.areas.push_back(v);
        }
    }
    const auto nearby = queryNavigation(store, search(p, radius), stop);
    out.incomplete |= !nearby.complete();
    for (const auto& m : nearby.matches) {
        for (auto& d : out.charts) {
            if (d.chart.version != m.dataset.version) continue;
            for (const auto& v : m.chartedValues) {
                if (v.kind == ChartedValueKind::leastDepth || v.kind == ChartedValueKind::reportedDepth)
                    d.hazards.push_back(v);
                if (v.kind != ChartedValueKind::sounding || !v.position || !v.value) continue;
                auto distance = geodesicInverse(p, *v.position).distanceMetres;
                if (distance <= radius)
                    d.soundings.push_back({*v.position, distance, *v.value, v.units, v.datum, v.uncertain});
            }
        }
    }
    for (auto& d : out.charts) {
        std::ranges::sort(d.soundings, [](const auto& a, const auto& b) {
            return std::tie(a.metresAway, a.depth) < std::tie(b.metresAway, b.depth);
        });
        std::vector<Sample> accepted;
        unsigned checks{};
        for (auto& sample : d.soundings) {
            if (stop.stop_requested() || ++checks > 12) { out.incomplete = true; break; }
            if (!accepted.empty()) {
                const auto& first = accepted.front();
                if (sample.position == first.position || sample.units.empty() || sample.datum.empty() ||
                    first.units != sample.units || first.datum != sample.datum) continue;
            }
            if (barrier(store, p, sample.position, stop)) continue;
            accepted.push_back(std::move(sample));
            if (accepted.size() == 2) break;
        }
        d.soundings = std::move(accepted);
        if (!d.soundings.empty())
            d.nearbyMinimum = std::min(d.soundings.front().depth, d.soundings.back().depth);
    }
    out.updated = std::chrono::system_clock::now();
    return out;
}

ShoreResult nearestLand(const FeatureStore& store, GeoPoint p, std::stop_token stop) {
    ShoreResult out;
    out.origin = p;
    const auto center = queryNavigation(store, search(p, 0), stop);
    out.incomplete = !center.complete() || center.coverage != NavigationCoverageStatus::covered;
    const auto rank = [&](const StoredDatasetMetadata& source) {
        const auto scale = source.metadata.compilationScale;
        const bool covers = std::ranges::any_of(center.coverageSources, [&](const auto& c) {
            return c.version == source.version;
        });
        return std::tuple{!covers, source.metadata.cell.starts_with("OSEA"), !scale, scale};
    };
    for (double radius : {250., 1000., 4000., 16000., 64000.}) {
        if (stop.stop_requested()) break;
        for (auto type : {"LandArea", "Coastline"}) {
            auto result = queryNavigation(store, search(p, radius, type), stop);
            out.incomplete |= !result.complete();
            for (const auto& m : result.matches) {
                if (!m.nearestPoint || !m.distanceMetres) continue;
                const auto distance = geodesicInverse(p, *m.nearestPoint);
                if (out.land && std::pair{rank(out.land->source), out.land->metres} <=
                    std::pair{rank(m.dataset), distance.distanceMetres}) continue;
                Land land{*m.nearestPoint, distance.distanceMetres, {}, m.dataset,
                          *m.distanceMetres == 0 && m.feature.type == "LandArea"};
                if (land.metres > 0.001) land.bearingTrue = distance.initialBearingDegrees;
                out.land = std::move(land);
            }
        }
        if (out.land && (center.coverageSources.empty() ||
            std::ranges::none_of(center.coverageSources, [&](const auto& s) {
                return rank(s) < rank(out.land->source);
            }))) break;
    }
    out.incomplete |= stop.stop_requested() || !out.land;
    out.updated = std::chrono::system_clock::now();
    return out;
}
}
