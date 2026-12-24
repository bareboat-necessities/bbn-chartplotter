/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chrono>
#include <optional>
#include <string_view>

namespace chart {

struct PortrayalDateRange {
    std::chrono::sys_days first;
    std::chrono::sys_days last;

    bool operator==(const PortrayalDateRange&) const = default;
};

struct PortrayalSettings {
    double safety_depth{30.0};
    double safety_contour{30.0};
    double shallow_contour{5.0};
    double deep_contour{30.0};
    bool two_shades{};
    bool shallow_pattern{};
    bool show_contour_labels{};
    bool simplified_symbols{true};
    bool plain_boundaries{true};
    bool chart_one{};
    std::optional<bool> data_quality;
    bool shallow_water_dangers{};
    bool paper_isogonics{};
    bool paper_annotations{};
    std::optional<PortrayalDateRange> date_range;
    // The language of S-101 names, as s101Language() returns it.
    std::string_view language{"eng"};
};

// Used when catalogue rules are unavailable. Keep the requested depth
// separate from the next deeper contour actually present in this cell.
enum class DepthShade { veryShallow, mediumShallow, mediumDeep, deep };

constexpr DepthShade depthShade(double minimum, std::optional<double> maximum,
                                const PortrayalSettings& settings, double effectiveSafetyContour) {
    const auto beyond = [&](double contour) {
        return minimum >= contour && (!maximum || *maximum > contour);
    };
    if (beyond(effectiveSafetyContour)) {
        return settings.two_shades || beyond(settings.deep_contour) ? DepthShade::deep : DepthShade::mediumDeep;
    }
    return !settings.two_shades && beyond(settings.shallow_contour) ? DepthShade::mediumShallow : DepthShade::veryShallow;
}

} // namespace chart
