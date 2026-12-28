#pragma once

#include "terrain/height_tile.hpp"

#include <filesystem>
#include <optional>
#include <stop_token>

namespace chart {

// IGLD85 is a height reference, not the zero for soundings. Use the
// chart's own low-water plane, which differs from one lake to another.
std::optional<double> chartLowWaterPlane(std::string_view notes);
void exportChartDepths(const std::filesystem::path& installed, const std::filesystem::path& output);
std::shared_ptr<const HeightTile> refinePackedTerrain(const HeightTile& parent, TerrainTileId id);
std::shared_ptr<const HeightTile> applyChartDepths(const std::filesystem::path& database,
    std::shared_ptr<const HeightTile> tile, std::stop_token stop = {});
std::shared_ptr<const HeightTile> applyInstalledDepths(std::shared_ptr<const HeightTile> tile,
    std::stop_token stop);

} // namespace chart
