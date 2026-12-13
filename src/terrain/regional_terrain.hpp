/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "terrain/height_tile.hpp"

#include <memory>
#include <optional>
#include <stop_token>
#include <vector>

class OGRSpatialReference;

namespace chart {

enum class ReliefProvider;
struct RegionalReliefInputs;
struct ReliefRaster;

// Source conversion and sampling are shared with constrained relief while
// the regional raster-only surfaces migrate to the terrain heightfield.
[[nodiscard]] std::vector<float> sampleRegionalElevation(
    const ReliefRaster& source, Bounds bounds, const OGRSpatialReference& target, int intervals, int halo,
    std::optional<float> coverageValue, std::stop_token stop);

// Identify a validated combined land and water raster supported by the
// chart-free heightfield path. This metadata check does no I/O.
[[nodiscard]] std::optional<ReliefProvider> regionalTerrainProvider(const ReliefRaster& raster) noexcept;

// Selects the sole eligible source for a chart-free anchor.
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
