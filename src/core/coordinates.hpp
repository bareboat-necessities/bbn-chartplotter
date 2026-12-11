/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/navigation.hpp"

#include <optional>
#include <span>
#include <string>
#include <vector>

namespace chart {

struct ReliefMesh;

// WGS84 longitude and latitude, in decimal degrees.
struct GeoPoint {
    double longitude{};
    double latitude{};

    bool operator==(const GeoPoint&) const = default;
};

// Web Mercator in metres. Forward projection preserves unwrapped longitude
// and clamps latitude at the Mercator limit. Inverse projection returns
// longitude in [-180, 180) and clamps northing to the projected world.
[[nodiscard]] Point toProjected(GeoPoint geographic);
[[nodiscard]] GeoPoint toGeographic(Point projected);
[[nodiscard]] Point nearestWorldCopy(Point projected, double referenceX);

struct Geodesic {
    double distanceMetres;
    double initialBearingDegrees;
    double finalBearingDegrees; // Forward bearing upon arrival.
};

// WGS84 ellipsoidal geodesics. Bearings are clockwise from true north.
[[nodiscard]] Geodesic geodesicInverse(GeoPoint from, GeoPoint to);
[[nodiscard]] GeoPoint geodesicDirect(GeoPoint from, double bearingDegrees, double distanceMetres);
// Closed ring with segments + 1 vertices, starting at true north.
[[nodiscard]] std::vector<GeoPoint> rangeRing(GeoPoint center, double radiusMetres, unsigned segments = 72);

enum class PixelSpace { logical, framebuffer };

struct TerrainHit {
    GeoPoint geo;
    Point projected; // In the displayed world copy.
    // Interpolated from the datum-referenced source samples where available.
    // Charted shoreline display conventions and exaggeration never enter this value.
    std::optional<double> physicalElevationMetres;
    std::string verticalDatum;
};

// The CPU equivalent of the elevation projection in relief.vert, shared by
// terrain picking and the renderer's culling and shader setup.
struct ReliefProjection {
    static constexpr float landExaggeration = 2.0F;
    static constexpr float depthExaggeration = 12.0F;
    static constexpr double heightLimitFraction = 0.35;

    ReliefProjection(View view, double logicalHeight);
    [[nodiscard]] double height(double surfaceElevationMetres) const;

    double cosine{};
    double sine{};
    double groundToMercator{};
    double heightLimit{};
};

// One camera and viewport snapshot. All screen coordinates start at the
// top-left corner and increase down and to the right.
class ChartCoordinates {
public:
    ChartCoordinates(View view, Point logicalSize, Point framebufferSize);

    [[nodiscard]] Point logicalToFramebuffer(Point pixel) const;
    [[nodiscard]] Point framebufferToLogical(Point pixel) const;
    // Plane coordinates retain their unwrapped world copy. Geographic
    // positions are projected in the world copy nearest the view center.
    [[nodiscard]] Point projectedAtScreen(Point pixel, PixelSpace space = PixelSpace::logical) const;
    [[nodiscard]] Point screenAtProjected(Point projected, PixelSpace space = PixelSpace::logical) const;
    [[nodiscard]] GeoPoint geoAtScreen(Point pixel, PixelSpace space = PixelSpace::logical) const;
    [[nodiscard]] Point screenAtGeo(GeoPoint geo, PixelSpace space = PixelSpace::logical) const;
    // Visual projection of the mesh's signed, unexaggerated surface elevation.
    [[nodiscard]] Point screenAtRelief(Point projected, double surfaceElevationMetres,
                                      PixelSpace space = PixelSpace::logical) const;
    // Closest displayed terrain triangle at the pixel. Supply the meshes for
    // the visible relief pass. Empty where relief is disabled or lacks coverage.
    [[nodiscard]] std::optional<TerrainHit> terrainAtScreen(Point pixel,
        std::span<const ReliefMesh* const> meshes, PixelSpace space = PixelSpace::logical) const;

private:
    View view_;
    Point logicalSize_;
    Point framebufferSize_;
    ViewBasis basis_;
    ReliefProjection relief_;
};

} // namespace chart
