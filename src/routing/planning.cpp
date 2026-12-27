#include "internal.hpp"
#include <bbn/chart/coordinates.hpp>
#include <algorithm>
#include <cmath>

namespace bbn::chart {
namespace {
bool validPoint(GeoPosition p) { return std::abs(p.latitude) <= 90 && std::abs(p.longitude) <= 180; }
Error invalidEdit() { return {ErrorCode::invalidArgument, "Invalid waypoint or route edit"}; }
} // namespace

Result<void> RouteEditor::replace(Points points) {
    if (points.size() > 2048 || !std::ranges::all_of(points, validPoint))
        return invalidEdit();
    if (points == current)
        return {};
    if (past.size() == 64)
        past.erase(past.begin());
    past.push_back(std::move(current));
    current = std::move(points);
    future.clear();
    return {};
}
Result<void> RouteEditor::insert(std::size_t index, GeoPosition point) {
    if (index > current.size())
        return invalidEdit();
    auto copy = current;
    copy.insert(copy.begin() + index, point);
    return replace(std::move(copy));
}
Result<void> RouteEditor::erase(std::size_t index) {
    if (index >= current.size())
        return invalidEdit();
    auto copy = current;
    copy.erase(copy.begin() + index);
    return replace(std::move(copy));
}
Result<void> RouteEditor::reverse() {
    auto copy = current;
    std::ranges::reverse(copy);
    return replace(std::move(copy));
}
Result<RouteEditor::Points> RouteEditor::split(std::size_t index) {
    if (!index || index >= current.size() || index + 1 == current.size())
        return invalidEdit();
    Points tail(current.begin() + index, current.end());
    auto changed = replace(Points(current.begin(), current.begin() + index + 1));
    if (!changed)
        return changed.error();
    return tail;
}
Result<void> RouteEditor::join(std::span<const GeoPosition> next) {
    if (next.empty() || next.size() > 2048)
        return invalidEdit();
    auto copy = current;
    if (!copy.empty() && copy.back() == next.front())
        next = next.subspan(1);
    copy.insert(copy.end(), next.begin(), next.end());
    return replace(std::move(copy));
}
bool RouteEditor::undo() {
    if (past.empty())
        return false;
    future.push_back(std::move(current));
    current = std::move(past.back());
    past.pop_back();
    return true;
}
bool RouteEditor::redo() {
    if (future.empty())
        return false;
    past.push_back(std::move(current));
    current = std::move(future.back());
    future.pop_back();
    return true;
}
Result<RoutingEstimate> Routing::estimate(const RoutingRequest &input) const {
    auto r = input;
    if (auto resolved = resolveProfile(r); !resolved)
        return resolved.error();
    if (!routing::valid(r.vessel) || r.via.size() > 32 || !validPoint(r.start) || !validPoint(r.destination) ||
        !std::ranges::all_of(r.via, validPoint))
        return Error{ErrorCode::invalidArgument, "Invalid itinerary or vessel"};
    RoutingEstimate estimate{0, routing::radius(r.vessel), {}};
    auto previous = r.start;
    auto add = [&](GeoPosition point) {
        estimate.directNauticalMiles +=
            ::chart::geodesicInverse({previous.longitude, previous.latitude}, {point.longitude, point.latitude})
                .distanceMetres /
            1852.;
        previous = point;
    };
    for (auto p : r.via)
        add(p);
    add(r.destination);
    if (auto speed = r.vessel.cruisingSpeedKnots) {
        auto seconds = 3600 * estimate.directNauticalMiles / *speed;
        if (!(*speed > 0 && std::isfinite(*speed) && seconds < 366 * 86400.))
            return Error{ErrorCode::invalidArgument, "Invalid speed or duration"};
        estimate.stillWaterDuration = std::chrono::seconds(static_cast<long long>(std::ceil(seconds)));
    }
    return estimate;
}

RoutingTask Routing::reachableArea(GeoPosition start, RoutingProfile profile, double range, unsigned directions) const {
    if (profile.requireTides || profile.requireCurrents)
        return {Error{ErrorCode::unavailable, "Reachability requires a passage request with environmental inputs"}, {}};
    if (!routing::valid(profile) || !validPoint(start) || !(range > 0 && range <= 50) || directions < 4 ||
        directions > 64)
        return {Error{ErrorCode::invalidArgument, "Expected a valid origin, vessel, 0-50 NM and 4-64 bearings"}, {}};
    auto data = std::make_shared<RoutingResult>();
    auto op = engine.submit([data, &q = engine.queries(), start, profile, range,
                             directions](std::stop_token stop, const auto &progress) -> Result<void> {
        const auto begin = std::chrono::steady_clock::now();
        data->status = RouteStatus::searchLimitReached;
        for (unsigned i = 0; i < directions; ++i) {
            double lo = 0, hi = range * 1852., distance = hi;
            std::optional<RouteCandidate> best;
            for (unsigned j = 0; j < 10 && (j == 0 || hi - lo > 5); ++j) {
                if (stop.stop_requested())
                    return Error{ErrorCode::cancelled, "Reachability cancelled"};
                auto end = ::chart::geodesicDirect({start.longitude, start.latitude}, 360. * i / directions, distance);
                auto result = routing::validate(q, {start, {end.latitude, end.longitude}}, profile, stop);
                ++data->statistics.validationPasses;
                if (result.hasValidatedRoute()) {
                    best = std::move(result.candidates.front());
                    lo = distance;
                } else {
                    hi = distance;
                    if (j == 0 && !result.issues.empty())
                        data->issues.push_back(std::move(result.issues.front()));
                }
                distance = (lo + hi) / 2;
            }
            if (best) {
                data->status = RouteStatus::validatedCandidate;
                for (const auto &s : best->sources)
                    if (std::ranges::none_of(data->sources, [&](const Source &other) {
                            return s.source == other.source && s.member == other.member &&
                                   s.fingerprint == other.fingerprint;
                        }))
                        data->sources.push_back(s);
                data->candidates.push_back(std::move(*best));
            }
            progress(double(i + 1) / directions);
        }
        data->statistics.elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin);
        return {};
    });
    return track(std::move(op), data);
}
} // namespace bbn::chart
