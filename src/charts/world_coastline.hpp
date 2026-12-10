/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

namespace chart {

inline constexpr unsigned worldCoastlinePaletteIndex = paletteTokenCount - 1;

// Shared immutable geometry for the background behind chart coverage.
[[nodiscard]] const Chart& worldCoastline();
[[nodiscard]] std::uint32_t worldCoastlineColor(std::uint32_t background);

} // namespace chart
