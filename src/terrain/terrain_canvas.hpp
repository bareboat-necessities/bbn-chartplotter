/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "relief/relief_loader.hpp"
#include "terrain/terrain_engine.hpp"

namespace chart {

struct TerrainCanvasOptions {
    std::filesystem::path cacheDirectory;
    std::shared_ptr<ResourceManager> resources;
    std::function<void()> wake;
    ReliefProviderSelection providers{defaultReliefProviders()};
    ReliefDatumSource datums;
    unsigned prefetchNm{};
    bool offline{};
    bool viewportOnly{};
};

struct TerrainCanvasFrame {
    TerrainFrame surface;
    std::optional<std::vector<std::shared_ptr<const ReliefMesh>>> constrained;
    std::optional<std::vector<Bounds>> protectedNauticalAreas;
    ReliefDatumSummary datum;
    std::size_t resourceLimited{};
    bool regionalAvailable{};
    bool regionalReady{};
    bool regionalReadyChanged{};
};

// One canvas-side control point for relief. The heightfield supplies visual
// coverage. The regional adapter still supplies detailed, datum-aware chart
// surfaces during the migration to normalized terrain tiles.
class TerrainCanvas {
public:
    TerrainCanvas(WorkerPool& preparation, TerrainCanvasOptions options);
    ~TerrainCanvas();

    void addChart(const Chart& chart);
    [[nodiscard]] TerrainCanvasFrame update(View view, Point logicalSize, Activity charts,
                                             bool active, bool approaching, bool regional);
    // On the canvas thread after a submission. Returns true when a
    // normalized regional surface was included in the presentation.
    bool confirmPresentation(const std::function<bool(TerrainTileId, const HeightTile*)>& presented);
    void cancel();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

// Prewarm the normalized worldwide tiles selected for a headless area.
// Any completely available ancestor still counts as usable coverage.
[[nodiscard]] std::size_t prepareWorldTerrain(WorkerPool& workers, const std::filesystem::path& cache,
                                              const std::shared_ptr<ResourceManager>& resources,
                                              View view, Point logicalSize);

} // namespace chart
