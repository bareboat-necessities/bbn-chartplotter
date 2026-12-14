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
    unsigned prefetchNm{};
    bool offline{};
    bool viewportOnly{};
};

struct TerrainCanvasFrame {
    TerrainFrame surface;
    std::size_t resourceLimited{};
    bool regionalReady{};
    bool regionalReadyChanged{};
};

// Streams normalized world and regional heights for one chart canvas.
class TerrainCanvas {
public:
    TerrainCanvas(WorkerPool& preparation, TerrainCanvasOptions options);
    ~TerrainCanvas();

    void setCharts(std::span<const std::shared_ptr<const Chart>> charts);
    [[nodiscard]] TerrainCanvasFrame update(View view, Point logicalSize, Activity charts,
                                             bool active, bool approaching, bool regional, Point drawableSize = {});
    // On the canvas thread after a submission. Returns true when a
    // normalized regional surface was included in the presentation.
    bool confirmPresentation(const std::function<bool(TerrainTileId, const HeightTile*)>& presented);
    // On the canvas thread. Stops streaming and leaves subsequent updates empty.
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
