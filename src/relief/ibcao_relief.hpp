/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <filesystem>
#include <stop_token>
#include <string>

namespace chart {

// IBCAO v5.2 Arctic survey windows, in the source's native polar grid.
[[nodiscard]] bool ibcaoMayCover(Bounds geographic);
[[nodiscard]] bool downloadIbcaoRelief(Bounds geographic, const std::filesystem::path& destination,
                                      std::stop_token stop);

namespace ibcao_detail {

// Source folders follow CEDA's release layout. A local root also permits a
// deterministic test of both sides of an official split-tile boundary.
[[nodiscard]] bool writeSurveyWindow(Bounds geographic, const std::filesystem::path& destination,
                                     std::stop_token stop, const std::string& sourceRoot);

} // namespace ibcao_detail
} // namespace chart
