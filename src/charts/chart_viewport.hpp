/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace chart {

// Longitude and latitude in degrees. West greater than east crosses the antimeridian.
struct ChartArea {
    double west;
    double south;
    double east;
    double north;

    bool operator==(const ChartArea&) const = default;
};

// Interactive choices are keyed by loader identity, independent of resident
// pages, provider switches and the lifetime of the on-screen controls.
struct ChartQuilt {
    std::set<std::string, std::less<>> hidden;
    std::string reference;
    bool single{};
    // Charts drawn in place of a newer S-57 or S-101 chart of the same cell.
    std::set<std::string, std::less<>> editions{};
};

// Value snapshot at the chart center, including usable sheets obscured by
// another chart. Bounds and optional polygon are in the view's longitude copy.
struct ChartStackEntry {
    std::string id;
    std::uint32_t scale{};
    unsigned band{};
    Bounds bounds;
    std::vector<std::uint8_t> polygon{};
    std::string name{};
    bool available{true}; // Keep a failed manual choice until it recovers or leaves the center.
    std::string sharedCell{}; // Set when both an S-57 and an S-101 chart show the cell.
    bool s101{};
    bool replaced{}; // The other one is drawn.

    bool operator==(const ChartStackEntry&) const = default;
};

struct ChartViewport {
    ChartArea area;
    unsigned maxUsageBand;
    std::optional<std::pair<double, double>> center{}; // Longitude and latitude in degrees.
    std::optional<View> view{}; // Orders visible cells from the middle of the screen outward.
    std::optional<ChartPageRequest> meshViewport{};
    std::optional<Point> logicalSize{}; // Displayed footprint including the relief margin.

    // Keep raster eligibility stable at printed-scale boundaries while the
    // camera moves. Sampling and projection always use the actual camera.
    double rasterSelectionScale{};
    // Shared unchanged across camera events. A new snapshot also triggers
    // selection at a stationary camera. Batch and download requests omit it.
    std::shared_ptr<const ChartQuilt> quilt{};

    bool operator==(const ChartViewport&) const = default;
};

struct ChartViewSelection {
    // Visible surface charts coarse to fine, centre out, then symbol margins.
    std::vector<std::string> visible;
    std::vector<std::string> nearby;
    // Bands up to this one are preferred; finer visible charts fill gaps.
    unsigned targetBand{};
    // Charts that would cover part of the view but cannot be loaded now.
    std::vector<std::string> unavailable;
    // More charts were needed than one view may load.
    bool truncated{};
    // Optional coarse coverage. Never counts toward completion.
    std::string preview{};
    std::vector<ChartStackEntry> stack{};
};

// Recent movement of the view, used to rank nearby cells for prefetch.
struct ChartMotion {
    double east{}; // Direction of travel over the ground, in any unit. Zero when still.
    double north{};
    int zoom{}; // Positive while zooming in, negative while zooming out.
};

inline double rasterScaleForView(double scale, double previous) {
    // A deliberate jump starts a new quilt. For small motions the 5% band
    // lets the current reference survive jitter in either direction.
    if (!(previous > 0 && scale > 0) || scale > 1.5 * previous || previous > 1.5 * scale) return scale;
    return std::clamp(previous, scale / 1.05, scale * 1.05);
}

inline unsigned chartBandForScale(double scale) {
    constexpr std::array bandScales{2'000'000.0, 700'000.0, 200'000.0, 65'000.0, 15'000.0};
    return 1U + static_cast<unsigned>(std::ranges::count_if(bandScales, [&](double limit) { return scale <= limit; }));
}

// A chart stays on screen this far beyond its band while the view zooms.
inline constexpr double chartBandHysteresis = 0.06;

// Usage-band promotion is optional viewport behavior. Compilation-scale band
// inference and feature-level source restrictions use their exact thresholds.
inline unsigned chartBandForViewScale(double scale, unsigned previousBand) {
    const auto band = chartBandForScale(scale);
    if (previousBand == 0 || previousBand > 6 || band == previousBand) return band;
    return band < previousBand
        ? std::min(previousBand, chartBandForScale(scale / (1 + chartBandHysteresis)))
        : std::max(previousBand, chartBandForScale(scale / (1 - chartBandHysteresis)));
}

} // namespace chart
