/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/coordinates.hpp"
#include "relief/relief_mesh.hpp"

#include <geodesic.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace chart {
namespace {

constexpr double radiansPerDegree = std::numbers::pi / 180.0;
constexpr double mercatorRadius = metersPerDegree / radiansPerDegree;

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

double dot(Point a, Point b) {
    return a.x * b.x + a.y * b.y;
}

Point subtract(Point a, Point b) {
    return {a.x - b.x, a.y - b.y};
}

double cross(Point a, Point b) {
    return a.x * b.y - a.y * b.x;
}

bool validSize(Point size) {
    return std::isfinite(size.x) && std::isfinite(size.y) && size.x > 0.0 && size.y > 0.0;
}

struct TerrainCamera {
    Point center;
    Point right;
    Point forward;
    ReliefProjection projection;

    struct Vertex {
        Point plane;
        double depth;
    };

    // Plane coordinates are in camera metres relative to the view center.
    Vertex at(Point world, double elevation) const {
        const auto relative = subtract(world, center);
        const auto run = dot(relative, forward);
        const auto height = projection.height(elevation);
        return {{dot(relative, right), run * projection.cosine + height * projection.sine},
                run * projection.sine - height * projection.cosine};
    }
};

TerrainCamera terrainCamera(Point center, Point right, const ReliefProjection& relief) {
    return {center, right, {-right.y, right.x}, relief};
}

bool meshCoversRay(const TerrainCamera& camera, const ReliefMesh& mesh, double shift, Point target) {
    Bounds bounds;
    for (const auto x : {mesh.bounds.west, mesh.bounds.east}) {
        for (const auto y : {mesh.bounds.south, mesh.bounds.north}) {
            for (const auto elevation : {mesh.minimumElevation, mesh.maximumElevation}) {
                bounds.include(camera.at({x + shift, y}, elevation).plane);
            }
        }
    }
    return bounds.intersects({target.x, target.y, target.x, target.y});
}

} // namespace

Point toProjected(GeoPoint geographic) {
    validateGeoPoint(geographic);
    const auto projected = mercator(geographic.longitude, geographic.latitude);
    if (!std::isfinite(projected.x)) throw std::invalid_argument("Longitude is outside projected range");
    return projected;
}

GeoPoint toGeographic(Point projected) {
    if (!std::isfinite(projected.x) || !std::isfinite(projected.y)) {
        throw std::invalid_argument("Invalid Web Mercator coordinate");
    }
    const auto northing = std::clamp(projected.y, -worldWidth * 0.5, worldWidth * 0.5);
    const auto longitude = std::remainder(projected.x, worldWidth) / metersPerDegree;
    return {longitudeDegrees(longitude), std::atan(std::sinh(northing / mercatorRadius)) / radiansPerDegree};
}

Point nearestWorldCopy(Point projected, double referenceX) {
    return {referenceX + std::remainder(projected.x - referenceX, worldWidth), projected.y};
}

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

ChartCoordinates::ChartCoordinates(View view, Point logicalSize, Point framebufferSize)
    : view_(view), logicalSize_(logicalSize), framebufferSize_(framebufferSize), basis_(viewBasis(view)),
      relief_(view, logicalSize.y) {
    if (!validSize(logicalSize) || !validSize(framebufferSize) ||
        !std::isfinite(view.center.x) || !std::isfinite(view.center.y) ||
        !std::isfinite(view.metersPerPixel) || view.metersPerPixel <= 0.0 ||
        !std::isfinite(view.rotation) || !std::isfinite(view.tilt) || view.tilt < 0 || view.tilt > maximumViewTilt) {
        throw std::invalid_argument("Invalid chart camera or viewport");
    }
}

Point ChartCoordinates::logicalToFramebuffer(Point pixel) const {
    return {pixel.x * framebufferSize_.x / logicalSize_.x, pixel.y * framebufferSize_.y / logicalSize_.y};
}

Point ChartCoordinates::framebufferToLogical(Point pixel) const {
    return {pixel.x * logicalSize_.x / framebufferSize_.x, pixel.y * logicalSize_.y / framebufferSize_.y};
}

Point ChartCoordinates::projectedAtScreen(Point pixel, PixelSpace space) const {
    if (space == PixelSpace::framebuffer) pixel = framebufferToLogical(pixel);
    return projectedAtLogicalPixel(view_, basis_, logicalSize_, pixel);
}

Point ChartCoordinates::screenAtProjected(Point projected, PixelSpace space) const {
    const auto pixel = logicalPixelAtProjected(view_, basis_, logicalSize_, projected);
    return space == PixelSpace::framebuffer ? logicalToFramebuffer(pixel) : pixel;
}

GeoPoint ChartCoordinates::geoAtScreen(Point pixel, PixelSpace space) const {
    return toGeographic(projectedAtScreen(pixel, space));
}

Point ChartCoordinates::screenAtGeo(GeoPoint geo, PixelSpace space) const {
    return screenAtProjected(nearestWorldCopy(toProjected(geo), view_.center.x), space);
}

ReliefProjection::ReliefProjection(View view, double logicalHeight) {
    const auto angle = view.tilt * radiansPerDegree;
    sine = std::sin(angle);
    cosine = std::cos(angle);
    groundToMercator = std::cosh(view.center.y / mercatorRadius);
    heightLimit = sine > 0.0 ? std::max(1.0, 0.35 * logicalHeight * view.metersPerPixel / sine)
                             : std::numeric_limits<double>::infinity();
}

double ReliefProjection::height(double elevation) const {
    const auto raw = elevation * (elevation < 0.0 ? depthExaggeration : landExaggeration) * groundToMercator;
    const auto linearLimit = heightLimit * 0.5;
    if (std::abs(raw) <= linearLimit) return raw;
    const auto excess = std::abs(raw) - linearLimit;
    return std::copysign(linearLimit - linearLimit * std::expm1(-excess / linearLimit), raw);
}

Point ChartCoordinates::screenAtRelief(Point projected, double elevation, PixelSpace space) const {
    const auto camera = terrainCamera(view_.center, basis_.horizontal, relief_);
    const auto plane = camera.at(projected, elevation).plane;
    const Point pixel{logicalSize_.x * 0.5 + plane.x / view_.metersPerPixel,
                      logicalSize_.y * 0.5 - plane.y / view_.metersPerPixel};
    return space == PixelSpace::framebuffer ? logicalToFramebuffer(pixel) : pixel;
}

std::optional<TerrainHit> ChartCoordinates::terrainAtScreen(Point pixel,
    std::span<const ReliefMesh* const> meshes, PixelSpace space) const {
    if (!usesRelief(view_)) return std::nullopt;
    if (space == PixelSpace::framebuffer) pixel = framebufferToLogical(pixel);
    if (!(pixel.x >= 0 && pixel.x < logicalSize_.x && pixel.y >= 0 && pixel.y < logicalSize_.y)) {
        return std::nullopt;
    }
    const Point target{(pixel.x - logicalSize_.x * 0.5) * view_.metersPerPixel,
                       (logicalSize_.y * 0.5 - pixel.y) * view_.metersPerPixel};
    const auto camera = terrainCamera(view_.center, basis_.horizontal, relief_);
    const ReliefMesh* hitMesh{};
    Point hitProjected;
    std::optional<double> hitElevation;
    double nearestDepth = std::numeric_limits<double>::infinity();
    for (const auto* mesh : meshes) {
        if (!mesh || !mesh->bounds.valid() || mesh->vertices.empty() || mesh->indices.empty()) continue;
        const auto nearestCopy = std::round((view_.center.x - mesh->bounds.center().x) / worldWidth);
        for (int copy = -1; copy <= 1; ++copy) {
            const auto shift = (nearestCopy + copy) * worldWidth;
            if (!meshCoversRay(camera, *mesh, shift, target)) continue;
            const auto world = [&](std::uint32_t index) {
                const auto& vertex = mesh->vertices[index];
                return Point{mesh->origin.x + shift + vertex.x, mesh->origin.y + vertex.y};
            };
            for (std::size_t first = 0; first + 2 < mesh->indices.size(); first += 3) {
                const std::array indices{mesh->indices[first], mesh->indices[first + 1], mesh->indices[first + 2]};
                if (std::ranges::any_of(indices, [&](auto index) { return index >= mesh->vertices.size(); })) continue;
                const auto a = camera.at(world(indices[0]), mesh->vertices[indices[0]].elevation);
                const auto b = camera.at(world(indices[1]), mesh->vertices[indices[1]].elevation);
                const auto c = camera.at(world(indices[2]), mesh->vertices[indices[2]].elevation);
                const auto ab = subtract(b.plane, a.plane);
                const auto ac = subtract(c.plane, a.plane);
                const auto triangle = cross(ab, ac);
                if (!std::isfinite(triangle) || std::abs(triangle) < 1e-10) continue;
                const auto offset = subtract(target, a.plane);
                const auto v = cross(offset, ac) / triangle;
                const auto w = cross(ab, offset) / triangle;
                const auto u = 1.0 - v - w;
                constexpr double edgeTolerance = 1e-9;
                if (std::min({u, v, w}) < -edgeTolerance) continue;
                const auto depth = u * a.depth + v * b.depth + w * c.depth;
                if (!(depth < nearestDepth)) continue;
                nearestDepth = depth;
                hitMesh = mesh;
                const auto wa = world(indices[0]), wb = world(indices[1]), wc = world(indices[2]);
                hitProjected = {u * wa.x + v * wb.x + w * wc.x, u * wa.y + v * wb.y + w * wc.y};
                hitElevation.reset();
                if (mesh->physical.size() == mesh->vertices.size()) {
                    const double physical = u * mesh->physical[indices[0]] +
                                            v * mesh->physical[indices[1]] + w * mesh->physical[indices[2]];
                    if (std::isfinite(physical)) hitElevation = physical;
                }
            }
        }
    }
    if (!hitMesh) return std::nullopt;
    return TerrainHit{toGeographic(hitProjected), hitProjected, hitElevation, hitMesh->frame};
}

} // namespace chart
