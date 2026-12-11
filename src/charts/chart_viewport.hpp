/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <algorithm>
#include <array>

namespace chart {

// Longitude and latitude in degrees. West greater than east crosses the antimeridian.
struct ChartArea {
    double west;
    double south;
    double east;
    double north;

    bool operator==(const ChartArea&) const = default;
};

struct ChartViewport {
    ChartArea area;
    unsigned maxUsageBand;
    std::optional<std::pair<double, double>> center{}; // Longitude and latitude in degrees.
    std::optional<View> view{}; // Orders visible cells from the middle of the screen outward.
    std::optional<ChartPageRequest> meshViewport{};

    bool operator==(const ChartViewport&) const = default;
};

struct ChartViewSelection {
    // Every chart the view needs, nearest the middle of the screen first.
    std::vector<std::string> visible;
    std::vector<std::string> nearby;
    // Bands up to this one are preferred; finer visible charts fill gaps.
    unsigned targetBand{};
    // Charts that would cover part of the view but cannot be loaded now.
    std::vector<std::string> unavailable;
    // More charts were needed than one view may load.
    bool truncated{};
};

enum class ChartSelectionPurpose { display, safety };

// Recent movement of the view, used to rank nearby cells for prefetch.
struct ChartMotion {
    double east{}; // Direction of travel over the ground, in any unit. Zero when still.
    double north{};
    int zoom{}; // Positive while zooming in, negative while zooming out.
};

inline unsigned chartBandForScale(double scale) {
    constexpr std::array bandScales{2'000'000.0, 700'000.0, 200'000.0, 65'000.0, 15'000.0};
    return 1U + static_cast<unsigned>(std::ranges::count_if(bandScales, [&](double limit) { return scale <= limit; }));
}

} // namespace chart
