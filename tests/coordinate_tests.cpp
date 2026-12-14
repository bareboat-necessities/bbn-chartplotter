/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/coordinates.hpp"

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
}

void testPanAcrossTerrainModes() {
    using namespace chart;
    constexpr Point viewport{800, 600};
    constexpr Point anchor{310, 250};
    constexpr double tilt = 72;
    // Mouse and one-finger drags use two-axis logical-pixel deltas. Arrow keys
    // use 12% of the shorter viewport dimension along one axis.
    constexpr std::array offsets{Point{37, 100}, Point{-80, -48}, Point{72, 0}, Point{0, -72}};
    const auto panFromAnchor = [&](Navigation& navigation) {
        for (const auto offset : offsets) {
            const auto before = navigation.worldAt(anchor);
            navigation.pan(offset);
            const auto after = navigation.worldAt({anchor.x + offset.x, anchor.y + offset.y});
            expect(close(before.x, after.x) && close(before.y, after.y),
                   "A pan did not keep the chart point under the moved screen position");
        }
    };

    Navigation navigation;
    navigation.restore(View{{1000, 2000}, 150, 31, tilt}, viewport);
    for (const auto tilted : {ReliefPresentation::nautical3d, ReliefPresentation::exploration}) {
        navigation.setReliefStyle(ReliefStyle{.mode = tilted});
        expect(navigation.view().tilt == tilt, "Switching 3D presentation changed the stored tilt");
        panFromAnchor(navigation);
        for (const auto planar : {ReliefPresentation::standard, ReliefPresentation::shaded}) {
            navigation.setReliefStyle(ReliefStyle{.mode = planar});
            expect(navigation.view().tilt == 0, "A planar terrain mode retained a tilted camera");
            panFromAnchor(navigation);
            navigation.setReliefStyle(ReliefStyle{.mode = tilted});
            expect(navigation.view().tilt == tilt, "The 3D view did not restore its tilt after a planar pan");
        }
    }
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
    const View harbor{{0, 0}, 20, 0, 65};
    auto view = harbor;
    view.relief.landExaggeration = 3;
    view.relief.depthExaggeration = 8;
    const ReliefProjection near(view, viewportHeight);
    expect(std::abs(near.landExaggeration - 3) < 0.001 && std::abs(near.depthExaggeration - 8) < 0.001,
           "The near-scale exaggeration moved away from its configured strength");

    view.metersPerPixel = 120;
    const ReliefProjection coastal(view, viewportHeight);
    view.metersPerPixel = 120.1;
    const ReliefProjection next(view, viewportHeight);
    expect(coastal.landExaggeration > near.landExaggeration && coastal.depthExaggeration > near.depthExaggeration &&
           next.landExaggeration > coastal.landExaggeration && next.landExaggeration - coastal.landExaggeration < 0.001,
           "Vertical exaggeration did not increase continuously at coastal scales");

    view.metersPerPixel = 1000;
    const ReliefProjection regional(view, viewportHeight);
    view.metersPerPixel = 30'000;
    const ReliefProjection ocean(view, viewportHeight);
    expect(regional.landExaggeration > near.landExaggeration &&
           ocean.landExaggeration > regional.landExaggeration &&
           regional.depthExaggeration > near.depthExaggeration &&
           ocean.depthExaggeration > regional.depthExaggeration,
           "Overview exaggeration did not increase smoothly with ground scale");
    expect(ocean.height(2000, 0) / view.metersPerPixel > 10 &&
           (ocean.height(-3000, 0) - ocean.height(-5000, 0)) / view.metersPerPixel > 6,
           "The overview scale flattened mountains or seabed ridges");
    expect(ocean.height(100'000, 0) <= ocean.heightLimit && ocean.height(-100'000, 0) >= -ocean.heightLimit,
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

void testVisualReliefProjection() {
    using namespace chart;
    const View view{{worldWidth * 0.5 - 20, 0}, 2.0, 32, 74};
    const auto point = nearestWorldCopy({-worldWidth * 0.5 + 75, 0}, view.center.x);
    const ChartCoordinates coordinates(view, {640, 480}, {1280, 960});
    const auto plane = coordinates.screenAtProjected(point, PixelSpace::framebuffer);
    const auto raised = coordinates.screenAtRelief(point, 12, PixelSpace::framebuffer);
    const auto lowered = coordinates.screenAtRelief(point, -12, PixelSpace::framebuffer);
    expect(close(raised.x, plane.x) && close(lowered.x, plane.x) && raised.y < plane.y && lowered.y > plane.y,
           "Visual heights did not project along the camera's vertical axis at the antimeridian");

    const auto north = toProjected({180.03, 60});
    const ReliefProjection relief(view, 480);
    expect(close(relief.height(12, north.y), 2 * relief.height(12, 0)) &&
           close(relief.height(-3, -north.y), 2 * relief.height(-3, 0)),
           "Relief displacement must use the local Mercator scale on either side of the equator");
    expect(close(relief.height(12, worldWidth), relief.height(12, worldWidth / 2)),
           "A halo beyond the Mercator latitude limit must use the scale at the limit");
    auto broad = view;
    broad.metersPerPixel = worldWidth / 640;
    const ReliefProjection overview(broad, 480);
    const auto polarHeight = overview.height(12, worldWidth / 2);
    expect(polarHeight > overview.height(12, 0) && polarHeight < 2 * overview.height(12, 0),
           "Worldwide relief must bound the latitude distortion of otherwise identical features");
    auto intermediate = view;
    intermediate.metersPerPixel = 8000;
    const ReliefProjection basin(intermediate, 480);
    expect(overview.latitudeWeight < basin.latitudeWeight && basin.latitudeWeight < relief.latitudeWeight,
           "Wide view latitude scaling must transition continuously from harbor to worldwide views");
    const auto northPlane = coordinates.screenAtProjected(north);
    const auto northRelief = coordinates.screenAtRelief(north, 12);
    expect(close(northPlane.y - northRelief.y, relief.height(12, north.y) * relief.sine / view.metersPerPixel),
           "Terrain overlay coordinates must use the same local scale as geometry");
}

} // namespace

int main() {
    try {
        testCamera();
        testPanAcrossTerrainModes();
        testGeodesics();
        testOverviewStretch();
        testPortrayalScale();
        testVisualReliefProjection();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
