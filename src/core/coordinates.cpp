/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/coordinates.hpp"

#include <algorithm>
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

double dot(Point a, Point b) {
    return a.x * b.x + a.y * b.y;
}

bool validSize(Point size) {
    return std::isfinite(size.x) && std::isfinite(size.y) && size.x > 0.0 && size.y > 0.0;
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
    const auto groundResolution = groundMetresPerPixel(view);
    const auto stretch = [groundResolution](double strength, double transitionResolution) {
        // Small increments keep harbor relief subdued. Sublinear growth
        // keeps regional landforms visible as their horizontal scale shrinks.
        const auto scale = groundResolution / transitionResolution;
        const auto ramp = scale * (scale / (1.0 + scale));
        const auto gain = std::pow(std::hypot(1.0, ramp), 0.8) - 1.0;
        constexpr double maximumGainAboveOne = 199.0;
        return static_cast<float>(strength * (1.0 + maximumGainAboveOne * std::tanh(gain / maximumGainAboveOne)));
    };
    landExaggeration = stretch(view.relief.landExaggeration, 180.0);
    depthExaggeration = stretch(view.relief.depthExaggeration, 1100.0);

    const auto angle = view.tilt * radiansPerDegree;
    sine = std::sin(angle);
    cosine = std::cos(angle);
    // Preserve local scale in regional views and moderate its latitude
    // gradient when a tilted viewport spans a large part of the globe.
    const auto span = logicalHeight * view.metersPerPixel / std::max(0.5, cosine);
    const auto broad = std::clamp((span - 3'000'000.0) / 15'000'000.0, 0.0, 1.0);
    latitudeWeight = 1.0 - 0.92 * broad * broad * (3.0 - 2.0 * broad);
    heightLimit = sine > 0.0 ? std::max(1.0, heightLimitFraction * logicalHeight * view.metersPerPixel / sine)
                             : std::numeric_limits<double>::infinity();
}

double ReliefProjection::height(double elevation, double projectedNorthing) const {
    const auto mercatorScale = std::cosh(std::clamp(projectedNorthing / mercatorRadius,
                                                   -std::numbers::pi, std::numbers::pi));
    const auto localScale = std::lerp(1.0, mercatorScale, latitudeWeight);
    const auto raw = elevation * (elevation < 0.0 ? depthExaggeration : landExaggeration) * localScale;
    const auto linearLimit = heightLimit * 0.5;
    if (std::abs(raw) <= linearLimit) return raw;
    const auto excess = std::abs(raw) - linearLimit;
    return std::copysign(linearLimit - linearLimit * std::expm1(-excess / linearLimit), raw);
}

Point ChartCoordinates::screenAtRelief(Point projected, double elevation, PixelSpace space) const {
    const Point relative{projected.x - view_.center.x, projected.y - view_.center.y};
    const Point forward{-basis_.horizontal.y, basis_.horizontal.x};
    const auto along = dot(relative, forward) * relief_.cosine + relief_.height(elevation, projected.y) * relief_.sine;
    const Point pixel{logicalSize_.x * 0.5 + dot(relative, basis_.horizontal) / view_.metersPerPixel,
                      logicalSize_.y * 0.5 - along / view_.metersPerPixel};
    return space == PixelSpace::framebuffer ? logicalToFramebuffer(pixel) : pixel;
}

} // namespace chart
