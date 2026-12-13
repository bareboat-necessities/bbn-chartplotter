/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/navigation.hpp"
#include "terrain/height_tile.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace chart {

struct TerrainLodCamera {
    Point observer; // Unwrapped Mercator world coordinates.
    double height; // Height above the reference plane, in projected metres.
};

inline constexpr double terrainLodRangeScale = 4.0;
inline constexpr double terrainLodMorphStart = 0.75;
inline constexpr double terrainLodRetainScale = 1.10;
inline constexpr double terrainLodGuardPixels = 24.0;
static_assert(terrainLodRetainScale + std::numbers::sqrt2 / terrainLodRangeScale < 2.0 * terrainLodMorphStart);

// The chart camera is orthographic. Its virtual observer establishes CDLOD
// distance bands without coupling tile selection to datum or exaggeration.
[[nodiscard]] inline TerrainLodCamera terrainLodCamera(View view) {
    const auto requested = static_cast<double>(view.relief.lodErrorPixels);
    const auto pixels = std::isfinite(requested) && requested > 0 ? requested : ReliefStyle{}.lodErrorPixels;
    const auto angle = view.tilt * std::numbers::pi / 180.0;
    const auto right = viewBasis(view).horizontal;
    const auto standoff = terrainLodRangeScale * HeightTile::intervals * view.metersPerPixel * pixels;
    const auto horizontal = standoff * std::sin(angle);
    return {{view.center.x + right.y * horizontal, view.center.y - right.x * horizontal}, standoff * std::cos(angle)};
}

// Child bands shrink by half. The range-to-tile-width ratio allows a retained
// child to finish its morph before any of its edge can enter the parent's band.
[[nodiscard]] inline double terrainLodEnd(int zoom) {
    return std::ldexp(terrainLodRangeScale * worldWidth, -zoom);
}

[[nodiscard]] inline double terrainLodDistance(TerrainLodCamera camera, Point point) {
    const auto x = std::remainder(point.x - camera.observer.x, worldWidth);
    return std::hypot(x, point.y - camera.observer.y, camera.height);
}

[[nodiscard]] inline double terrainLodDistance(TerrainLodCamera camera, Bounds bounds) {
    const auto center = bounds.center();
    const auto relativeX = std::remainder(center.x - camera.observer.x, worldWidth);
    const auto x = std::max(0.0, std::abs(relativeX) - (bounds.east - bounds.west) * 0.5);
    const auto y = std::max({0.0, bounds.south - camera.observer.y, camera.observer.y - bounds.north});
    return std::hypot(x, y, camera.height);
}

[[nodiscard]] inline double terrainLodMorphFactor(double distance, int zoom) {
    if (zoom == 0) return 0.0;
    const auto end = terrainLodEnd(zoom);
    const auto start = terrainLodMorphStart * end;
    const auto phase = std::clamp((distance - start) / (end - start), 0.0, 1.0);
    return phase * phase * (3.0 - 2.0 * phase);
}

} // namespace chart
