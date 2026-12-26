/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/coordinates.hpp"

#include <geodesic.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>
#include <queue>
#include <stdexcept>
#include <utility>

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

constexpr double semiMajorAxis = 6'378'137.0;
constexpr double flattening = 1.0 / 298.257223563;

const geod_geodesic& wgs84() {
    static const auto ellipsoid = [] {
        geod_geodesic result;
        geod_init(&result, semiMajorAxis, flattening);
        return result;
    }();
    return ellipsoid;
}

double distanceToSegment(Point point, Point from, Point to) {
    const Point along{to.x - from.x, to.y - from.y};
    const auto length = along.x * along.x + along.y * along.y;
    const auto position = length > 0.0 ?
        std::clamp(((point.x - from.x) * along.x + (point.y - from.y) * along.y) / length, 0.0, 1.0) : 0.0;
    return std::hypot(point.x - from.x - position * along.x, point.y - from.y - position * along.y);
}

// Whether two boxes meet in any copy of the world.
bool meetsWorldCopy(Bounds area, Bounds focus) {
    const auto shift = std::ceil((focus.west - area.east) / worldWidth) * worldWidth;
    return area.west + shift <= focus.east && area.south <= focus.north && area.north >= focus.south;
}

// Northward Mercator distance on the ellipsoid of unit radius.
double isometricLatitude(double latitude) {
    if (std::abs(latitude) == 90.0) return std::copysign(std::numeric_limits<double>::infinity(), latitude);
    const auto radians = latitude * std::numbers::pi / 180.0;
    const auto eccentricity = std::sqrt(flattening * (2.0 - flattening));
    return std::asinh(std::tan(radians)) - eccentricity * std::atanh(eccentricity * std::sin(radians));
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

std::vector<GeoPoint> geodesicPath(GeoPoint from, GeoPoint to, const GeodesicPathOptions& options) {
    if (!(options.tolerance > 0.0) || !(options.maximumStep > 0.0) || options.maximumPoints < 2) {
        throw std::invalid_argument("A geodesic path needs a positive tolerance, a positive step and two points");
    }
    const auto route = geodesicInverse(from, to);
    if (route.distanceMetres == 0.0) return {from};

    // Longitude never turns back along a geodesic. The initial course therefore
    // picks the right copy even for vertices nearly half a world apart.
    const bool eastward = route.initialBearingDegrees < 180.0;
    const auto unwrap = [&](double longitude) {
        auto change = std::remainder(longitude - from.longitude, 360.0);
        if (eastward && change < -90.0) change += 360.0;
        if (!eastward && change > 90.0) change -= 360.0;
        return from.longitude + change;
    };
    struct Vertex {
        GeoPoint geographic;
        Point projected;
    };
    const auto vertex = [&](GeoPoint point) {
        point.longitude = unwrap(point.longitude);
        return Vertex{point, mercator(point.longitude, point.latitude)};
    };
    const auto at = [&](double fraction) {
        return vertex(geodesicDirect(from, route.initialBearingDegrees, route.distanceMetres * fraction));
    };

    struct Span {
        double begin, end;
        Vertex middle;
        unsigned depth;
        double urgency;
        bool operator<(const Span& other) const { return urgency < other.urgency; }
    };
    std::map<double, Vertex> vertices{{0.0, vertex(from)}, {1.0, vertex(to)}};
    std::priority_queue<Span> spans;
    // Sampling can miss the exact peak between two interior points.
    const auto tolerance = options.tolerance * 0.8;
    const auto inspect = [&](double begin, double end, unsigned depth) {
        if (depth >= options.maximumDepth) return;
        const auto& first = vertices.at(begin);
        const auto& last = vertices.at(end);
        Bounds area;
        area.include(first.projected);
        area.include(last.projected);
        const auto beyond = [&](const Vertex& point) {
            const auto side = first.geographic.latitude < 0.0 ? -1.0 : 1.0;
            return point.geographic.latitude * side >= maximumLatitude;
        };
        bool offChart = beyond(first) && beyond(last);
        double error = 0.0;
        Vertex middle{};
        // Off-centre samples also expose a curve that crosses its chord halfway.
        for (const auto fraction : {0.125, 0.25, 0.5, 0.75, 0.875}) {
            const auto sample = at(begin + (end - begin) * fraction);
            if (fraction == 0.5) middle = sample;
            error = std::max(error, distanceToSegment(sample.projected, first.projected, last.projected));
            area.include(sample.projected);
            offChart = offChart && beyond(sample);
        }
        if (offChart) return;
        if (options.focus.valid()) {
            const auto margin = error * 0.25;
            if (!meetsWorldCopy({area.west - margin, area.south - margin, area.east + margin, area.north + margin},
                                options.focus)) return;
        }
        const auto width = std::abs(last.projected.x - first.projected.x);
        if (width > options.maximumStep) error = worldWidth + width;
        else if (error <= tolerance) return;
        spans.push({begin, end, middle, depth, error});
    };

    inspect(0.0, 1.0, 0);
    while (!spans.empty() && vertices.size() < options.maximumPoints) {
        const auto span = spans.top();
        spans.pop();
        const auto middle = (span.begin + span.end) * 0.5;
        vertices.emplace(middle, span.middle);
        inspect(span.begin, middle, span.depth + 1);
        inspect(middle, span.end, span.depth + 1);
    }
    std::vector<GeoPoint> points;
    points.reserve(vertices.size());
    for (const auto& [fraction, point] : vertices) points.push_back(point.geographic);
    return points;
}

std::vector<std::vector<GeoPoint>> geodesicPieces(GeoPoint from, GeoPoint to, const GeodesicPathOptions& options) {
    const auto path = geodesicPath(from, to, options);
    std::vector<std::vector<GeoPoint>> pieces;
    std::vector<GeoPoint> piece;
    const auto finish = [&] {
        if (piece.size() > 1) pieces.push_back(std::move(piece));
        piece.clear();
    };
    const auto offChart = [](GeoPoint point) { return std::abs(point.latitude) >= maximumLatitude; };
    for (std::size_t i = 1; i < path.size(); ++i) {
        // Mercator has nowhere to draw a leg that passes close to a pole.
        if (offChart(path[i - 1]) && offChart(path[i])) {
            finish();
            continue;
        }
        if (!piece.empty() && std::abs(path[i].longitude - piece.front().longitude) * metersPerDegree >
                options.maximumStep) finish();
        if (piece.empty()) piece.push_back(path[i - 1]);
        piece.push_back(path[i]);
    }
    finish();
    return pieces;
}

double rhumbDistance(GeoPoint from, GeoPoint to) {
    validateGeoPoint(from);
    validateGeoPoint(to);
    const auto longitude = std::remainder(to.longitude - from.longitude, 360.0) * std::numbers::pi / 180.0;
    const auto northing = geodesicInverse({0.0, from.latitude}, {0.0, to.latitude}).distanceMetres;
    const auto stretched = std::abs(isometricLatitude(to.latitude) - isometricLatitude(from.latitude));
    // The mean radius of the parallels crossed. On a nearly east-west course the
    // quotient loses all precision, but the parallels then hardly differ. Two
    // positions at one pole have no defined difference and also belong here.
    const auto radius = [&] {
        constexpr double nearlyParallel = 1e-4;
        if (stretched >= nearlyParallel) return northing / stretched;
        const auto latitude = (from.latitude + to.latitude) * 0.5 * std::numbers::pi / 180.0;
        const auto sine = std::sin(latitude);
        return semiMajorAxis * std::cos(latitude) / std::sqrt(1.0 - flattening * (2.0 - flattening) * sine * sine);
    }();
    return std::hypot(northing, radius * longitude);
}

} // namespace chart
