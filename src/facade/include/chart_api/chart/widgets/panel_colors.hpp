/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chart_api/chart/palette.hpp>
#include <chart_api/chart/drawing.hpp>

namespace chart::widgets {

// Opaque colors that floating panels share. A widget adds its own accents.
struct PanelColors {
    std::uint32_t base, edge, control, ink;
};

[[nodiscard]] constexpr PanelColors panelColors(ChartPalette palette) {
    if (palette == ChartPalette::night)
        return {color(21, 12, 13), color(104, 54, 45), color(48, 25, 23), color(223, 148, 113)};
    if (palette == ChartPalette::dusk)
        return {color(12, 23, 34), color(72, 94, 112), color(30, 52, 68), color(222, 229, 233)};
    return {color(11, 27, 38), color(98, 127, 144), color(32, 59, 76), color(242, 247, 250)};
}

[[nodiscard]] constexpr std::uint32_t withAlpha(std::uint32_t rgba, unsigned alpha) {
    return (rgba & 0x00ffffffU) | (alpha << 24U);
}

} // namespace chart::widgets
