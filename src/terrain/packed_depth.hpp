#pragma once

#include "terrain/height_tile.hpp"

#include <array>
#include <string_view>
#include <filesystem>
#include <optional>
#include <stop_token>

namespace chart {

// Stable on-disk IDs. Names are stored once in the chart reference index.
enum class DepthKind : unsigned { coverage, land, unsurveyed, area, dredged, contour, sounding };
inline constexpr std::array<std::string_view, 7> depthKinds{
    "M_COVR","LNDARE","UNSARE","DEPARE","DRGARE","DEPCNT","SOUNDG"};
inline std::string_view depthKindName(DepthKind kind) { return depthKinds.at(static_cast<unsigned>(kind)); }

// IGLD85 is a height reference, not the zero for soundings. Use the
// chart's own low-water plane, which differs from one lake to another.
std::optional<double> chartLowWaterPlane(std::string_view notes);
void exportChartDepths(const std::filesystem::path& installed, const std::filesystem::path& output);
std::shared_ptr<const HeightTile> refinePackedTerrain(const HeightTile& parent, TerrainTileId id);
std::shared_ptr<const HeightTile> applyChartDepths(const std::filesystem::path& database,
    std::shared_ptr<const HeightTile> tile, std::stop_token stop = {});
} // namespace chart
