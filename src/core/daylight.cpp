/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/daylight.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace chart {

GeoPoint subsolarPoint(UtcTime utc) {
    using namespace std::chrono;
    constexpr double radians = std::numbers::pi / 180.0;
    constexpr UtcTime epoch = sys_days{year{2000} / January / 1} + hours{12};
    const double days = duration<double, std::ratio<86'400>>(utc - epoch).count();
    // Low precision solar coordinates of the Astronomical Almanac, in degrees.
    const double meanLongitude = 280.460 + 0.9856474 * days;
    const double anomaly = (357.528 + 0.9856003 * days) * radians;
    const double longitude = (meanLongitude + 1.915 * std::sin(anomaly) + 0.020 * std::sin(2 * anomaly)) * radians;
    const double obliquity = (23.439 - 0.0000004 * days) * radians;
    const double rightAscension = std::atan2(std::cos(obliquity) * std::sin(longitude), std::cos(longitude)) / radians;
    const double siderealTime = 280.46061837 + 360.98564736629 * days;
    return {std::remainder(rightAscension - siderealTime, 360.0),
            std::asin(std::sin(obliquity) * std::sin(longitude)) / radians};
}

double nightShadowStrength(View view, Point viewport) {
    if (!usesWorldOverview(view, viewport)) return 0;
    // Navigation stops zooming out when this footprint spans the world.
    const auto bounds = viewportBounds(view, viewport);
    const double share = std::max(bounds.east - bounds.west, bounds.north - bounds.south) / worldWidth;
    // The share at the end of the world overview, which rotation changes.
    const double end = share * worldWidth * 0.5 / longestViewEdge(view, viewport);
    return end < 1 ? std::clamp((share - end) / (1 - end), 0.0, 1.0) : 0;
}

} // namespace chart
