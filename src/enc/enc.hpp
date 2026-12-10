/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"
#include "portrayal/portrayal_settings.hpp"

#include <filesystem>
#include <stop_token>

namespace chart {

struct ChartDataset;

// Read the S-57 base cell and the numbered updates beside it.
Chart compileEnc(const std::filesystem::path& baseCell, std::stop_token stop = {},
                 const ChartDataset* ingested = nullptr, const PortrayalSettings& settings = {});

} // namespace chart
