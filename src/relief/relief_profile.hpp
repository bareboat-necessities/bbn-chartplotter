/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>

namespace chart {

// Process-wide relief preparation counters for --profile. Every update is a
// relaxed atomic add, so instrumented code costs the same whether or not a
// report is printed, and worker threads never wait on each other.
namespace relief_profile {

enum class Stage : std::uint8_t {
    encPrepare,     // A complete ENC relief preparation, cache misses only.
    encRead,        // Opening the source and loading metadata for the partition.
    encGeometry,    // Coverage, land and water polygons.
    encObservations,// Soundings, contours, hazards and shorelines.
    encDepthGrid,   // The charted depth surface and its raster.
    encCacheRead,   // Prepared observations read back from disk.
    meshPrepare,    // A complete relief tile, including cache reads.
    meshCacheRead,
    meshSelect,     // Choosing per-tile ENC observations, shorelines and masks.
    meshCoast,      // Clipping and uniting the ENC land and water masks.
    meshSample,     // Sampling and fusing the elevation rasters.
    meshNetcdf,     // NetCDF to GeoTIFF conversion of regional grids.
    meshDatum,      // Vertical datum normalization.
    meshPartition,  // Splitting grid squares along charted coastlines.
    meshControls,   // Inserting ENC depth observations.
    meshShorelines, // Pinning shorelines that are not polygon edges.
    meshFinish,     // Triangulation, normals and presentation.
    meshCacheWrite,
    meshStitch,      // Reconciling shared edges, off the render thread.
    viewportUpdate, // ReliefLoader::requestViewport on the interaction thread.
    datumFetch,     // Waiting for NOAA VDatum to answer a tile's missing nodes.
    count
};

enum class Counter : std::uint8_t {
    encPrepared,
    encCacheHits,
    meshesBuilt,
    meshCacheHits,
    meshesPublished,
    meshesDiscarded,   // Finished, but stale or cancelled before publication.
    rasterSamples,     // Raster sampling passes over a tile grid.
    controlsConsidered,// ENC observations examined while selecting a tile's inputs.
    controlsInserted,
    shorelineSegments, // Shoreline segments examined while selecting a tile's inputs.
    partitionedCells,
    datumNormalized,   // Sources or observations moved to a tile's frame by a model.
    datumIdentity,     // Sources already in the tile's frame.
    datumUnavailable,  // Sources or observations kept out of fusion.
    sourceScans,       // ENC relief sources visited while updating the viewport.
    viewportUpdates,
    vdatumRequests,    // Queries sent to NOAA VDatum.
    vdatumDiskHits,    // Shared, compatible nodes read from the disk cache.
    vdatumRequestsAvoided, // Another worker published an in-flight node.
    trianglesBuilt,   // Faces emitted by relief mesh builds, excluding cache hits.
    offshoreTrianglesSaved, // Dense grid faces avoided by simplification.
    coverageWarps,    // Warps that substituted a certified constant band.
    count
};

// Memory held by relief at one time, with its peak since the last reset.
enum class Gauge : std::uint8_t {
    meshBytes,        // Relief meshes held by the loader for visible tiles.
    observationBytes, // ENC observations decoded into memory.
    count
};

struct Snapshot {
    std::array<double, static_cast<std::size_t>(Stage::count)> seconds{};
    std::array<std::uint64_t, static_cast<std::size_t>(Stage::count)> calls{};
    std::array<std::uint64_t, static_cast<std::size_t>(Counter::count)> counters{};
    std::array<std::int64_t, static_cast<std::size_t>(Gauge::count)> current{};
    std::array<std::int64_t, static_cast<std::size_t>(Gauge::count)> peak{};
};

void add(Stage stage, std::chrono::steady_clock::duration elapsed) noexcept;
void count(Counter counter, std::uint64_t amount = 1) noexcept;
void adjust(Gauge gauge, std::int64_t delta) noexcept;
[[nodiscard]] Snapshot snapshot() noexcept;
void reset() noexcept;
// One line per stage with its total time and number of calls, then the counters.
[[nodiscard]] std::string report(const Snapshot& snapshot);

class Scope {
public:
    explicit Scope(Stage stage) noexcept : stage_(stage), start_(std::chrono::steady_clock::now()) {}
    ~Scope() { add(stage_, std::chrono::steady_clock::now() - start_); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    Stage stage_;
    std::chrono::steady_clock::time_point start_;
};

} // namespace relief_profile
} // namespace chart
