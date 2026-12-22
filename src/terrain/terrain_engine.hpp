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
struct TerrainErrorCertificates;
struct TerrainSurfaceApproximation;

using TerrainLoadTile = std::function<std::shared_ptr<const HeightTile>(TerrainTileId, std::stop_token)>;

struct TerrainEngineOptions {
    TerrainLoadTile load;
    // Runs on a worker. Post a notification to the canvas thread and return.
    std::function<void()> wake;
    std::shared_ptr<ResourceManager> resources;
    unsigned maxZoom{14};
    std::size_t maxVisibleTiles{384};
    std::size_t maxResidentTiles{768};
    std::size_t maxPending{12};
    std::chrono::milliseconds retryDelay{std::chrono::seconds(30)};
    // Finest installed worldwide tier, published independently of tile I/O.
    std::function<double()> availableWorldResolution{};
    // Maximum geometric approximation in drawable pixels. Zero uses the
    // distance and source-spacing cut without projected-error simplification.
    double projectedErrorPixels{};
    std::function<std::shared_ptr<const TerrainErrorCertificates>()> errorCertificates{};
    std::function<bool(TerrainTileId)> certificateEligible{};
    // Worker callback for a verified child/parent measurement.
    std::function<void(const HeightTile&, const TerrainSurfaceApproximation&)> recordErrorCertificate{};
    // Local material boundaries can be finer than the elevation source.
    std::function<int(TerrainTileId)> surfaceDetailZoom{};
    // A prepared world tier can limit refinement outside higher detail sources.
    std::function<bool(TerrainTileId)> beyondWorldTier{};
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
    [[nodiscard]] TerrainFrame frame(View view, Point logicalSize, bool enabled,
                                     bool warmFallback = false, Point drawableSize = {});

    // A source change makes loaded tiles eligible for refresh while their old
    // coverage stays available. Presentation changes do not call this method.
    void invalidate();
    // Refresh live tiles, active jobs and negative results intersecting these
    // source domains. Regional sources can contribute to ancestors below the
    // worldwide root and refine multiple descendant tiles.
    void invalidateRegions(std::span<const TerrainTileId> domains);
    void invalidateTiles(const std::function<bool(TerrainTileId)>& affected);

    // Permit selection to reach finer sources through coarse ancestors.
    // Once discovered, detail continues according to the source's resolution.
    void setDetailDomains(std::span<const TerrainTileId> domains);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
