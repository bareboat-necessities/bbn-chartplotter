/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/portrayal_settings.hpp"
#include "portrayal/scene.hpp"

#include <filesystem>
#include <optional>
#include <stop_token>

namespace chart {

struct Chart1Patterns;
struct ChartDataset;

// GDAL S-57 preserves an explicitly empty numeric attribute with this sentinel.
inline constexpr int s57_empty_number = 2'147'483'641;

// An optional input/output layout for reading multiple cells in one projection.
// Coverage geometries are in projected metres and encoded as WKB.
struct EncCellLayout {
    std::optional<EncOrigin> origin;
    ChartBounds geometry_bounds;
    double metres_per_mm{};
    unsigned usage_band{};
    std::vector<std::vector<std::uint8_t>> data_coverage;
    std::vector<std::vector<std::uint8_t>> no_data_coverage;
};

// Portray a normalized ENC dataset with updates from the base cell directory.
// Without feature_info, EncScene::features stays empty, which saves projecting
// and serialising every feature when no feature query will be made.
EncScene read_enc(const std::filesystem::path& base_cell, EncCellLayout* layout,
                  const Chart1Patterns* patterns, const PortrayalSettings& settings, bool feature_info = true,
                  const ChartDataset* ingested = nullptr, std::stop_token stop = {});

} // namespace chart
