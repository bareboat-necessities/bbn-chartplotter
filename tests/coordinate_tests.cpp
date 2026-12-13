/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/coordinates.hpp"
#include "relief/relief_mesh.hpp"

#include <array>
#include <cmath>
#include <iostream>
#include <numbers>
#include <stdexcept>

namespace {

void expect(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

bool close(double a, double b, double tolerance = 1e-8) {
    return std::abs(a - b) < tolerance;
}

void testCamera() {
    using namespace chart;
    const auto centre = toProjected({179.9, 18.0});
    const Point logicalSize{800, 600}, framebufferSize{1600, 1500};
    const GeoPoint geographic{-179.97, 18.1};
    const auto unwrapped = toProjected({180.03, geographic.latitude});
    expect(unwrapped.x > worldWidth * 0.5, "Forward Mercator projection discarded the caller's world copy");
    expect(close(toGeographic(unwrapped).longitude, geographic.longitude),
           "Inverse Mercator projection did not normalize at the antimeridian");

    for (const auto& view : {View{centre, 150, 0, 0}, View{centre, 150, 90, 0},
                            View{centre, 150, -73, 46}, View{centre, 150, 125, 77}}) {
        const ChartCoordinates coordinates(view, logicalSize, framebufferSize);
        const auto pixel = coordinates.screenAtGeo(geographic);
        expect(pixel.x > 0 && pixel.x < logicalSize.x && pixel.y > 0 && pixel.y < logicalSize.y,
               "A nearby point crossed to the wrong world copy");
        const auto framebuffer = coordinates.screenAtGeo(geographic, PixelSpace::framebuffer);
        expect(close(framebuffer.x, pixel.x * 2) && close(framebuffer.y, pixel.y * 2.5),
               "The logical-to-framebuffer transform lost an axis ratio");
        const auto picked = coordinates.geoAtScreen(framebuffer, PixelSpace::framebuffer);
        expect(close(picked.longitude, geographic.longitude) && close(picked.latitude, geographic.latitude),
               "A rotated and tilted HiDPI coordinate did not round trip");

        Navigation navigation;
        navigation.restore(view, logicalSize);
        const auto projected = coordinates.projectedAtScreen(pixel);
        const auto legacy = navigation.worldAt(pixel);
        expect(close(projected.x, legacy.x) && close(projected.y, legacy.y),
               "The input and coordinate service used different view transforms");
    }

    Navigation planar;
    planar.restore(View{{0, 0}, 150, 0, 65}, logicalSize);
    planar.setReliefStyle(ReliefStyle{.mode = ReliefPresentation::shaded});
    const auto before = planar.worldAt({400, 200});
    planar.pan({0, 100});
    const auto after = planar.worldAt({400, 300});
    expect(close(before.x, after.x) && close(before.y, after.y),
           "A top-down drag used the underlying tilted camera");
}

void testGeodesics() {
    using namespace chart;
    const auto equator = geodesicInverse({179.5, 0}, {-179.5, 0});
    expect(close(equator.distanceMetres, 111'319.490793, 0.001) &&
           close(equator.initialBearingDegrees, 90) && close(equator.finalBearingDegrees, 90),
           "Equatorial geodesic used the long way across the antimeridian");
    const auto antipodal = geodesicInverse({0, 0}, {180, 0});
    expect(close(antipodal.distanceMetres, 20'003'931.458625, 0.001),
           "Antipodal geodesic failed on the WGS84 ellipsoid");
    const GeoPoint center{179.8, 76.0};
    constexpr double radius = 50'000.0;
    const auto ring = rangeRing(center, radius, 24);
    expect(ring.size() == 25 && ring.front() == ring.back(), "Range ring was open or used the wrong resolution");
    for (std::size_t i = 0; i < 24; ++i) {
        const auto segment = geodesicInverse(center, ring[i]);
        expect(close(segment.distanceMetres, radius, 1e-5) &&
               close(std::remainder(segment.initialBearingDegrees - 15.0 * i, 360.0), 0, 1e-7),
               "A high-latitude range-ring vertex did not retain its range and bearing");
    }
}

void testOverviewStretch() {
    using namespace chart;
    constexpr double viewportHeight = 800;
    const View harbor{{0, 0}, 120, 0, 65};
    auto view = harbor;
    view.relief.landExaggeration = 3;
    view.relief.depthExaggeration = 8;
    const ReliefProjection near(view, viewportHeight);
    expect(close(near.landExaggeration, 3) && close(near.depthExaggeration, 8),
           "The configured exaggeration changed at close chart scales");

    view.metersPerPixel = 120.1;
    const ReliefProjection onset(view, viewportHeight);
    expect(std::abs(onset.landExaggeration - near.landExaggeration) < 0.001,
           "Vertical exaggeration jumped at the overview threshold");

    view.metersPerPixel = 1000;
    const ReliefProjection regional(view, viewportHeight);
    view.metersPerPixel = 30'000;
    const ReliefProjection ocean(view, viewportHeight);
    expect(regional.landExaggeration > near.landExaggeration &&
           ocean.landExaggeration > regional.landExaggeration &&
           regional.depthExaggeration > near.depthExaggeration &&
           ocean.depthExaggeration > regional.depthExaggeration,
           "Overview exaggeration did not increase smoothly with ground scale");
    expect(ocean.height(2000) / view.metersPerPixel > 10 &&
           (ocean.height(-3000) - ocean.height(-5000)) / view.metersPerPixel > 6,
           "The overview scale flattened mountains or seabed ridges");
    expect(ocean.height(100'000) <= ocean.heightLimit && ocean.height(-100'000) >= -ocean.heightLimit,
           "Overview exaggeration bypassed viewport height bounds");
}

void testPortrayalScale() {
    using namespace chart;
    constexpr std::array centers{GeoPoint{-80.2, 25.8}, GeoPoint{-74.0, 40.7},
                                 GeoPoint{24.9, 60.2}, GeoPoint{25.8, 70.9}};
    constexpr double groundResolution = 50;
    constexpr double scale = groundResolution / 0.00028;
    for (const auto center : centers) {
        const auto projected = toProjected(center);
        const double metresPerPixel = groundResolution / std::cos(center.latitude * std::numbers::pi / 180.0);
        for (const auto& view : {View{projected, metresPerPixel}, View{projected, metresPerPixel, 30, 74}}) {
            expect(close(groundMetresPerPixel(view), groundResolution), "Equivalent ground view changed with latitude or tilt");
            expect(close(displayedScale(view), scale), "ENC scale changed with latitude or tilt");
            expect(close(displayedScale(view, metresPerPixel / 2), scale / 2),
                   "An explicit drawable pixel size did not use its center latitude");
        }
    }
}

chart::ReliefMesh terrain(chart::Point origin, float elevation) {
    chart::ReliefMesh mesh;
    mesh.origin = origin;
    mesh.bounds = {origin.x - 400, origin.y - 400, origin.x + 400, origin.y + 400};
    mesh.minimumElevation = mesh.maximumElevation = elevation;
    mesh.vertices = {{-400, -400, elevation, 0, 0, 1}, {400, -400, elevation, 0, 0, 1},
                     {0, 400, elevation, 0, 0, 1}};
    mesh.indices = {0, 1, 2};
    return mesh;
}

void testTerrainRay() {
    using namespace chart;
    const Point origin{-worldWidth * 0.5 + 75, 0};
    const Point displayed{origin.x + worldWidth, origin.y};
    const View view{{worldWidth * 0.5 - 20, 0}, 2.0, 32, 74};
    const ChartCoordinates coordinates(view, {640, 480}, {1280, 960});
    auto front = terrain(origin, 12);
    const auto back = terrain(origin, 0);
    front.physical = {8, 8, 8};
    front.frame = "fixture-datum";
    const std::array meshes{&back, static_cast<const ReliefMesh*>(&front)};
    const auto pixel = coordinates.screenAtRelief(displayed, 12, PixelSpace::framebuffer);
    const auto plane = coordinates.projectedAtScreen(pixel, PixelSpace::framebuffer);
    expect(std::hypot(plane.x - displayed.x, plane.y - displayed.y) > 50,
           "Plane picking accidentally used displayed terrain elevation");
    const auto hit = coordinates.terrainAtScreen(pixel, meshes, PixelSpace::framebuffer);
    expect(hit && close(hit->projected.x, displayed.x) && close(hit->projected.y, displayed.y),
           "The nearest terrain triangle in the displayed world copy was missed");
    expect(hit->physicalElevationMetres && close(*hit->physicalElevationMetres, 8) &&
           hit->verticalDatum == "fixture-datum" && hit->geo.longitude < -179,
           "Terrain picking returned an exaggerated elevation or lost its datum");
    // A visual triangle spans the original 2x2 bathymetry grid. Its center
    // retains a measured height which the visual vertices cannot represent.
    front.offshoreGrid.width = 5;
    front.offshoreGrid.elevations.assign(25, -4000);
    front.offshoreGrid.elevations[12] = -4030;
    front.physical.assign(3, -4000);
    const auto gridded = coordinates.terrainAtScreen(pixel, meshes, PixelSpace::framebuffer);
    expect(gridded && gridded->physicalElevationMetres && close(*gridded->physicalElevationMetres, -4030),
           "Simplified offshore triangles lost the original bathymetry under the cursor");
    front.offshoreGrid.stitched = true;
    front.physical[0] += 8;
    const auto stitched = coordinates.terrainAtScreen(pixel, meshes, PixelSpace::framebuffer);
    expect(stitched && stitched->physicalElevationMetres && close(*stitched->physicalElevationMetres, -4028),
           "A shared-edge adjustment erased the original interior bathymetry");
    front.physical.clear();
    const auto unknown = coordinates.terrainAtScreen(pixel, meshes, PixelSpace::framebuffer);
    expect(unknown && !unknown->physicalElevationMetres, "Missing terrain elevations were inferred for navigation");
    expect(!coordinates.terrainAtScreen({0, 0}, meshes), "An uncovered screen ray found terrain");
}

} // namespace

int main() {
    try {
        testCamera();
        testGeodesics();
        testOverviewStretch();
        testPortrayalScale();
        testTerrainRay();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
