/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"
#include "enc/tile_spool.hpp"
#include "portrayal/portrayal_settings.hpp"

#include <filesystem>
#include <stop_token>

namespace chart {

struct ChartDataset;
struct ChartRecordSource;

// Read the S-57 base cell and the numbered updates beside it.
Chart compileEnc(const std::filesystem::path& baseCell, std::stop_token stop = {},
                 const ChartDataset* ingested = nullptr, const PortrayalSettings& settings = {});

// Prepare basic portrayal from the staged records, handing off completed mesh
// chunks through sink. The returned chart contains metadata and aggregate bounds.
Chart compileEnc(const std::filesystem::path& baseCell, const ChartRecordSource& records,
                 const TileSink& sink, const std::filesystem::path& workspace, std::stop_token stop,
                 const PortrayalSettings& settings = {});

} // namespace chart
