/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chart_api/chart/drawing.hpp>

#include <cmath>
#include <cstddef>
#include <numbers>
#include <vector>

// Screen boxes run from north-west to south-east in logical pixels, with south as the top.
namespace chart::widgets {

// Neighbouring boxes share an edge, but never a point.
[[nodiscard]] inline bool contains(const Bounds& area, Point point) {
    return point.x >= area.west && point.x < area.east && point.y >= area.south && point.y < area.north;
}

[[nodiscard]] inline OverlayScreenPath rectangle(const Bounds& area, double radius = 0, double mark = 0) {
    return {{{area.west, area.south}, {area.east, area.south}, {area.east, area.north}, {area.west, area.north}},
            true, radius, mark};
}

// Clockwise from the top of the screen.
[[nodiscard]] inline Point polar(Point center, double degrees, double radius) {
    const auto angle = degrees * std::numbers::pi / 180.;
    return {center.x + radius * std::sin(angle), center.y - radius * std::cos(angle)};
}

[[nodiscard]] inline std::vector<Point> circle(Point center, double radius, std::size_t segments) {
    std::vector<Point> points;
    points.reserve(segments);
    for (std::size_t i = 0; i < segments; ++i)
        points.push_back(polar(center, 360. * double(i) / double(segments), radius));
    return points;
}

} // namespace chart::widgets
