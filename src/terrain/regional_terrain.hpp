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

// Selects the first supported visual donor in acquisition priority order.
[[nodiscard]] const ReliefRaster* regionalTerrainRaster(const RegionalReliefInputs& anchor) noexcept;

// The keys cover the canonical tile content and the validated regional file.
// Calls inspect the raw file identity and belong on a preparation worker.
[[nodiscard]] std::optional<std::string> regionalTerrainGeneration(
    const HeightTile& world, const RegionalReliefInputs& anchor);

// Compose one exact anchor. Its outer knots and halo stay byte-for-byte
// canonical. A tile without complete interior regional samples keeps its
// existing world terrain. The result is an approximate visual surface.
[[nodiscard]] std::shared_ptr<const HeightTile> composeRegionalTerrain(
    const HeightTile& world, const RegionalReliefInputs& anchor, std::stop_token stop = {});

} // namespace chart
