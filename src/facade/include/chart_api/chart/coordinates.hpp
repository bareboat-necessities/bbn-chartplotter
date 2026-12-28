/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "camera.hpp"
#include "geographic.hpp"

#include <vector>

namespace chart {

using chart_api::chart::GeoPoint;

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

struct GeodesicPathOptions {
    // Largest distance between the drawn chords and the geodesic, in projected metres.
    double tolerance{1'000};
    // Widest segment in projected metres. Short segments can each take their own world copy.
    double maximumStep{worldWidth / 256};
    // Projected area to refine, in any world copy. An invalid box refines the whole path.
    Bounds focus{};
    std::size_t maximumPoints{1'024};
    unsigned maximumDepth{24};
};

// Shortest WGS84 path as a polyline for the Mercator chart. Longitudes continue
// past 180 degrees instead of wrapping, and identical positions give one vertex.
// When a limit is reached the largest errors have already been refined.
[[nodiscard]] std::vector<GeoPoint> geodesicPath(GeoPoint from, GeoPoint to, const GeodesicPathOptions& options);
// That path for a chart overlay, which draws each part in the one world copy
// nearest the view. Neighbours share a vertex, so a route that leaves one side of
// a world chart continues on the other.
[[nodiscard]] std::vector<std::vector<GeoPoint>> geodesicPieces(GeoPoint from, GeoPoint to,
                                                                const GeodesicPathOptions& options);
// Length on the WGS84 ellipsoid of the line of constant true bearing that takes
// the shorter way in longitude.
[[nodiscard]] double rhumbDistance(GeoPoint from, GeoPoint to);

using chart_api::chart::PixelSpace;

// CPU equivalent of the elevation projection in the terrain shader.
struct ReliefProjection {
    static constexpr double heightLimitFraction = 0.35;

    ReliefProjection(View view, double logicalHeight);
    [[nodiscard]] double height(double surfaceElevationMetres, double projectedNorthing) const;

    double cosine{};
    double sine{};
    double heightLimit{};
    float landExaggeration{};
    float depthExaggeration{};
    double latitudeWeight{};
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
    // Visual projection of a signed, unexaggerated surface elevation.
    [[nodiscard]] Point screenAtRelief(Point projected, double surfaceElevationMetres,
                                      PixelSpace space = PixelSpace::logical) const;

private:
    View view_;
    Point logicalSize_;
    Point framebufferSize_;
    ViewBasis basis_;
    ReliefProjection relief_;
};

} // namespace chart

namespace chart_api::chart {
using ::chart::ChartCoordinates;
using ::chart::GeoPoint;
using ::chart::Geodesic;
using ::chart::GeodesicPathOptions;
using ::chart::geodesicDirect;
using ::chart::geodesicInverse;
using ::chart::geodesicPath;
using ::chart::rhumbDistance;
using ::chart::rangeRing;
using ::chart::toGeographic;
using ::chart::toProjected;
using ::chart::nearestWorldCopy;
using ::chart::groundMetresPerPixel;
using ::chart::displayedScale;
using ::chart::viewportBounds;
}
