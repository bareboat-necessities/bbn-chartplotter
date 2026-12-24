/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/navigation.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

namespace chart {
namespace {

Point inverseOffset(ViewBasis basis, Point camera) {
    const auto [hx, hy] = basis.horizontal;
    const auto [vx, vy] = basis.vertical;
    const double determinant = hx * vy - hy * vx;
    return {(vy * camera.x - hy * camera.y) / determinant,
            (hx * camera.y - vx * camera.x) / determinant};
}

Point screenOffset(ViewBasis basis, double metersPerPixel, Point pixels) {
    return inverseOffset(basis, {pixels.x * metersPerPixel, -pixels.y * metersPerPixel});
}

Point worldExtents(ViewBasis basis, Point cameraSize) {
    const auto horizontal = inverseOffset(basis, {cameraSize.x, 0.0});
    const auto vertical = inverseOffset(basis, {0.0, cameraSize.y});
    return {std::abs(horizontal.x) + std::abs(vertical.x),
            std::abs(horizontal.y) + std::abs(vertical.y)};
}

} // namespace

ViewBasis viewBasis(View view) {
    constexpr double radians = std::numbers::pi / 180.0;
    const double cosine = std::cos(view.rotation * radians);
    const double sine = std::sin(view.rotation * radians);
    const double foreshortening = std::cos(view.tilt * radians);
    return {{cosine, sine}, {-sine * foreshortening, cosine * foreshortening}};
}

double longestViewEdge(View view, Point viewport) {
    constexpr double radians = std::numbers::pi / 180.0;
    const double chartHeight = viewport.y / std::cos(view.tilt * radians);
    return view.metersPerPixel * std::max(viewport.x, chartHeight);
}

bool usesWorldOverview(View view, Point viewport) {
    return longestViewEdge(view, viewport) >= worldWidth * 0.5;
}

double projectedToGroundScale(double northing) {
    constexpr double earthRadius = worldWidth / (2.0 * std::numbers::pi);
    return 1.0 / std::cosh(std::clamp(northing, -worldWidth * 0.5, worldWidth * 0.5) / earthRadius);
}

double groundMetresPerPixel(View view) {
    return view.metersPerPixel * projectedToGroundScale(view.center.y);
}

double displayedScale(View view, double metresPerDrawablePixel) {
    if (metresPerDrawablePixel > 0) view.metersPerPixel = metresPerDrawablePixel;
    return portrayalScaleDenominator(groundMetresPerPixel(view));
}

Point projectedAtLogicalPixel(View view, ViewBasis basis, Point viewport, Point pixel) {
    const auto offset = screenOffset(basis, view.metersPerPixel, {pixel.x - viewport.x * 0.5, pixel.y - viewport.y * 0.5});
    return {view.center.x + offset.x, view.center.y + offset.y};
}

Point logicalPixelAtProjected(View view, ViewBasis basis, Point viewport, Point projected) {
    const auto dx = projected.x - view.center.x;
    const auto dy = projected.y - view.center.y;
    return {viewport.x * 0.5 + (basis.horizontal.x * dx + basis.horizontal.y * dy) / view.metersPerPixel,
            viewport.y * 0.5 - (basis.vertical.x * dx + basis.vertical.y * dy) / view.metersPerPixel};
}

Bounds viewportBounds(View view, Point viewport, double pixelMargin) {
    const double halfWidth = (viewport.x * 0.5 + pixelMargin) * view.metersPerPixel;
    const double halfHeight = (viewport.y * 0.5 + pixelMargin) * view.metersPerPixel;
    const auto half = worldExtents(viewBasis(view), {halfWidth, halfHeight});
    return {view.center.x - half.x, view.center.y - half.y,
            view.center.x + half.x, view.center.y + half.y};
}

double screenDistance(View view, Bounds bounds) {
    const auto [horizontal, vertical] = viewBasis(view);
    const double middle = bounds.center().x;
    const double shift = std::remainder(middle - view.center.x, worldWidth) - (middle - view.center.x);
    const auto camera = [&](double x, double y) {
        const double dx = x + shift - view.center.x;
        const double dy = y - view.center.y;
        return Point{horizontal.x * dx + horizontal.y * dy, vertical.x * dx + vertical.y * dy};
    };
    const std::array corners{camera(bounds.west, bounds.south), camera(bounds.east, bounds.south),
                             camera(bounds.east, bounds.north), camera(bounds.west, bounds.north)};
    bool left = false;
    bool right = false;
    double nearest = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < corners.size(); ++i) {
        const auto start = corners[i];
        const auto end = corners[(i + 1) % corners.size()];
        const Point edge{end.x - start.x, end.y - start.y};
        const double side = edge.y * start.x - edge.x * start.y;
        left |= side > 0;
        right |= side < 0;
        const double length = edge.x * edge.x + edge.y * edge.y;
        const double along = length > 0 ? std::clamp(-(start.x * edge.x + start.y * edge.y) / length, 0.0, 1.0) : 0.0;
        nearest = std::min(nearest, std::hypot(start.x + along * edge.x, start.y + along * edge.y));
    }
    return left && right ? nearest / view.metersPerPixel : 0.0;
}

void Navigation::setReliefEnabled(bool enabled) {
    reliefEnabled_ = enabled;
    if (!enabled) view_.relief.mode = ReliefPresentation::automatic;
    constrain();
}

void Navigation::setReliefStyle(ReliefStyle style) {
    if (style.mode != view_.relief.mode && (style.mode == ReliefPresentation::nautical3d ||
                                             style.mode == ReliefPresentation::exploration) &&
        view_.tilt <= style.tiltThreshold) {
        view_.tilt = std::min(65.0, maximumViewTilt);
    }
    if (!reliefEnabled_) style.mode = ReliefPresentation::automatic;
    view_.relief = style;
    view_.retainRelief = false;
    constrain();
}

void Navigation::setViewport(Point viewport) {
    viewport_ = {std::max(1.0, viewport.x), std::max(1.0, viewport.y)};
    constrain();
}

void Navigation::fit(Bounds bounds, Point viewport, double viewportFraction, double rotation, double tilt) {
    view_.rotation = rotation;
    view_.tilt = tilt;
    view_.retainRelief = false;
    view_.center = bounds.center();
    setViewport(viewport);
    const double usableWidth = std::max(1.0, viewport_.x * viewportFraction);
    const double usableHeight = std::max(1.0, viewport_.y * viewportFraction);
    const auto basis = viewBasis(view());
    const double width = bounds.east - bounds.west;
    const double height = bounds.north - bounds.south;
    const auto projectedSize = [&](Point row) { return std::abs(row.x) * width + std::abs(row.y) * height; };
    view_.metersPerPixel = std::max({
        projectedSize(basis.horizontal) / usableWidth,
        projectedSize(basis.vertical) / usableHeight,
        viewportFraction == 1.0 ? minimumViewMetresPerPixel : 0.25
    });
    constrain();
}

void Navigation::restore(View view, Point viewport) {
    view_ = view;
    setViewport(viewport);
}

Point Navigation::worldAt(Point screen) const {
    const auto camera = view();
    return projectedAtLogicalPixel(camera, viewBasis(camera), viewport_, screen);
}

void Navigation::pan(Point pixels) {
    const auto camera = view();
    const auto offset = screenOffset(viewBasis(camera), camera.metersPerPixel, pixels);
    view_.center.x -= offset.x;
    view_.center.y -= offset.y;
    constrain();
}

void Navigation::zoom(double factor, Point anchor) {
    transform(factor, anchor, anchor);
}

void Navigation::orient(double rotationDelta, double tiltDelta, Point anchor) {
    transform(1.0, anchor, anchor, rotationDelta, tiltDelta);
}

void Navigation::transform(double factor, Point from, Point to, double rotationDelta, double tiltDelta) {
    if (!(factor > 0.0) || !std::isfinite(factor) || !std::isfinite(rotationDelta) || !std::isfinite(tiltDelta)) {
        return;
    }
    const Point anchor = worldAt(from);
    view_.metersPerPixel *= factor;
    view_.rotation += std::remainder(rotationDelta, 360.0);
    view_.tilt += tiltDelta;
    constrain();
    const auto offset = screenOffset(viewBasis(view()), view_.metersPerPixel, {to.x - viewport_.x * 0.5, to.y - viewport_.y * 0.5});
    view_.center = {anchor.x - offset.x, anchor.y - offset.y};
    constrain();
}

void Navigation::constrain() {
    view_.rotation = std::isfinite(view_.rotation) ? std::remainder(view_.rotation, 360.0) : 0.0;
    const double tiltLimit = reliefEnabled_ ? maximumViewTilt : view_.relief.tiltThreshold;
    view_.tilt = std::isfinite(view_.tilt) ? std::clamp(view_.tilt, 0.0, tiltLimit) : 0.0;
    view_.retainRelief = reliefEnabled_ && usesRelief(view_);
    const auto footprint = worldExtents(viewBasis(view()), viewport_);
    const double maxMetersPerPixel = worldWidth / std::max(footprint.x, footprint.y);
    view_.metersPerPixel = std::clamp(view_.metersPerPixel, minimumViewMetresPerPixel, maxMetersPerPixel);
    view_.center.x = std::remainder(view_.center.x, worldWidth);
    view_.center.y = std::clamp(view_.center.y, -worldWidth * 0.5, worldWidth * 0.5);
}

Bounds combinedBounds(std::span<const Bounds> bounds) {
    if (bounds.empty()) {
        return {};
    }

    // Remove the largest gap between cell centers to choose the initial world
    // copy. This keeps cells spanning the antimeridian in one fitted view.
    std::vector<double> centers;
    centers.reserve(bounds.size());
    for (const auto& entry : bounds) {
        centers.push_back(std::remainder(entry.center().x, worldWidth));
    }
    std::ranges::sort(centers);
    double west = centers.front();
    double largestGap = west + worldWidth - centers.back();
    for (std::size_t index = 1; index < centers.size(); ++index) {
        const double gap = centers[index] - centers[index - 1];
        if (gap > largestGap) {
            west = centers[index];
            largestGap = gap;
        }
    }

    Bounds result;
    for (const auto& entry : bounds) {
        const double center = entry.center().x;
        double wrapped = std::remainder(center, worldWidth);
        if (wrapped < west) {
            wrapped += worldWidth;
        }
        const double shift = wrapped - center;
        result.merge({entry.west + shift, entry.south, entry.east + shift, entry.north});
    }
    return result;
}

} // namespace chart
