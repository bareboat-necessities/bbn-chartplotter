/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "terrain/height_tile.hpp"

#include <chrono>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>
#include <vector>

namespace chart {

class ResourceManager;
class WorkerPool;

using TerrainLoadTile = std::function<std::shared_ptr<const HeightTile>(TerrainTileId, std::stop_token)>;

struct TerrainEngineOptions {
    TerrainLoadTile load;
    // Runs on a worker. Post a notification to the canvas thread and return.
    std::function<void()> wake;
    std::shared_ptr<ResourceManager> resources;
    unsigned maxZoom{14};
    std::size_t maxVisibleTiles{96};
    std::size_t maxResidentTiles{256};
    std::size_t maxPending{12};
    std::chrono::milliseconds retryDelay{std::chrono::seconds(30)};
};

struct TerrainFrame {
    // Coarsest first. Keep covering ancestors even when their descendants are
    // decoded. The renderer chooses replacements from its own GPU residency.
    std::vector<std::shared_ptr<const HeightTile>> tiles;
    std::size_t pending{}; // Scheduled or waiting for an available worker slot.
    std::size_t missing{};
    std::size_t resourceLimited{};
    bool changed{};
};

// The host creates, updates and destroys the engine on its canvas thread.
// Tile acquisition and decoding run on the shared worker pool, which must
// outlive the engine.
class TerrainEngine {
public:
    TerrainEngine(WorkerPool& workers, TerrainEngineOptions options);
    ~TerrainEngine();

    TerrainEngine(const TerrainEngine&) = delete;
    TerrainEngine& operator=(const TerrainEngine&) = delete;

    // A host may warm the coarse draft while the canvas is still flat.
    // This performs only the root load at background priority.
    [[nodiscard]] TerrainFrame frame(View view, Point logicalSize, bool enabled, bool warmFallback = false);

    // A source change makes loaded tiles eligible for refresh while their old
    // coverage stays available. Presentation changes do not call this method.
    void invalidate();
    void invalidateTiles(std::span<const TerrainTileId> tiles);

    // Permit the engine to reach locally finer sources through coarser
    // ancestors. Every child on the path must still fit its CDLOD band.
    // Exact anchors supersede any world-only descendants.
    void setDetailAnchors(std::span<const TerrainTileId> tiles);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
