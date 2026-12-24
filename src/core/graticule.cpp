/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/graticule.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>
#include <optional>

namespace chart {
namespace {

constexpr auto m = graticuleMinute;
constexpr auto d = graticuleDegree;
// From fine to coarse. Bars stay at one minute, a nautical mile of latitude,
// for as long as they fit.
constexpr std::array intervals{
    GraticuleInterval{10, 5, 1}, GraticuleInterval{20, 10, 2}, GraticuleInterval{50, 10, 5},
    GraticuleInterval{100, 50, 10}, GraticuleInterval{200, 100, 20}, GraticuleInterval{500, 100, 50},
    GraticuleInterval{m, 500, 100}, GraticuleInterval{2 * m, m, 200}, GraticuleInterval{5 * m, m, 500},
    GraticuleInterval{10 * m, 2 * m, m}, GraticuleInterval{20 * m, 5 * m, m}, GraticuleInterval{30 * m, 10 * m, 2 * m},
    GraticuleInterval{d, 10 * m, 5 * m}, GraticuleInterval{2 * d, 30 * m, 10 * m}, GraticuleInterval{5 * d, d, 30 * m},
    GraticuleInterval{10 * d, 2 * d, d}, GraticuleInterval{20 * d, 5 * d, d}, GraticuleInterval{30 * d, 10 * d, 5 * d},
    GraticuleInterval{60 * d, 10 * d, 5 * d}, GraticuleInterval{90 * d, 30 * d, 10 * d},
    GraticuleInterval{180 * d, 30 * d, 10 * d},
};
static_assert(std::ranges::all_of(intervals, [](const auto& entry) {
    return entry.line % entry.bar == 0 && entry.bar % entry.tick == 0 && 360 * d % (2 * entry.bar) == 0;
}));

constexpr std::int64_t divide(std::int64_t value, std::int64_t step) {
    return value / step - (value % step < 0);
}

// Room along a side for a label and a gap, in logical pixels.
constexpr double minimumHorizontalSpacing = 110;
constexpr double minimumVerticalSpacing = 80;

constexpr double angleMetres = worldWidth / (360.0 * d);

double projectedAngle(double angle, GraticuleAxis axis) {
    return axis == GraticuleAxis::longitude ? angle * angleMetres : toProjected({0, angle / d}).y;
}

double angleAt(double projected, GraticuleAxis axis) {
    return axis == GraticuleAxis::longitude ? projected / angleMetres : toGeographic({0, projected}).latitude * d;
}

double along(Point point, GraticuleAxis axis) {
    return axis == GraticuleAxis::longitude ? point.x : point.y;
}

std::optional<std::array<Point, 2>> clip(Point a, Point b, const Bounds& box) {
    double first = 0, last = 1;
    const Point span{b.x - a.x, b.y - a.y};
    const auto cut = [&](double start, double change, double low, double high) {
        if (std::abs(change) < 1e-9) return start >= low && start <= high;
        const auto enter = (low - start) / change, leave = (high - start) / change;
        first = std::max(first, std::min(enter, leave));
        last = std::min(last, std::max(enter, leave));
        return first < last;
    };
    if (!cut(a.x, span.x, box.west, box.east) || !cut(a.y, span.y, box.south, box.north)) return {};
    return std::array{Point{a.x + first * span.x, a.y + first * span.y},
                      Point{a.x + last * span.x, a.y + last * span.y}};
}

} // namespace

GraticuleInterval graticuleInterval(double lengthPerAngle, double minimumSpacing) {
    const auto found = std::ranges::find_if(intervals, [&](const auto& entry) {
        return static_cast<double>(entry.line) * lengthPerAngle >= minimumSpacing;
    });
    return found == intervals.end() ? intervals.back() : *found;
}

std::vector<GraticuleDivision> graticuleDivisions(double lowest, double highest, const GraticuleInterval& interval) {
    std::vector<GraticuleDivision> result;
    if (!(lowest <= highest) || interval.tick <= 0) return result;
    const auto step = static_cast<double>(interval.tick);
    const auto first = static_cast<std::int64_t>(std::ceil(lowest / step));
    const auto last = static_cast<std::int64_t>(std::floor(highest / step));
    if (first > last) return result;
    result.reserve(static_cast<std::size_t>(last - first + 1));
    for (auto index = first; index <= last; ++index) {
        const auto angle = index * interval.tick;
        result.push_back({angle, angle % interval.line == 0 ? GraticuleRank::line :
                                 angle % interval.bar == 0 ? GraticuleRank::bar : GraticuleRank::tick});
    }
    return result;
}

std::vector<std::pair<double, double>> graticuleBars(double lowest, double highest, const GraticuleInterval& interval) {
    std::vector<std::pair<double, double>> result;
    if (!(lowest < highest) || interval.bar <= 0) return result;
    const auto first = divide(static_cast<std::int64_t>(std::floor(lowest)), interval.bar);
    for (auto index = first; static_cast<double>(index * interval.bar) < highest; ++index) {
        if (index % 2 != 0) continue;
        const auto start = std::max(lowest, static_cast<double>(index * interval.bar));
        const auto end = std::min(highest, static_cast<double>((index + 1) * interval.bar));
        if (start < end) result.emplace_back(start, end);
    }
    return result;
}

std::string graticuleLabel(double angle, GraticuleAxis axis, std::int64_t resolution) {
    if (axis == GraticuleAxis::longitude) angle = std::remainder(angle, 360.0 * d);
    const int digits = resolution % m == 0 ? 0 : resolution % 100 == 0 ? 1 : resolution % 10 == 0 ? 2 : 3;
    constexpr std::array units{m, std::int64_t{100}, std::int64_t{10}, std::int64_t{1}};
    const auto unit = units[digits];
    const auto size = std::llround(std::abs(angle) / static_cast<double>(unit)) * unit;
    auto text = std::format("{}°", size / d);
    const auto minutes = size % d;
    if (minutes || resolution % d) {
        text += std::format("{:02}", minutes / m);
        if (digits) text += std::format(".{:0{}}", minutes % m / unit, digits);
        text += "′";
    }
    if (size && !(axis == GraticuleAxis::longitude && size == 180 * d)) {
        text += axis == GraticuleAxis::longitude ? (angle < 0 ? 'W' : 'E') : (angle < 0 ? 'S' : 'N');
    }
    return text;
}

Graticule layoutGraticule(const ChartCoordinates& coordinates, const Bounds& frame) {
    Graticule result;
    if (!(frame.west < frame.east && frame.south < frame.north)) return result;
    const std::array corners{Point{frame.west, frame.south}, Point{frame.east, frame.south},
                             Point{frame.west, frame.north}, Point{frame.east, frame.north}};
    std::array<Point, 4> chart;
    Bounds seen;
    for (std::size_t i = 0; i < corners.size(); ++i) {
        chart[i] = coordinates.projectedAtScreen(corners[i]);
        if (!std::isfinite(chart[i].x) || !std::isfinite(chart[i].y)) return result;
        seen.include(chart[i]);
    }
    // Mercator covers a finite band of latitude. The longitudes repeat.
    constexpr double pole = worldWidth / 2;
    seen.south = std::max(seen.south, -pole);
    seen.north = std::min(seen.north, pole);
    if (!(seen.south < seen.north)) return result;

    const Point across{chart[1].x - chart[0].x, chart[1].y - chart[0].y};
    const auto horizontal = std::abs(across.x) >= std::abs(across.y) ? GraticuleAxis::longitude : GraticuleAxis::latitude;
    const auto interval = [&](GraticuleAxis axis) {
        const bool level = axis == horizontal;
        const auto from = chart[0], to = chart[level ? 1 : 2];
        const auto pixels = level ? frame.east - frame.west : frame.north - frame.south;
        const auto perMetre = pixels / std::abs(along(to, axis) - along(from, axis));
        // Parallels are closest together where the view is nearest the equator.
        const auto nearest = std::clamp(0.0, seen.south, seen.north);
        const auto stretch = axis == GraticuleAxis::latitude ? std::cosh(nearest * 2 * std::numbers::pi / worldWidth) : 1.0;
        return graticuleInterval(perMetre * angleMetres * stretch,
                                 level ? minimumHorizontalSpacing : minimumVerticalSpacing);
    };
    const std::array steps{interval(GraticuleAxis::longitude), interval(GraticuleAxis::latitude)};

    for (const auto axis : {GraticuleAxis::longitude, GraticuleAxis::latitude}) {
        const auto line = steps[static_cast<std::size_t>(axis)].line;
        const bool meridian = axis == GraticuleAxis::longitude;
        const auto low = angleAt(meridian ? seen.west : seen.south, axis);
        const auto high = angleAt(meridian ? seen.east : seen.north, axis);
        for (const auto& entry : graticuleDivisions(low, high, {line, line, line})) {
            const auto at = projectedAngle(static_cast<double>(entry.angle), axis);
            const auto a = coordinates.screenAtProjected(meridian ? Point{at, seen.south} : Point{seen.west, at});
            const auto b = coordinates.screenAtProjected(meridian ? Point{at, seen.north} : Point{seen.east, at});
            if (const auto segment = clip(a, b, frame)) result.lines.push_back(*segment);
        }
    }

    // The view is an affine map, so distances along a side stay proportional.
    constexpr std::array<std::pair<int, int>, 4> ends{{{0, 1}, {0, 2}, {2, 3}, {1, 3}}};
    for (std::size_t side = 0; side < ends.size(); ++side) {
        auto& scale = result.sides[side];
        const bool level = side == Graticule::top || side == Graticule::bottom;
        const bool longitudes = level == (horizontal == GraticuleAxis::longitude);
        scale.axis = longitudes ? GraticuleAxis::longitude : GraticuleAxis::latitude;
        const auto& step = steps[static_cast<std::size_t>(scale.axis)];
        const auto from = along(chart[ends[side].first], scale.axis), to = along(chart[ends[side].second], scale.axis);
        const auto origin = level ? frame.west : frame.south;
        const auto length = level ? frame.east - frame.west : frame.north - frame.south;
        const auto place = [&](double angle) {
            return origin + (projectedAngle(angle, scale.axis) - from) / (to - from) * length;
        };
        auto low = std::min(from, to), high = std::max(from, to);
        if (!longitudes) {
            low = std::max(low, -pole);
            high = std::min(high, pole);
        }
        if (!(low < high)) continue;
        low = angleAt(low, scale.axis);
        high = angleAt(high, scale.axis);
        for (const auto& [start, end] : graticuleBars(low, high, step)) {
            scale.bars.push_back(std::minmax({place(start), place(end)}));
        }
        for (const auto& entry : graticuleDivisions(low, high, step)) {
            const auto angle = static_cast<double>(entry.angle);
            scale.divisions.push_back({place(angle), entry.rank, entry.rank == GraticuleRank::line
                ? graticuleLabel(angle, scale.axis, step.line) : std::string{}});
        }
    }
    return result;
}

} // namespace chart
