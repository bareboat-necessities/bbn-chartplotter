/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace chart {

enum class ChartPalette { day, dusk, night };

std::string_view palette_name(ChartPalette palette);

}
