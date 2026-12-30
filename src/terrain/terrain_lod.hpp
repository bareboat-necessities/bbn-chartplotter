/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/coordinates.hpp"
#include "terrain/height_tile.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <optional>

namespace chart {

struct TerrainLodCamera {
    Point observer; // Unwrapped Mercator world coordinates.
    double height; // Height above the reference plane, in projected metres.
};

inline constexpr double terrainLodRangeScale = 4.0;
inline constexpr double terrainLodMorphStart = 0.75;
inline constexpr double terrainLodRetainScale = 1.10;
inline constexpr double terrainLodGuardPixels = 24.0;
// Lowering the observer further asks for triangles smaller than a pixel. An
// orthographic view does not enlarge the ground below it.
inline constexpr double terrainLodMaximumTilt = 45.0;
static_assert(terrainLodRetainScale + std::numbers::sqrt2 / terrainLodRangeScale < 2.0 * terrainLodMorphStart);

// The chart camera is orthographic. Its virtual observer establishes CDLOD
// distance bands without coupling tile selection to datum or exaggeration.
[[nodiscard]] inline TerrainLodCamera terrainLodCamera(View view) {
    const auto requested = static_cast<double>(view.relief.lodErrorPixels);
    const auto pixels = std::isfinite(requested) && requested > 0 ? requested : ReliefStyle{}.lodErrorPixels;
    const auto angle = std::min(view.tilt, terrainLodMaximumTilt) * std::numbers::pi / 180.0;
    const auto right = viewBasis(view).horizontal;
    // Halve the projected knot spacing for continental and world views.
    // Interpolate in log scale so zooming out never moves the camera closer.
    const auto wide = std::clamp(std::log2(std::max(1.0, view.metersPerPixel / 500.0)) / 4.0, 0.0, 1.0);
    const auto spacing = std::max(1.0, pixels * std::exp2(-wide));
    const auto standoff = terrainLodRangeScale * HeightTile::intervals * view.metersPerPixel * spacing;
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

// Every child knot coincides with a parent knot or an edge midpoint, including
// the NE-SW diagonal. Interpolate the displaced endpoints as the GPU does.
[[nodiscard]] inline std::array<std::size_t, 2> terrainParentKnotEdge(TerrainTileId child, int column, int row) {
    const int coarseX = (child.x % 2) * (HeightTile::intervals / 2) + column / 2;
    const int coarseY = (child.y % 2) * (HeightTile::intervals / 2) + row / 2;
    const bool oddX = column % 2 != 0;
    const bool oddY = row % 2 != 0;
    return {HeightTile::sampleIndex(coarseX + (oddX && oddY), coarseY),
            HeightTile::sampleIndex(coarseX + (oddX && !oddY), coarseY + oddY)};
}

[[nodiscard]] inline double terrainProjectedKnotError(const HeightTile& child, const HeightTile& parent,
                                                      int column, int row, double tileNorth, double step,
                                                      const ReliefProjection& projection) {
    const auto fine = HeightTile::sampleIndex(column, row);
    const auto [a, b] = terrainParentKnotEdge(child.id, column, row);
    const bool oddY = row % 2 != 0;
    if (child.reliefElevation(fine) == HeightTile::noData || parent.reliefElevation(a) == HeightTile::noData ||
        parent.reliefElevation(b) == HeightTile::noData || child.classification[fine] != parent.classification[a] ||
        child.classification[fine] != parent.classification[b]) {
        return std::numeric_limits<double>::infinity();
    }
    if (a == b && child.reliefElevation(fine) == parent.reliefElevation(a)) return 0.0;

    const auto north = tileNorth - (row - row % 2) * step;
    const auto first = projection.height(parent.reliefElevation(a), north);
    const auto detail = projection.height(child.reliefElevation(fine), tileNorth - row * step);
    if (a == b) return std::abs(detail - first);
    const auto second = projection.height(parent.reliefElevation(b), north - 2 * oddY * step);
    return std::abs(detail - std::midpoint(first, second));
}

// Measurements of an actual normalized child and the triangles of its
// parent quadrant. The halo participates in the slope bound used for lighting.
struct TerrainSurfaceApproximation {
    TerrainSurface surface{};
    double maximumError{};
    double rmsError{};
    double maximumParentSpan{};
    double minimumMagnitude{std::numeric_limits<double>::infinity()};
    double maximumMagnitude{};
    double maximumSlope{};
    double maximumSlopeError{};
};

// The residuals compare one child against its actual parent's nested grid.
// A cut is safe only when every edge below it has been verified to the
// requested depth. The maximum sum along those paths is the subtree bound.
struct TerrainErrorCertificates {
    std::array<std::string, maximumTerrainZoom + 1> generations;
    std::map<TerrainTileId, TerrainSurfaceApproximation> edges;
};

[[nodiscard]] inline std::optional<TerrainSurfaceApproximation>
terrainSurfaceApproximation(const HeightTile& fine, const HeightTile& coarse) {
    if (!validTerrainTileId(fine.id) || !validTerrainTileId(coarse.id) || fine.id.zoom != coarse.id.zoom + 1 ||
        fine.id.x / 2 != coarse.id.x || fine.id.y / 2 != coarse.id.y ||
        fine.contributions.size() != 1 || coarse.contributions.size() != 1 ||
        fine.contributions.front().generation.empty() ||
        fine.contributions.front().generation != coarse.contributions.front().generation ||
        fine.contributions.front().source != coarse.contributions.front().source ||
        fine.contributions.front().datum != coarse.contributions.front().datum) return {};

    const auto surface = fine.classification[HeightTile::sampleIndex(0, 0)];
    if (surface != TerrainSurface::land && surface != TerrainSurface::water) return {};
    TerrainSurfaceApproximation result{.surface = surface};
    constexpr int last = HeightTile::intervals;
    const double step = std::ldexp(worldWidth / last, -fine.id.zoom);
    const auto measureSurface = [&](const HeightTile& tile, int x0, int y0, int count, double spacing) {
        const auto elevation = [&](int x, int y) { return tile.reliefElevation(HeightTile::sampleIndex(x, y)); };
        for (int y = y0 - 1; y <= y0 + count + 1; ++y) {
            for (int x = x0 - 1; x <= x0 + count + 1; ++x) {
                const auto i = HeightTile::sampleIndex(x, y);
                const double sample = tile.reliefElevation(i);
                // Preserve the class through both halos and stay on one
                // exaggeration curve. Keep very shallow water at full detail.
                if (tile.classification[i] != surface || sample == HeightTile::noData ||
                    (surface == TerrainSurface::land ? sample < 0 : sample > -5)) {
                    return false;
                }
                result.minimumMagnitude = std::min(result.minimumMagnitude, std::abs(sample));
                result.maximumMagnitude = std::max(result.maximumMagnitude, std::abs(sample));
                if (x > x0 - 1) {
                    result.maximumSlope = std::max(result.maximumSlope, std::abs(sample - elevation(x - 1, y)) / spacing);
                }
                if (y > y0 - 1) {
                    result.maximumSlope = std::max(result.maximumSlope, std::abs(sample - elevation(x, y - 1)) / spacing);
                }
            }
        }
        return true;
    };
    if (!measureSurface(fine, 0, 0, last, step) ||
        !measureSurface(coarse, fine.id.x % 2 * (last / 2), fine.id.y % 2 * (last / 2), last / 2, 2 * step)) return {};
    // Match normalAt in terrain.vert. Even exact subdivision can change
    // the limiter at a flat shoulder or at the one-metre threshold.
    const auto slopes = [](const HeightTile& tile, std::size_t i, std::size_t offset) {
        const double z = tile.reliefElevation(i);
        const double a = z - tile.reliefElevation(i - offset);
        const double b = tile.reliefElevation(i + offset) - z;
        const double mean = (a + b) * 0.5;
        const double bound = 2 * std::min(std::abs(a), std::abs(b));
        // A common residual can round differently on either side of a
        // power of two. Compare in stored centimetres as in terrain.vert.
        const double jumpCm = std::round(100 * (std::abs(a) + std::abs(b)));
        const double limited = bound == 0 && jumpCm <= 100 ? mean :
                               a * b <= 0 ? 0 : std::clamp(mean, -bound, bound);
        return std::pair{mean, limited};
    };
    double squares{}, maximumSlopeSquare{};
    for (int y = 0; y <= last; ++y) {
        for (int x = 0; x <= last; ++x) {
            const auto [a, b] = terrainParentKnotEdge(fine.id, x, y);
            const double z0 = coarse.reliefElevation(a);
            const double z1 = coarse.reliefElevation(b);
            const auto residual = fine.reliefElevation(HeightTile::sampleIndex(x, y)) - std::midpoint(z0, z1);
            result.maximumError = std::max(result.maximumError, std::abs(residual));
            result.maximumParentSpan = std::max(result.maximumParentSpan, std::abs(z0 - z1));
            const auto index = HeightTile::sampleIndex(x, y);
            const auto slopeError = [&](std::size_t offset) {
                const auto child = slopes(fine, index, offset);
                const auto first = slopes(coarse, a, offset);
                const auto second = slopes(coarse, b, offset);
                return std::max(std::abs(child.first - 0.25 * (first.first + second.first)),
                                std::abs(child.second - 0.25 * (first.second + second.second))) / step;
            };
            const auto dx = slopeError(1);
            const auto dy = slopeError(HeightTile::side);
            maximumSlopeSquare = std::max(maximumSlopeSquare, dx * dx + dy * dy);
            squares += residual * residual;
        }
    }
    result.rmsError = std::sqrt(squares) / (last + 1);
    result.maximumSlopeError = std::sqrt(maximumSlopeSquare);
    return result;
}

struct TerrainProjectedApproximation {
    double heightError{};
    double gradientError{};
    double albedoError{};
};

[[nodiscard]] inline TerrainProjectedApproximation
terrainProjectedApproximation(TerrainTileId child, const TerrainSurfaceApproximation& error,
                              const ReliefProjection& projection) {
    const auto bounds = terrainTileBounds(child);
    const auto step = (bounds.east - bounds.west) / HeightTile::intervals;
    constexpr auto inverseRadius = (2 * std::numbers::pi) / worldWidth;
    const auto nearest = std::max({0.0, bounds.south - 2 * step, -bounds.north - 2 * step});
    const auto farthest = std::min(worldWidth / 2, std::max(-bounds.south, bounds.north) + 2 * step);
    const auto minimumScale = std::lerp(1.0, std::cosh(nearest * inverseRadius), projection.latitudeWeight);
    const auto maximumScale = std::lerp(1.0, std::cosh(farthest * inverseRadius), projection.latitudeWeight);
    const auto scaleDerivative = projection.latitudeWeight * inverseRadius * std::sinh(farthest * inverseRadius);
    const auto scaleCurvature = projection.latitudeWeight * inverseRadius * inverseRadius * std::cosh(farthest * inverseRadius);
    const bool land = error.surface == TerrainSurface::land;
    const auto exaggeration = std::abs(land ? projection.landExaggeration : projection.depthExaggeration);
    const auto halfLimit = projection.heightLimit * 0.5;
    const auto compressionDerivative = std::exp(-std::max(0.0, error.minimumMagnitude * exaggeration * minimumScale / halfLimit - 1));
    const auto minimumDerivative = std::exp(-std::max(0.0, error.maximumMagnitude * exaggeration * maximumScale / halfLimit - 1));
    const auto compressionCurvature = error.maximumMagnitude * exaggeration * maximumScale > halfLimit ?
        compressionDerivative / halfLimit : 0.0;

    // For the midpoint of a parent edge, |f(mid) - mean(f(ends))| is
    // bounded by max |f''| / 8 on the unit interval. The edge height and
    // northing are both affine before Mercator scaling and compression.
    // All geometric (non-halo) endpoints are inside the Mercator clamp.
    const auto northSpan = 2 * step;
    const auto first = exaggeration *
        (error.maximumParentSpan * maximumScale + error.maximumMagnitude * scaleDerivative * northSpan);
    const auto second = exaggeration * (2 * error.maximumParentSpan * scaleDerivative * northSpan +
                                         error.maximumMagnitude * scaleCurvature * northSpan * northSpan);
    const auto curvature = compressionDerivative * second + compressionCurvature * first * first;
    const auto heightScale = exaggeration * compressionDerivative * maximumScale;
    const auto heightScaleRange = heightScale - exaggeration * minimumDerivative * minimumScale;
    const auto latitudeSlope = scaleDerivative * exaggeration * compressionDerivative * error.maximumMagnitude;
    // Maximum channel derivative of the unlit ramps in terrain.frag. The
    // underlying elevation is affine on both lattices, so the knot residual
    // also bounds the difference between their interpolated elevations.
    const auto albedoDerivative = land ? (error.minimumMagnitude >= 5000 ? 0.0 : 0.42 / 5000.0) :
        (error.minimumMagnitude >= 80 ? 0.0 : 0.22 / (2 * std::sqrt(80 * error.minimumMagnitude)));
    // A limited slope changes by at most twice the larger perturbation
    // of its one-sided differences. Compare both grids with the midpoint
    // height derivative. Each side differs by at most half its range plus
    // the north-south contribution of the varying Mercator scale.
    const auto perturbation = 0.5 * heightScaleRange * error.maximumSlope;
    return {
        heightScale * error.maximumError + curvature / 8,
        heightScale * error.maximumSlopeError + 4 * std::hypot(perturbation, perturbation + latitudeSlope),
        albedoDerivative * error.maximumError,
    };
}

} // namespace chart
