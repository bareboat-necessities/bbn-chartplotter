/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"
#include "core/raster.hpp"
#include "downloader/chart_provider.hpp"
#include "enc/native_portrayal_options.hpp"
#include "noaa/noaa_catalog.hpp"
#include "cache/freshness.hpp"
#include "scheduler/scheduler.hpp"

#include <exception>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string_view>
#include <unordered_map>

namespace chart {

class WorkerPool;
class ResourceManager;

// The viewer can present originals while missing enhancements are built.
// Headless preparation waits for space in the bounded disk writer instead.
// Zooming in already has an overview. Skip coarse levels and show the
// requested originals as soon as they are ready for refinement.
enum class RasterPass { display, preview, zoomPreview, prepare, readAhead };
enum class OseaPass { display, preview, refine };

struct ChartMeshRequest {
    std::optional<ChartPageRequest> viewport;
    std::size_t residentLimit{std::numeric_limits<std::size_t>::max()};
    bool metadataOnly{};
    bool verifyFrames{};
    RasterScaling rasterScaling{RasterScaling::detail};
    RasterPass rasterPass{RasterPass::display};
    OseaPass oseaPass{OseaPass::display};
    bool vectorReadAhead{}; // Allow a bounded extra margin on published pages.
    bool preparedOnly{}; // A speculative miss must never start ingestion or portrayal.
};

struct ChartSources {
    std::filesystem::path cacheDirectory;
    std::vector<std::string> noaaCells;
    bool enableNoaa{true};
    std::vector<ChartProvider> providers;
    bool automaticRegionalProviders{};
    std::shared_ptr<const ProviderCatalogue> providerCatalogue;
    std::vector<std::string> remoteCells;
    std::vector<std::filesystem::path> localInputs;
    std::vector<const ChartInventoryCell*> localCells; // Immutable viewport-selected sources.
    bool refresh{};
    bool offline{};
    bool downloadPortrayal{}; // Fetch a missing IHO catalogue even while the charts are offline.
    bool refreshCachedCells{true};
    bool profilePreparation{};
    unsigned featureWriters{};
    RefreshPolicy cellRefresh;
    RefreshPolicy catalogueRefresh;
    std::function<void(std::string, RefreshStatus)> refreshStatus;
    unsigned downloadJobs{4};
    unsigned prefetchNm{200};
    std::optional<NoaaArea> area;
    // An offline relief view can use terrain where no cached chart covers the area.
    bool optionalAreaCoverage{};
    // The view `area` was taken from: limits its usage band and loads its
    // cells from the middle of the screen outward.
    std::optional<NoaaViewport> areaView;
    ChartMeshRequest meshRequest;
    NativePortrayalOptions portrayal;
    std::uint64_t portrayalRevision{};
    std::string textLanguage{"eng"}; // ISO 639-2, for S-101 charts that name features in several languages.
    std::filesystem::path catalogue;
    std::filesystem::path featureDatabase;
    bool allowBasicPortrayal{true};
    std::shared_ptr<ResourceManager> resources;
    std::function<void(std::string_view cell, std::string_view reason)> resourceLimited;

    [[nodiscard]] bool portrayalOffline() const { return offline && !downloadPortrayal; }

    [[nodiscard]] ChartProviderSelection selectedProviders() const {
        ChartProviderSelection selection{0};
        selection.set(ChartProvider::noaa, enableNoaa &&
            (localInputs.empty() || !noaaCells.empty() || area.has_value()));
        selection.set(ChartProvider::local, !localInputs.empty() || !localCells.empty());
        for (const auto provider : providers) selection.set(provider, true);
        return selection;
    }
};

struct LoadProgress {
    std::size_t completed{};
    std::size_t total{};
    std::string label;
};

std::filesystem::path defaultCacheDirectory();

// The option that a suggested command needs to use this cache, quoted for a
// shell and with a leading space. Empty for the default cache.
std::string cacheDirectoryOption(const std::filesystem::path& cache);

// Input files used by the chart mesh cache, including sibling updates and
// regular TXT supporting documents for a loose cell. The fingerprint lets
// relief reject edits made after chart load and keeps text editions coherent.
std::vector<std::filesystem::path> encSourceFiles(const EncSource& source);
// With a cache directory, digests are remembered by file identity (device,
// inode, size, modification and change times), so unchanged files are not read again.
std::string encSourcesFingerprint(const std::vector<std::filesystem::path>& paths,
                                  std::stop_token stop, std::string_view context = {},
                                  const std::filesystem::path& cacheDirectory = {});

// Lets a viewport change cancel the cells of a batch that it no longer
// shows while the rest of the batch keeps preparing. A cancelled cell stays
// cancelled for the batch; a later batch prepares it again if needed. Thread safe.
class CellCancellation {
public:
    explicit CellCancellation(const std::vector<std::string>& cells,
                              std::shared_ptr<const ProviderCatalogue> catalogue = {});

    // Cancel every cell of the batch not in keep, including cells that have not started.
    void keepOnly(const std::vector<std::string>& keep);
    // Keep a read-ahead download only when it serves the entire missing view.
    // The foreground batch will prepare the correct pages after it commits.
    [[nodiscard]] bool keepPredictedTransfer(std::span<const std::string> missing);
    [[nodiscard]] bool cancelled(const std::string& cell) const;
    // A token that stops when the cell is cancelled.
    [[nodiscard]] std::stop_token token(const std::string& cell) const;
    // A shared package transfer can serve another visible cell after a pan.
    [[nodiscard]] std::stop_token transferToken(const std::string& cell) const;
    [[nodiscard]] bool packageTransferring(const std::string& cell) const;
    void setPackageTransferring(const std::string& cell, bool active);
    [[nodiscard]] std::size_t rank(const std::string& cell) const;

private:
    struct Cell {
        std::size_t rank;
        std::stop_source stop;
    };
    struct Transfer {
        std::stop_source stop;
        std::size_t active{};
    };
    using Package = std::pair<ChartProvider, std::string_view>;
    [[nodiscard]] std::optional<Package> package(const std::string& cell) const;

    const std::shared_ptr<const ProviderCatalogue> catalogue_;
    // Lookups and stop sources are stable after construction. The transfer
    // mutex only protects the mutable active flags.
    mutable std::mutex transferMutex_;
    std::unordered_map<std::string, Cell> cells_;
    std::map<Package, Transfer> packages_;
};

// Keep the compiler and atlas for successive loads with the same cache and portrayal settings.
[[nodiscard]] std::vector<ChartProvider> requestedProviderCatalogues(const ChartSources& sources);
[[nodiscard]] bool noaaCatalogueForView(const ChartSources& sources, std::span<const ChartProvider> regional);
// Refresh selected origins independently, retaining their last good catalogues and the other providers.
std::shared_ptr<const ProviderCatalogue> loadProviderCatalogues(const ChartSources& sources,
    std::span<const ChartProvider> providers, std::stop_token stop);
std::filesystem::path remoteChartArchive(const ChartSources& sources, const std::string& id);

// A bounded background batch, already ranked and deduplicated by archive.
// No chart compiler, portrayal resources or mesh preparation are required.
void prefetchChartPackages(const ChartSources&, const std::vector<std::string>& cells,
                           std::stop_token, CellCancellation*);

// Download each publisher package that meets the radius into the normal cache.
// No feature ingestion, dataset activation, or portrayal runs. With offline
// sources, report missing selected archives without making network requests.
void downloadChartsForRadius(const ChartSources& sources, Point longitudeLatitude, ChartArea bounds, double radiusNm,
                             const std::function<void(LoadProgress)>& onProgress = {}, std::stop_token stop = {});

// Download or verify all published packages without selecting a viewport or
// preparing meshes. Shared OSEA packs are transferred only once.
void downloadProviderCharts(const ChartSources& sources, ChartProvider provider,
                            const std::function<void(LoadProgress)>& onProgress = {}, std::stop_token stop = {},
                            OseaRegion region = OseaRegion::europe);

class ChartLoader {
public:
    enum class Purpose { display, preparation };
    explicit ChartLoader(WorkerPool& pool, Purpose purpose = Purpose::display);
    ~ChartLoader();

    // Share the immutable portrayal assets before starting an independent
    // loading lane. Each lane retains its own feature-store connection.
    void reusePortrayal(const ChartLoader& prepared);

    // Cells cancelled through cancellation are skipped quietly.
    void stream(const ChartSources& sources, const std::function<void(Chart)>& onChart,
                const std::function<void(LoadProgress)>& onProgress, std::stop_token stop,
                CellCancellation* cancellation = nullptr);
    // Decode a few predicted cells at background preparation priority.
    void prefetchRemote(const ChartSources& sources, const std::vector<std::string>& cells,
                      const std::function<void(Chart)>& onChart, std::stop_token stop,
                      CellCancellation* cancellation = nullptr);
    void prefetchLocal(const ChartSources& sources, const std::vector<const ChartInventoryCell*>& cells,
                       const std::function<void(Chart)>& onChart, std::stop_token stop);
    // Read only an active NOAA or OSEA generation with an existing portrayal.
    std::optional<Chart> readPreparedPage(const ChartSources& sources, const std::string& id,
                                          ChartMeshRequest request, std::stop_token stop);
    // Decode installed bitmap tiles into the viewer's own cache. Never
    // activate a new generation, transfer data or replace a displayed page.
    void warmRasterTiles(std::span<const std::string> cells, ChartMeshRequest request, std::stop_token stop);
    // Prepares at most `downloadJobs` cells at once, however many are listed.
    void warmRemote(const ChartSources& sources, const std::vector<std::string>& cells,
                  const std::function<void(const std::string&)>& onWarmed, std::stop_token stop,
                  CellCancellation* cancellation = nullptr);
    // Prepare full ENC meshes from installed generations or existing packages.
    // No ENC transfers or viewport pages are created. Results are delivered on
    // the calling thread, with an empty exception pointer for a reusable mesh.
    // `maximumJobs` limits the cells in preparation, by default to the workers.
    void warmCached(const ChartSources& sources, std::span<const ChartInventoryCell* const> local,
                    std::span<const std::string> remote,
                    const std::function<void(const std::string&, std::exception_ptr)>& onFinished,
                    std::stop_token stop, Priority priority = Priority::nearbyChart, unsigned maximumJobs = 0);
    // Validate a prepared chart against the installation head on the loading thread.
    [[nodiscard]] bool isCurrentGeneration(const Chart& chart) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Callbacks run on the calling thread. Successfully prepared cells are offered
// before any later error is reported. A stop request ends the stream quietly.
void streamCharts(const ChartSources& sources, const std::function<void(Chart)>& onChart,
                  const std::function<void(LoadProgress)>& onProgress = {}, std::stop_token stop = {},
                  WorkerPool* pool = nullptr);

} // namespace chart
