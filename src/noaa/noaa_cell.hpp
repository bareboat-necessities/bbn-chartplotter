/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <string>
#include <string_view>

namespace chart {

// Upper-case and check an eight-character NOAA ENC identifier such as US5BOSCD.
std::string normalizeNoaaCell(std::string_view cell);

} // namespace chart
