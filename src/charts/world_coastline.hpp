/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"
#include "portrayal/palette.hpp"

namespace chart {

inline constexpr unsigned worldCoastlinePaletteIndex = paletteTokenCount - 1;

// Shared immutable geometry for the background behind chart coverage.
[[nodiscard]] const Chart& worldCoastline();
// Background without the symbols of a chart.
[[nodiscard]] std::uint32_t noDataColor(ChartPalette palette);
[[nodiscard]] std::uint32_t worldCoastlineColor(std::uint32_t background);

} // namespace chart
