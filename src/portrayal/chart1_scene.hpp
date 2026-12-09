/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/portrayal_settings.hpp"
#include "portrayal/scene.hpp"

#include <filesystem>
#include <span>

namespace chart {

struct Chart1Patterns;

// Compose the overview followed by the detailed cells in display priority order.
EncScene read_chart1(std::span<const std::filesystem::path> cells, const Chart1Patterns* patterns,
                      const PortrayalSettings& settings);

} // namespace chart
