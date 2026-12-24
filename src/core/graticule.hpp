/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/coordinates.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace chart {

// Graticule angles are whole thousandths of an arc minute, about 1.9 m of
// latitude. Integers keep every division and its label exact.
inline constexpr std::int64_t graticuleMinute = 1'000;
inline constexpr std::int64_t graticuleDegree = 60 * graticuleMinute;

enum class GraticuleAxis { longitude, latitude };
enum class GraticuleRank { line, bar, tick };

// Labelled lines, the alternating bars of the frame scale, and its ticks.
// Each interval divides the one before it.
struct GraticuleInterval {
    std::int64_t line{};
    std::int64_t bar{};
    std::int64_t tick{};

    bool operator==(const GraticuleInterval&) const = default;
};

struct GraticuleDivision {
    std::int64_t angle{};
    GraticuleRank rank{};

    bool operator==(const GraticuleDivision&) const = default;
};

// The finest interval whose lines keep the minimum spacing. Both lengths use
// the caller's display unit, such as pixels or points.
[[nodiscard]] GraticuleInterval graticuleInterval(double lengthPerAngle, double minimumSpacing);
[[nodiscard]] std::vector<GraticuleDivision> graticuleDivisions(double lowest, double highest,
                                                                const GraticuleInterval& interval);
// The dark bars between two angles. Their phase starts at zero degrees, so
// they stay in place while the chart moves.
[[nodiscard]] std::vector<std::pair<double, double>> graticuleBars(double lowest, double highest,
                                                                   const GraticuleInterval& interval);
// Degrees and decimal minutes, for example 54°10.5′N, rounded to the resolution.
// Longitudes beyond the date line wrap.
[[nodiscard]] std::string graticuleLabel(double angle, GraticuleAxis axis, std::int64_t resolution);

// The scale along one side of the frame, in logical pixels along that side.
struct GraticuleScale {
    struct Division {
        double at{};
        GraticuleRank rank{};
        std::string label; // Empty unless this is a line.
    };
    GraticuleAxis axis{};
    std::vector<std::pair<double, double>> bars;
    std::vector<Division> divisions;
};

struct Graticule {
    enum Side { top, left, bottom, right };
    // Segments clipped to the frame, on the sea-level plane.
    std::vector<std::array<Point, 2>> lines;
    std::array<GraticuleScale, 4> sides;
};

// Lines and scales for a frame in logical pixels, with y increasing downwards
// from `south` to `north`. On a rotated chart each side shows the coordinate
// that changes most along it.
[[nodiscard]] Graticule layoutGraticule(const ChartCoordinates& coordinates, const Bounds& frame);

} // namespace chart
