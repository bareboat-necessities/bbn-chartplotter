#include "internal.hpp"
#include <chart_api/chart/coordinates.hpp>
#include <algorithm>
#include <cmath>
#include <set>

namespace chart_api::chart {
namespace {
bool validPoint(GeoPosition p) { return std::abs(p.latitude) <= 90 && std::abs(p.longitude) <= 180; }
Error invalidEdit() { return {ErrorCode::invalidArgument, "Invalid waypoint or route edit"}; }
} // namespace

void RouteEditor::refresh() {
    coordinates.clear();
    for (const auto &p : current.points)
        coordinates.push_back(p.position);
}
Result<void> RouteEditor::apply(RouteDraft draft) {
    if (draft.points.size() > 2048 || draft.name.size() > 256)
        return invalidEdit();
    std::set<std::uint64_t> ids;
    auto next = nextId;
    for (auto &p : draft.points) {
        if (!validPoint(p.position) || !(p.arrivalRadiusMeters > 0 && p.arrivalRadiusMeters <= 10000) ||
            p.name.size() > 256 || p.symbol.size() > 256 || p.mark.size() > 256 || p.id >= INT64_MAX ||
            (p.id && !ids.insert(p.id).second))
            return invalidEdit();
        next = std::max(next, p.id + 1);
        if (p.stop)
            p.generated = false;
    }
    for (auto &p : draft.points)
        if (!p.id) {
            if (next >= INT64_MAX)
                return invalidEdit();
            p.id = next++;
        }
    if (draft == current)
        return {};
    if (past.size() == 64)
        past.erase(past.begin());
    past.push_back(std::move(current));
    current = std::move(draft);
    nextId = next;
    future.clear();
    refresh();
    return {};
}
Result<void> RouteEditor::replace(Points points) {
    if (points == coordinates)
        return {};
    RouteDraft draft;
    for (auto p : points)
        draft.points.push_back({p});
    return apply(std::move(draft));
}
Result<void> RouteEditor::insert(std::size_t i, GeoPosition p) {
    if (i > coordinates.size())
        return invalidEdit();
    auto copy = current;
    copy.points.insert(copy.points.begin() + i, RoutePoint{p});
    return apply(std::move(copy));
}
Result<void> RouteEditor::move(std::size_t i, GeoPosition p) {
    if (i >= coordinates.size())
        return invalidEdit();
    auto copy = current;
    copy.points[i].position = p;
    copy.points[i].generated = false;
    copy.points[i].mark.clear();
    return apply(std::move(copy));
}
Result<void> RouteEditor::reorder(std::size_t i, std::size_t j) {
    if (i >= coordinates.size() || j >= coordinates.size())
        return invalidEdit();
    auto copy = current;
    copy.points.erase(copy.points.begin() + i);
    copy.points.insert(copy.points.begin() + j, current.points[i]);
    copy.points[j].generated = false;
    return apply(std::move(copy));
}
Result<void> RouteEditor::erase(std::size_t i) {
    if (i >= coordinates.size())
        return invalidEdit();
    auto copy = current;
    copy.points.erase(copy.points.begin() + i);
    return apply(std::move(copy));
}
Result<void> RouteEditor::reverse() {
    auto copy = current;
    std::ranges::reverse(copy.points);
    return apply(std::move(copy));
}
Result<RouteDraft> RouteEditor::splitDraft(std::size_t i) {
    if (!i || coordinates.size() < 3 || i >= coordinates.size() - 1)
        return invalidEdit();
    auto copy = current;
    RouteDraft tail{"", {copy.points.begin() + i, copy.points.end()}};
    copy.points.resize(i + 1);
    auto saved = apply(std::move(copy));
    if (!saved)
        return saved.error();
    return tail;
}
Result<RouteEditor::Points> RouteEditor::split(std::size_t i) {
    auto tail = splitDraft(i);
    if (!tail)
        return tail.error();
    Points points;
    for (const auto &p : tail.value().points)
        points.push_back(p.position);
    return points;
}
Result<void> RouteEditor::append(const RouteDraft &next) {
    if (next.points.empty() || next.points.size() > 2048)
        return invalidEdit();
    auto copy = current;
    std::set<std::uint64_t> used;
    for (const auto &p : copy.points)
        used.insert(p.id);
    for (auto &point : next.points) {
        if (&point == &next.points.front() && !coordinates.empty() && coordinates.back() == point.position)
            continue;
        auto &p = copy.points.emplace_back(point);
        if (!used.insert(p.id).second)
            p.id = 0;
    }
    return apply(std::move(copy));
}
Result<void> RouteEditor::join(std::span<const GeoPosition> next) {
    RouteDraft draft;
    for (auto p : next)
        draft.points.push_back({p});
    return append(draft);
}
Result<void> RouteEditor::accept(std::span<const GeoPosition> path, std::optional<std::size_t> leg) {
    if (path.size() < 2 || coordinates.size() < 2 || (leg && *leg >= coordinates.size() - 1))
        return invalidEdit();
    auto first = leg.value_or(0), last = leg ? first + 1 : coordinates.size() - 1;
    if (path.front() != coordinates[first] || path.back() != coordinates[last])
        return invalidEdit();
    auto copy = current;
    copy.points.resize(first + 1);
    auto required = first + 1;
    for (auto p : path.subspan(1, path.size() - 2)) {
        while (required < last && current.points[required].generated)
            ++required;
        if (required < last && coordinates[required] == p)
            copy.points.push_back(current.points[required++]);
        else
            copy.points.push_back({.position = p, .generated = true});
    }
    for (; required < last; ++required)
        if (!current.points[required].generated)
            return invalidEdit();
    copy.points.insert(copy.points.end(), current.points.begin() + last, current.points.end());
    return apply(std::move(copy));
}
bool RouteEditor::undo() {
    if (past.empty())
        return false;
    future.push_back(std::move(current));
    current = std::move(past.back());
    past.pop_back();
    refresh();
    return true;
}
bool RouteEditor::redo() {
    if (future.empty())
        return false;
    past.push_back(std::move(current));
    current = std::move(future.back());
    future.pop_back();
    refresh();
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
} // namespace chart_api::chart
