/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chart_api/chart/map_types.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iterator>
#include <optional>

namespace chart::app {

inline constexpr double maximumMagnification = 4;

// How much larger than usual the viewer appears to somebody with weak eyesight
// or far from the display. All sizes multiply the scale of the display itself.
struct Magnification {
    double factor{1};                // Text, panels and the chart.
    std::optional<double> symbols{}; // Chart symbols, soundings and names. Empty follows the factor.
    std::optional<double> buttons{}; // Buttons without small text. Empty follows it at half the rate.

    [[nodiscard]] double symbolSize() const { return symbols.value_or(factor); }
    // A button that is large enough to hit gains less from more size than a
    // small letter does, and it covers more of the chart.
    [[nodiscard]] double buttonSize() const { return buttons.value_or(1 + (factor - 1) / 2); }

    bool operator==(const Magnification&) const = default;
};

// The factor after a step up or down, for keys and the touch menu.
[[nodiscard]] inline double stepMagnification(double factor, bool larger) {
    constexpr std::array steps{1., 1.25, 1.5, 1.75, 2., 2.5, 3., maximumMagnification};
    if (larger) {
        const auto next = std::ranges::upper_bound(steps, factor + 1e-6);
        return next == steps.end() ? steps.back() : *next;
    }
    const auto next = std::ranges::lower_bound(steps, factor - 1e-6);
    return next == steps.begin() ? steps.front() : *std::prev(next);
}

// Round for the touch menu, which has a single button for it.
[[nodiscard]] inline double cycleMagnification(double factor) {
    for (const double next : {1.5, 2., 3.}) if (next > factor + 1e-6) return next;
    return 1;
}

struct FittedMagnification {
    double window;  // Scale of the whole window. See setWindowScale.
    double symbols; // Sizes in the logical pixels of that scale.
    double buttons;
};

// Panels need this many logical pixels across. See automaticWindowScale.
inline constexpr double minimumLogicalSide = 320;

// The panels stop growing where they would no longer fit. Chart symbols and
// buttons still reach their own size, because they need no such room.
[[nodiscard]] inline FittedMagnification fitMagnification(const Magnification& wanted, double displayScale, Point window) {
    const auto room = std::floor(std::min(window.x, window.y) / displayScale / minimumLogicalSide * 20) / 20;
    const auto factor = std::clamp(wanted.factor, 1., std::max(1., room));
    return {displayScale * factor, wanted.symbolSize() / factor, wanted.buttonSize() / factor};
}

// What to save after the user changed the magnification of this run. Sizes that
// the user left alone can come from the command line, which is for one run only.
[[nodiscard]] inline Magnification rememberedMagnification(Magnification saved, const Magnification& before,
                                                            const Magnification& after) {
    if (after.factor != before.factor) return after;
    if (after.symbols != before.symbols) saved.symbols = after.symbols;
    if (after.buttons != before.buttons) saved.buttons = after.buttons;
    return saved;
}

// The choice of the last session, kept beside its last view.
[[nodiscard]] std::optional<Magnification> readMagnification(const std::filesystem::path& cacheDirectory);
void writeMagnification(const std::filesystem::path& cacheDirectory, const Magnification& magnification);

} // namespace chart::app
