/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/coordinates.hpp"

#include <geodesic.h>

#include <cmath>
#include <stdexcept>

namespace chart {
namespace {

void validateGeoPoint(GeoPoint point) {
    if (!std::isfinite(point.longitude) || !std::isfinite(point.latitude) || std::abs(point.latitude) > 90.0) {
        throw std::invalid_argument("Invalid WGS84 coordinate");
    }
}

double longitudeDegrees(double value) {
    const auto longitude = std::remainder(value, 360.0);
    return longitude == 180.0 ? -180.0 : longitude;
}

double bearingDegrees(double value) {
    const auto bearing = std::fmod(value, 360.0);
    return bearing < 0.0 ? bearing + 360.0 : bearing;
}

const geod_geodesic& wgs84() {
    static const auto ellipsoid = [] {
        geod_geodesic result;
        geod_init(&result, 6'378'137.0, 1.0 / 298.257223563);
        return result;
    }();
    return ellipsoid;
}

} // namespace

Geodesic geodesicInverse(GeoPoint from, GeoPoint to) {
    validateGeoPoint(from);
    validateGeoPoint(to);
    Geodesic result{};
    geod_inverse(&wgs84(), from.latitude, from.longitude, to.latitude, to.longitude,
                 &result.distanceMetres, &result.initialBearingDegrees, &result.finalBearingDegrees);
    result.initialBearingDegrees = bearingDegrees(result.initialBearingDegrees);
    result.finalBearingDegrees = bearingDegrees(result.finalBearingDegrees);
    return result;
}

GeoPoint geodesicDirect(GeoPoint from, double bearing, double distance) {
    validateGeoPoint(from);
    if (!std::isfinite(bearing) || !std::isfinite(distance)) {
        throw std::invalid_argument("Invalid geodesic bearing or distance");
    }
    GeoPoint result;
    geod_direct(&wgs84(), from.latitude, from.longitude, bearing, distance,
                &result.latitude, &result.longitude, nullptr);
    result.longitude = longitudeDegrees(result.longitude);
    return result;
}

std::vector<GeoPoint> rangeRing(GeoPoint center, double radius, unsigned segments) {
    if (!std::isfinite(radius) || radius <= 0.0 || segments < 3) {
        throw std::invalid_argument("A range ring needs a positive radius and at least three segments");
    }
    std::vector<GeoPoint> points;
    points.reserve(static_cast<std::size_t>(segments) + 1);
    for (unsigned index = 0; index < segments; ++index) {
        points.push_back(geodesicDirect(center, 360.0 * index / segments, radius));
    }
    points.push_back(points.front());
    return points;
}

} // namespace chart
