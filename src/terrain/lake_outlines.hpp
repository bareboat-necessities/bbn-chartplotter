/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "terrain/height_tile.hpp"

#include <memory>
#include <stop_token>

namespace chart {

// A simplified outline may fill a gap, never erase a charted island,
// exclusion, drying area or survey. The level is for display only.
enum class LakeConstraint : std::uint8_t { none, blocked, water };
using LakeConstraints = std::array<LakeConstraint, HeightTile::side * HeightTile::side>;

// Error estimates for a raw parent and child are invalid if either may use a lake.
bool lakeOverlayPossible(TerrainTileId id);

bool isLandModel(const SharedName& name);

std::shared_ptr<const HeightTile> applyLakeOutlines(std::shared_ptr<const HeightTile> tile,
    std::stop_token stop = {}, const LakeConstraints* constraints = nullptr);

} // namespace chart
