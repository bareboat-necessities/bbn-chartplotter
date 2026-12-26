/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <span>

namespace chart {

inline constexpr double reliefTiltThreshold = ReliefStyle{}.tiltThreshold;
inline constexpr double maximumViewTilt = 80.0;
inline constexpr double minimumViewMetresPerPixel = 0.025;
inline constexpr double chartSymbolMarginPixels = 96.0;

[[nodiscard]] constexpr bool usesRelief(View view) {
    switch (view.relief.mode) {
    case ReliefPresentation::standard: return false;
    case ReliefPresentation::shaded:
    case ReliefPresentation::nautical3d:
    case ReliefPresentation::exploration: return true;
    case ReliefPresentation::automatic: break;
    }
    const auto threshold = view.relief.tiltThreshold;
    return view.tilt > (view.retainRelief ? std::max(0.0, threshold - 2.0) : threshold);
}

[[nodiscard]] constexpr bool reliefIsPlanar(ReliefPresentation mode) {
    return mode == ReliefPresentation::standard || mode == ReliefPresentation::shaded;
}

// Resolve the camera and layer switches identically for acquisition and
// rendering. Hiding the chart also removes its opaque 3D coverage mask.
[[nodiscard]] constexpr View presentationView(View view, const ChartDisplay& display) {
    if (!display.shows(ChartLayer::relief)) view.relief.mode = ReliefPresentation::standard;
    else if ((view.relief.mode == ReliefPresentation::nautical3d && !display.shows(ChartLayer::areas)) ||
             (view.relief.mode == ReliefPresentation::shaded && !display.showsNautical()))
        view.relief.mode = ReliefPresentation::exploration;
    return view;
}

// The renderer leaves raster charts out of 3D relief and of a view of single layers.
[[nodiscard]] inline bool showsRasterCharts(View view, const ChartDisplay& display) {
    const auto shown = presentationView(view, display);
    return !display.inspecting() && (!usesRelief(shown) || shown.relief.mode == ReliefPresentation::shaded);
}

[[nodiscard]] constexpr bool protectsNauticalCoverage(View view) {
    // Only the explicit nautical 3D presentation reserves depth for opaque
    // ENC areas. Automatic tilt and exploration draw chart annotations over
    // terrain, so they must acquire terrain even inside full chart coverage.
    return view.relief.mode == ReliefPresentation::nautical3d;
}

// A screen size whose flat footprint holds all that can appear on screen.
// Relief can lift terrain from beyond each vertical edge into view, up to the
// renderer's maximum elevation displacement.
[[nodiscard]] constexpr Point displayedSize(View view, Point viewport) {
    if (usesRelief(view) && !reliefIsPlanar(view.relief.mode)) viewport.y *= 1.7;
    return viewport;
}

// World-to-camera rows. The camera axes point right and up.
struct ViewBasis {
    Point horizontal;
    Point vertical;
};

[[nodiscard]] ViewBasis viewBasis(View view);
// The longest visible chart edge in projected metres, independent of rotation.
[[nodiscard]] double longestViewEdge(View view, Point viewport);
// That edge spans at least half the projected world.
[[nodiscard]] bool usesWorldOverview(View view, Point viewport);
// Web Mercator distances at this northing, multiplied by this factor, give
// approximate ground distances on the Mercator reference sphere.
[[nodiscard]] double projectedToGroundScale(double northing);
// Scale for vector portrayal, independent of framebuffer DPI, tilt and rotation.
[[nodiscard]] double groundMetresPerPixel(View view);
[[nodiscard]] constexpr double portrayalScaleDenominator(double groundMetres) {
    return groundMetres / metresPerDisplayPixel;
}
// Ground scale at the chart center, using the 0.28 mm portrayal pixel. Raster
// and basemap sampling may explicitly supply a projected drawable-pixel size.
[[nodiscard]] double displayedScale(View view, double metresPerDrawablePixel = 0);
// Flat chart plane transforms. Pixels are logical and measured from the
// top-left. Projected coordinates stay in the caller's world copy.
[[nodiscard]] Point projectedAtLogicalPixel(View view, ViewBasis basis, Point viewport, Point pixel);
[[nodiscard]] Point logicalPixelAtProjected(View view, ViewBasis basis, Point viewport, Point projected);
// Bounding box of the visible footprint, in the world copy around view.center.
[[nodiscard]] Bounds viewportBounds(View view, Point viewport, double pixelMargin = 0.0);
// Logical pixels from the screen center to the nearest point of bounds, zero
// when bounds contain the center. Ranks work so the middle of the screen goes first.
[[nodiscard]] double screenDistance(View view, Bounds bounds);

class Navigation {
public:
    // Disabling relief keeps the chart camera below its relief threshold. Apply the
    // same limit to every gesture, fitted view and restored session.
    void setReliefEnabled(bool enabled);
    void setReliefStyle(ReliefStyle style);
    void fit(Bounds bounds, Point viewport, double viewportFraction = 0.88,
             double rotation = 0.0, double tilt = 0.0);
    void restore(View view, Point viewport);
    void setViewport(Point viewport);
    void pan(Point pixels);
    void zoom(double factor, Point anchor);
    void orient(double rotationDelta, double tiltDelta, Point anchor);
    void transform(double factor, Point from, Point to, double rotationDelta = 0.0, double tiltDelta = 0.0);

    [[nodiscard]] View view() const {
        auto result = view_;
        if (reliefIsPlanar(result.relief.mode)) result.tilt = 0;
        return result;
    }
    [[nodiscard]] Point viewport() const { return viewport_; }
    [[nodiscard]] Point worldAt(Point screen) const;

private:
    void constrain();

    Point viewport_{1.0, 1.0};
    View view_;
    bool reliefEnabled_{true};
};

[[nodiscard]] Bounds combinedBounds(std::span<const Bounds> bounds);

} // namespace chart
