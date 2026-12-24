/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/coordinates.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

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

constexpr double nauticalMile = 1852;

// Furthest a densely sampled geodesic gets from the polyline that draws it.
double pathError(const std::vector<chart::GeoPoint>& path, chart::GeoPoint from, chart::GeoPoint to,
                 double begin = 0, double end = 1) {
    using namespace chart;
    const auto route = geodesicInverse(from, to);
    double worst = 0;
    constexpr int samples = 5'000;
    for (int i = 0; i <= samples; ++i) {
        const auto position = geodesicDirect(from, route.initialBearingDegrees,
                                             route.distanceMetres * (begin + (end - begin) * i / samples));
        if (std::abs(position.latitude) >= maximumLatitude) continue;
        const auto projected = toProjected(position);
        auto nearest = std::numeric_limits<double>::infinity();
        for (std::size_t j = 1; j < path.size(); ++j) {
            const auto a = toProjected(path[j - 1]), b = toProjected(path[j]);
            const auto p = nearestWorldCopy(projected, (a.x + b.x) * .5);
            const Point along{b.x - a.x, b.y - a.y};
            const auto length = along.x * along.x + along.y * along.y;
            const auto t = length > 0 ? std::clamp(((p.x - a.x) * along.x + (p.y - a.y) * along.y) / length, 0., 1.) : 0;
            nearest = std::min(nearest, std::hypot(p.x - a.x - t * along.x, p.y - a.y - t * along.y));
        }
        worst = std::max(worst, nearest);
    }
    return worst;
}

struct Passage {
    chart::GeoPoint from, to;
    double geodesic, initial, arriving, rhumb; // Nautical miles and degrees.
};

// Confirmed with PROJ's geod and, for the rhumb lines, by numerical
// integration of the meridian arc and the isometric latitude.
constexpr Passage passages[]{
    // New York to Lisbon and San Francisco to Tokyo.
    {{-73.80, 40.45}, {-9.35, 38.66}, 2923.942, 69.954, 113.712, 2992.561},
    {{-122.60, 37.80}, {139.75, 35.20}, 4482.740, 302.838, 234.348, 4725.567},
};

void testPassages() {
    using namespace chart;
    for (const auto& passage : passages) {
        const auto route = geodesicInverse(passage.from, passage.to);
        expect(close(route.distanceMetres / nauticalMile, passage.geodesic, .001) &&
               close(route.initialBearingDegrees, passage.initial, .001) &&
               close(route.finalBearingDegrees, passage.arriving, .001), "A reference geodesic changed");
        expect(close(rhumbDistance(passage.from, passage.to) / nauticalMile, passage.rhumb, .001) &&
               close(rhumbDistance(passage.to, passage.from) / nauticalMile, passage.rhumb, .001),
               "A reference rhumb line changed");
    }
}

void testRhumbEdges() {
    using namespace chart;
    expect(rhumbDistance({12, 34}, {12, 34}) == 0 && rhumbDistance({180, 34}, {-180, 34}) == 0,
           "Identical positions have a rhumb distance");
    expect(close(rhumbDistance({10, 60}, {40, 60.0001}), 1'673'997.5212, .01),
           "A nearly east-west rhumb line lost precision");
    // Both sides of the switch to the parallel radius must agree.
    for (const auto latitude : {0., 45., -72., 89.}) {
        const auto parallel = rhumbDistance({0, latitude}, {25, latitude});
        for (const auto change : {1e-13, 1e-9, 1e-6, 2e-5, 5.7e-5, 5.8e-5, 1e-4}) {
            const auto degrees = change * std::cos(latitude * std::numbers::pi / 180);
            const auto distance = rhumbDistance({0, latitude - degrees}, {25, latitude + degrees});
            expect(std::isfinite(distance) && std::abs(distance / parallel - 1) < 1e-9,
                   "The rhumb distance jumps near an east-west course");
        }
    }
    const auto meridian = geodesicInverse({30, -20}, {30, 55}).distanceMetres;
    expect(close(rhumbDistance({30, -20}, {30, 55}), meridian, 1e-6), "A meridian is not its own rhumb line");
    expect(close(rhumbDistance({179.5, 10}, {-179.5, 10}), rhumbDistance({0, 10}, {1, 10}), 1e-6),
           "The rhumb line took the long way across 180 degrees");
    expect(close(rhumbDistance({0, 0}, {180, 0}), std::numbers::pi * 6'378'137, 1e-6),
           "Opposite equatorial points have the wrong rhumb distance");
    expect(close(rhumbDistance({0, 90}, {120, 90}), 0, 1e-6) &&
           close(rhumbDistance({0, 0}, {120, 90}), geodesicInverse({0, 0}, {0, 90}).distanceMetres, 1e-6) &&
           close(rhumbDistance({0, -90}, {120, 90}), geodesicInverse({0, -90}, {0, 90}).distanceMetres, 1e-6),
           "A pole broke the rhumb distance");
}

void testGeodesicPath() {
    using namespace chart;
    const auto endpoints = [](const std::vector<GeoPoint>& path, GeoPoint from, GeoPoint to) {
        return path.size() >= 2 && path.front() == from && path.back().latitude == to.latitude &&
               close(std::remainder(path.back().longitude - to.longitude, 360), 0, 1e-9);
    };
    const GeoPoint cases[][2]{
        {passages[0].from, passages[0].to}, {passages[1].from, passages[1].to}, {passages[1].to, passages[1].from},
        {{179.99, -17}, {-179.98, -17.1}},      // Short hop across 180 degrees.
        {{170, -45}, {-70, -55}},               // South Pacific.
        {{0, 0}, {179.5, .3}},                  // Near-antipodal.
        {{0, 0}, {180, 0}},                     // Antipodal.
        {{-30, 20}, {150, -19.9}},
        {{10, 80}, {-165, 78}},                 // Passes beyond the Mercator limit.
        {{25, 60}, {-155, 70}},                 // Straight over the pole.
        {{10, 89.9}, {60, -89.9}},
        {{120, 90}, {0, 10}}, {{0, 10}, {120, 90}},
        {{5, 10}, {5, 60}}, {{0, 0}, {90, 0}},
        {{4, 52}, {4.00001, 52.00001}},
        {{-20, -30}, {80, 35}},                 // Crosses its chord at the equator.
    };
    for (const auto& [from, to] : cases) {
        for (const auto metresPerPixel : {150'000., 31'000., 2'000.}) {
            const GeodesicPathOptions options{.tolerance = metresPerPixel * .5};
            const auto path = geodesicPath(from, to, options);
            expect(endpoints(path, from, to) && path.size() <= options.maximumPoints,
                   "A geodesic path lost an endpoint or its vertex cap");
            const auto error = pathError(path, from, to);
            if (error > options.tolerance) throw std::runtime_error("A geodesic path is " +
                std::to_string(error / metresPerPixel) + " px away at " + std::to_string(metresPerPixel) + " m/px");
            for (std::size_t i = 1; i < path.size(); ++i) {
                const auto a = path[i - 1], b = path[i];
                expect(std::isfinite(a.longitude) && std::isfinite(a.latitude), "A geodesic path is not finite");
                if (std::max(std::abs(a.latitude), std::abs(b.latitude)) >= maximumLatitude) continue;
                expect(std::abs(toProjected(b).x - toProjected(a).x) <= options.maximumStep * (1 + 1e-9),
                       "A path segment is too wide for one world copy");
            }
        }
    }
    const auto pacific = geodesicPath(passages[1].from, passages[1].to, {});
    expect(close(pacific.back().longitude, 139.75 - 360), "A Pacific path did not continue past 180 degrees");

    for (const auto& same : {GeoPoint{4, 52}, GeoPoint{-180, 0}, GeoPoint{30, 90}})
        expect(geodesicPath(same, same, {}).size() == 1, "Identical points did not give one vertex");
    expect(geodesicPath({180, 12}, {-180, 12}, {}).size() == 1, "180 degrees east and west are the same meridian");

    // A close view refines only the part on screen and stays within the caps.
    const auto& [from, to, geodesic, initial, arriving, rhumb] = passages[0];
    const auto route = geodesicInverse(from, to);
    const auto onRoute = toProjected(geodesicDirect(from, route.initialBearingDegrees, route.distanceMetres * .48));
    for (const auto copy : {0., -worldWidth, worldWidth}) {
        const Bounds focus{onRoute.x + copy - 640, onRoute.y - 400, onRoute.x + copy + 640, onRoute.y + 400};
        const auto path = geodesicPath(from, to, {.tolerance = .5, .focus = focus});
        expect(path.size() < 100, "Off-screen path sections were refined");
        const auto reach = 400 / route.distanceMetres;
        expect(pathError(path, from, to, .48 - reach, .48 + reach) <= .5, "A close view does not follow the geodesic");
    }

    const auto capped = geodesicPath(passages[1].from, passages[1].to, {.tolerance = 1e-6, .maximumPoints = 40});
    expect(capped.size() == 40 && endpoints(capped, passages[1].from, passages[1].to), "The vertex cap was not kept");
    const auto shallow = geodesicPath(passages[1].from, passages[1].to, {.tolerance = 1e-6, .maximumDepth = 3});
    expect(shallow.size() == 9, "The depth cap was not kept");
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
        testPassages();
        testRhumbEdges();
        testGeodesicPath();
        testOverviewStretch();
        testPortrayalScale();
        testVisualReliefProjection();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
