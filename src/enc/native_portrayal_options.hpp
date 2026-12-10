/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/palette.hpp"
#include "portrayal/portrayal_settings.hpp"

#include <optional>
#include <cstdint>

namespace chart {

struct NativePortrayalOptions {
    ChartPalette palette{ChartPalette::day};
    std::optional<double> safety_depth;
    std::optional<double> safety_contour;
    std::optional<double> shallow_contour;
    std::optional<double> deep_contour;
    std::optional<bool> two_shades;
    std::optional<bool> shallow_pattern;
    std::optional<bool> show_contour_labels;
    std::optional<bool> simplified_symbols;
    std::optional<bool> plain_boundaries;
    std::optional<bool> data_quality;
    std::optional<bool> shallow_water_dangers;
    std::optional<PortrayalDateRange> date_range;
    unsigned labelScale{100};

    bool operator==(const NativePortrayalOptions&) const = default;
};

// Include every compile-time portrayal input. Some visual controls (for
// example dated features and point styles) can change the depiction of hazards.
struct SafetyConfiguration {
    std::uint64_t revision{};
    NativePortrayalOptions portrayal;
};

} // namespace chart
