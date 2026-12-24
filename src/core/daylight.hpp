/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/coordinates.hpp"

#include <chrono>

namespace chart {

using UtcTime = std::chrono::sys_time<std::chrono::milliseconds>;

[[nodiscard]] inline UtcTime utcNow() {
    return std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
}

// Where the sun is overhead, within about 0.02 degrees from 1950 to 2050.
[[nodiscard]] GeoPoint subsolarPoint(UtcTime utc);

// Strength of the night shadow, from 0 to 1. It is complete when the chart is
// zoomed all the way out and gone once less than half the world fits across.
[[nodiscard]] double nightShadowStrength(View view, Point viewport);

} // namespace chart
