/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "relief/relief_mesh.hpp"
#include "relief/relief_providers.hpp"
#include "relief/relief_stitch.hpp"
#include "relief/vdatum.hpp"
#include "scheduler/scheduler.hpp"

#include <chrono>
#include <compare>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string_view>
#include <utility>
#include <vector>

namespace chart {

class WorkerPool;
class ResourceManager;

// A square in the standard Web Mercator grid. X wraps, Y increases southward.
struct ReliefTile {
    int zoom{};
    int x{};
    int y{};
    auto operator<=>(const ReliefTile&) const = default;
};

struct ReliefSelection {
    std::vector<ReliefTile> visible;
    std::vector<ReliefTile> nearby;
};

[[nodiscard]] Bounds reliefTileBounds(ReliefTile tile);
[[nodiscard]] ReliefSelection selectReliefTiles(View view, Point logicalSize, unsigned prefetchNm);

// How the visible relief relates its sources to its datum frames.
struct ReliefDatumSummary {
    std::vector<std::string> frames; // Names of the visible meshes' datums, sorted.
    std::size_t omitted{};           // Visible tiles that left a source out, all or in part.
    std::size_t continued{};         // Visible tiles that continued a tidal datum over land.
    std::vector<std::string> unavailable; // Sources left out, sorted, at most a few.
    std::size_t mixedFrameEdges{};   // Shared edges whose tiles retain different physical frames.
    std::vector<ReliefBoundaryIssue> boundaries{};

    // One line for a status display, e.g. "Relief datum MLLW" or
    // "Relief datum MLLW | some elevations lack a datum conversion (3 tiles)".
    [[nodiscard]] std::string text() const;
    bool operator==(const ReliefDatumSummary&) const = default;
};

struct ReliefUpdate {
    std::vector<ReliefTile> visible;
    std::vector<std::pair<ReliefTile, std::shared_ptr<const ReliefMesh>>> meshes;
    bool ready{};
    std::size_t resourceLimited{};
    ReliefDatumSummary datum;
    // Charted tiles with datum omissions and no drawable terrain surface.
    std::vector<ReliefTile> unmeshedDatumTiles;
    std::size_t normalized{}; // Regional heightfields persisted in headless preparation.
};

class EncReliefData;

// Everything a tile mesh is built from. Equal inputs build the same mesh,
// so the loader compares them before rebuilding and names stored meshes by
// cacheKey: a change of any source file, edition, datum, datum model, frame
// or grid builds a new mesh.
struct ReliefMeshInputs {
    struct Layer {
        std::pair<std::uint32_t, int> resolution;
        std::shared_ptr<const EncReliefData> data;

        bool operator==(const Layer&) const = default;
    };

    VerticalDatum frame;
    std::shared_ptr<const VerticalDatumModel> model;
    std::vector<ReliefRaster> rasters;
    std::vector<Layer> enc;

    bool operator==(const ReliefMeshInputs& other) const;
    // Built in the same datum frame with the same model.
    [[nodiscard]] bool sameFrame(const ReliefMeshInputs& other) const;
    // nullopt when an input has no stable identity.
    [[nodiscard]] std::optional<std::string> cacheKey(ReliefTile tile, int gridIntervals) const;
};

// The datum frame of a tile: the sounding datum of the most detailed ENC
// cell with a documented one, else that of the most detailed cell, and
// EGM2008, the datum of the global regional grid, where no cell applies.
// Cells are in detail order, finest first, so the choice never depends on
// the order they were found or prepared in.
[[nodiscard]] VerticalDatum reliefFrame(std::span<const ReliefMeshInputs::Layer> cells);

// The vertical datum a 3DEP catalogue response gives for the DEMs under a
// request: NAVD 88 when every one says so, else unknown with their names.
// nullopt when the response names no datum (a service error or an empty
// catalogue), so it is not recorded and the next load asks again.
[[nodiscard]] std::optional<VerticalDatum> usgsCatalogueDatum(std::string_view response);

struct EncReliefCell {
    std::string name;
    Bounds bounds;
    EncSource source;
    std::uint32_t compilationScale{};
    std::uint32_t usageBand{};
    std::shared_ptr<const DatasetGeneration> generation{};
};

// ENC sources relief may use, kept apart from the 2D charts. Deactivating a
// chart for a coarser display band, or evicting its decoded geometry, keeps
// its source here, so relief keeps the finest ENC seen for an area while its
// prepared relief data stays on disk. A new edition of a source replaces the old.
class EncReliefSources {
public:
    // Returns true when the sources changed.
    bool add(const Chart& chart);
    [[nodiscard]] std::span<const EncReliefCell> cells() const { return cells_; }
    // Changes only when cells() changes.
    [[nodiscard]] std::uint64_t generation() const { return generation_; }

private:
    std::vector<EncReliefCell> cells_;
    std::uint64_t generation_{};
};

// Where each tile's datum model comes from: a fixed model for every tile,
// or NOAA VDatum answers for the tile, kept in the cache directory.
struct ReliefDatumSource {
    std::shared_ptr<const VerticalDatumModel> fixed{};
    VdatumTransport vdatum{};
    unsigned vdatumRequests{8}; // VDatum queries in flight at once.
    // How long after VDatum fails to ask again for the tiles left without it.
    std::chrono::steady_clock::duration vdatumRetry{std::chrono::seconds(30)};
    std::shared_ptr<const VerticalDatumModel> local{};
    VdatumCachePolicy vdatumPolicy{};
};

// Writes the elevation raster a request names to `destination`.
using ReliefDownload =
    std::function<void(std::string_view url, const std::filesystem::path& destination, std::stop_token stop)>;

using ReliefDownloadProgress = std::function<void(std::size_t completed, std::size_t total, std::string_view message)>;

// Cache the raw relief rasters and their source metadata for a geographic
// circle. The center is longitude/latitude in degrees. Use the raw tile grid
// the viewer uses for an overview of the area. No meshes are built.
void downloadReliefRasters(Point geographicCenter, double radiusNm, const std::filesystem::path& cache,
                           bool offline, const ResourceManager* resources,
                           const ReliefDownloadProgress& progress = {}, std::stop_token stop = {},
                           const ReliefDownload& download = {}, const ReliefDownload& metadata = {},
                           ReliefProviderSelection providers = defaultReliefProviders());

// Geographic coordinate bbox ordered west,south,east,north, in degrees.
// A west value greater than east crosses the antimeridian.
void downloadReliefRasters(Bounds geographicArea, const std::filesystem::path& cache,
                           bool offline, const ResourceManager* resources,
                           const ReliefDownloadProgress& progress = {}, std::stop_token stop = {},
                           const ReliefDownload& download = {}, const ReliefDownload& metadata = {},
                           ReliefProviderSelection providers = defaultReliefProviders());

struct ReliefPreparationResult {
    std::size_t ready{};
    std::size_t total{};
    std::size_t skipped{};
    std::size_t normalized{};
};

// Prepare or reopen terrain for every distinct cached raw relief tile. Only
// local rasters, cached datum models and the supplied ENC sources are used.
[[nodiscard]] ReliefPreparationResult prepareCachedRelief(WorkerPool& preparation, const std::filesystem::path& cache,
    std::span<const EncReliefCell> cells, ReliefDatumSource datums, std::shared_ptr<ResourceManager> resources,
    const ReliefDownloadProgress& progress = {}, std::stop_token stop = {}, bool normalize = true);

struct RegionalReliefRaster {
    ReliefProvider provider;
    ReliefRaster raster;

    bool operator==(const RegionalReliefRaster&) const = default;
};

struct RegionalReliefInputs {
    // The region for which the loader selected these sources. The raster's
    // georeference and mask describe its actual coverage.
    ReliefTile tile;
    std::vector<RegionalReliefRaster> rasters; // Higher-priority sources first.
    VerticalDatum frame;
    std::shared_ptr<const VerticalDatumModel> model;
    bool charted{}; // An applicable ENC source exists, including pending preparation.

    bool operator==(const RegionalReliefInputs& other) const;
};

using RegionalReliefCoverage = std::vector<RegionalReliefInputs>;

enum class RegionalTerrainState { unsupported, pending, presented };

// How tile rasters are downloaded. An empty download asks the servers over HTTPS.
struct ReliefRasterSource {
    ReliefDownload download{};
    // How long after a download fails to ask again for the tiles left without it.
    std::chrono::steady_clock::duration retry{std::chrono::seconds(30)};
    ReliefProviderSelection providers{defaultReliefProviders()};
    bool publishTerrainInputs{};
    // Defer mesh preparation while a heightfield for these exact inputs is
    // pending. Retire an existing raster mesh only once its replacement has
    // been presented. This runs under the loader lock and must be cheap,
    // nonthrowing, and must not call back into the loader.
    std::function<RegionalTerrainState(ReliefTile, std::span<const ReliefRaster>)> useTerrainHeightfield{};
    bool prewarmHeightfields{}; // Headless preparation has no renderer to acknowledge a tile.
};

class ReliefLoader {
public:
    ReliefLoader(WorkerPool& preparation, std::filesystem::path cacheDirectory,
                 bool offline, bool viewportOnly,
                 unsigned prefetchNm, std::function<void()> wake = {},
                 ReliefDatumSource datums = {}, ReliefRasterSource rasters = {},
                 std::shared_ptr<ResourceManager> resources = {});
    ~ReliefLoader();

    // Returns true when the set of visible tiles changes. Hidden relief
    // yields to visible chart work. Nearby tile I/O waits until charts are idle.
    bool requestViewport(View view, Point logicalSize, Activity charts, bool enabled,
                         std::span<const EncReliefCell> encCells = {});
    // The same with a registry's sources. Until the registry or the visible
    // tiles change, an update looks only at the sources it last found on them.
    bool requestViewport(View view, Point logicalSize, Activity charts, bool enabled,
                         const EncReliefSources& encSources);
    [[nodiscard]] std::optional<ReliefUpdate> take();
    // Uses raster metadata already verified by the source workers. Null means
    // no change. An empty snapshot clears coverage.
    [[nodiscard]] std::shared_ptr<const RegionalReliefCoverage> takeTerrainInputs();
    // Reevaluate the presentation policy after heightfields become visible or retire.
    void terrainPresentationChanged();
    void wait();
    void cancel();

private:
    friend ReliefPreparationResult prepareCachedRelief(WorkerPool&, const std::filesystem::path&,
        std::span<const EncReliefCell>, ReliefDatumSource, std::shared_ptr<ResourceManager>,
        const ReliefDownloadProgress&, std::stop_token, bool);
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
