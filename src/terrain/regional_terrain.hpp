/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "terrain/height_tile.hpp"

#include <memory>
#include <optional>
#include <stop_token>

namespace chart {

enum class ReliefProvider;
struct RegionalReliefInputs;
struct ReliefRaster;

// Selects a provider for the chart-free heightfield path from validated raster metadata.
[[nodiscard]] std::optional<ReliefProvider> regionalTerrainProvider(const ReliefRaster& raster) noexcept;

// Identifies the first eligible visual donor in acquisition priority order.
[[nodiscard]] const ReliefRaster* regionalTerrainRaster(const RegionalReliefInputs& anchor) noexcept;

// Compares ordered eligible donors and any Copernicus refinements of GEBCO.
[[nodiscard]] bool sameRegionalTerrainRasters(const RegionalReliefInputs& a, const RegionalReliefInputs& b);

// The keys cover the canonical tile content and the ordered validated files.
// Calls inspect raw file identities and belong on a preparation worker.
[[nodiscard]] std::optional<std::string> regionalTerrainGeneration(
    const HeightTile& world, const RegionalReliefInputs& anchor);

// Compose an anchor using the first usable donor with complete interior
// coverage. Copernicus can refine GEBCO land inside its native border.
// Outer knots and halo retain the canonical worldwide samples.
[[nodiscard]] std::shared_ptr<const HeightTile> composeRegionalTerrain(
    const HeightTile& world, const RegionalReliefInputs& anchor, std::stop_token stop = {});

} // namespace chart
