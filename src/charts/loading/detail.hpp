/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "cache/preparation_profile.hpp"
#include "platform/files.hpp"
#include "charts/charts.hpp"
#include "charts/supporting_text.hpp"
#include "charts/cache.hpp"
#include "charts/cached_preparation.hpp"
#include "charts/chart_plan.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/pack_inventory.hpp"
#include "core/coordinates.hpp"
#include "core/raster.hpp"
#include "downloader/downloads.hpp"
#include "downloader/noaa_bulk.hpp"
#include "downloader/enc_archive.hpp"
#include "downloader/peru_raster_catalog.hpp"
#include "downloader/osea_catalog.hpp"
#include <osea/reader.hpp>
#include "enc/catalogue.hpp"
#include "enc/s57_slices.hpp"
#include "enc/enc.hpp"
#include "enc/feature_model.hpp"
#include "enc/iso8211.hpp"
#include "enc/osea.hpp"
#include "enc/portrayal_sqlite.hpp"
#include "legacy_cm93v2/cm93.hpp"
#include "noaa/catalogue_refresh.hpp"
#include "noaa/noaa_cell.hpp"
#include "portrayal/area_geometry_cache.hpp"
#include "portrayal/enc.hpp"
#include "raster/brazil_chart_import.hpp"
#include "raster/brazil_chart_inputs.hpp"
#include "raster/raster_generation.hpp"
#include "raster/raster_tile_cache.hpp"
#include "scheduler/job_window.hpp"
#include "scheduler/resource_manager.hpp"
#include "cache/cache_file.hpp"
#include "cache/cache_lock.hpp"
#include "cache/cache_paths.hpp"
#include "cache/source_fingerprint.hpp"

#ifdef CHART_API_HAS_FEATURE_DATABASE
#include "charts/feature_store.hpp"
#endif

#include <cpl_error.h>
#include <cpl_string.h>
#include <cpl_vsi.h>

#include <fcntl.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#ifdef __linux__
#include <sys/utsname.h>
#include <cstdio>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <syncstream>
#include <system_error>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>


namespace chart {
namespace chart_loading {
namespace fs = std::filesystem;

inline constexpr std::size_t preparationWorkspaceBytes = 8 * 1024 * 1024;
inline constexpr std::size_t smallS57DecoderLimit = 64 * 1024 * 1024;
inline constexpr std::size_t s57SpoolOverhead = 2 * 1024 * 1024;

void checkStop(const std::stop_token& stop);

class TemporaryDirectory {
public:
    explicit TemporaryDirectory(const fs::path& parent);
    ~TemporaryDirectory() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

class ChartMemoryLimit : public ResourcePressure {
public:
    explicit ChartMemoryLimit(const std::string& source)
        : ResourcePressure("Degraded chart coverage: managed CPU budget exceeded for " + source) {}
};

bool memoryLimited(const std::exception_ptr& error);

struct PreparationResult {
    std::optional<Chart> chart{};
    std::exception_ptr error{};
    bool warmed{};
    bool downloadFailed{};
    std::string refreshFailure{};
    // A BackgroundPublication reports this cell once it is active.
    bool staged{};
};

using PreparationBatch = JobWindow<PreparationResult>;

void observeLifecycle(InventoryStore& inventory, const InventoryGenerationKey& key,
                      const InventoryObservation& state);

// A refresh downloads into <cell>.refresh beside the cached archive, under the
// cell's lock. An interrupted transfer leaves its partial file there for the
// next refresh to resume. An archive staged there is removed unless committed.
class RefreshStaging {
public:
    RefreshStaging(const fs::path& directory, const std::string& id)
        : path_(directory / (id + ".refresh")), archive_(path_ / (id + ".zip")) {
        fs::create_directories(path_);
    }
    ~RefreshStaging();
    RefreshStaging(const RefreshStaging&) = delete;
    RefreshStaging& operator=(const RefreshStaging&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
    fs::path archive_;
};

struct StagedNoaaCell {
    // A conditional refresh returns the cached archive if NOAA has not
    // changed it. Replacing a damaged archive downloads it whole.
    StagedNoaaCell(const fs::path& directory, const std::string& id, std::shared_ptr<CacheLock> held,
                   std::stop_token stop, bool conditional);

    // Declared first, so the lock is released after the staging directory is cleaned.
    std::shared_ptr<CacheLock> lock;
    RefreshStaging staging;
    fs::path archive;
};

const ProviderCell* remoteProviderCell(const ChartSources& sources, const std::string& id);

fs::path remoteArchive(const ChartSources& sources, const std::string& id);

std::string cachedPackageVersion(const fs::path& path);

bool advertisedPackageVersion(const fs::path& path, const ProviderCell& source);

void writePackageVersion(const fs::path& path, const ProviderCell& cell);

struct OriginTransfers {
    std::mutex mutex;
    std::condition_variable_any changed;
    std::unordered_map<std::string, unsigned> count;
};

class OriginTransfer {
public:
    OriginTransfer(std::string_view url, unsigned maximum, std::stop_token stop);
    ~OriginTransfer();
    OriginTransfer(const OriginTransfer&) = delete;
    OriginTransfer& operator=(const OriginTransfer&) = delete;

private:
    static inline OriginTransfers transfers_;
    std::string origin_;
};

struct DownloadResult {
    std::shared_ptr<const StagedNoaaCell> staged;
    std::exception_ptr error;
    bool checked{};
    bool downloadedAlias{};
    std::string refreshFailure;
};

// Network operations run separately from the shared CPU workers. Refreshes
// retain their cell lock and a private ZIP until preparation commits it.
class RemoteDownloads {
public:
    // Downloads run at most `ahead` cells beyond those delivered. A null
    // preparation consumer commits complete archives directly into the cache.
    RemoteDownloads(const ChartSources& sources, const std::vector<std::string>& cells, std::size_t ahead,
                  PreparationBatch* preparation, Priority priority, std::stop_token stop,
                  CellCancellation* skip = nullptr, bool verifyCached = false);
    ~RemoteDownloads() { cancellation_.request_stop(); }

    std::size_t originalIndex(std::size_t index) const { return order_[index]; }
    const std::string& cell(std::size_t index) const { return cells_[originalIndex(index)]; }

    std::optional<DownloadResult> take(std::size_t index, bool replacement);

    std::optional<std::pair<std::size_t, DownloadResult>> takeNext(std::stop_token stop);

    void advance(std::size_t index);

    void replace(std::size_t index);

private:
    void completed(std::size_t index, DownloadResult result);

    struct PackageTransfer {
        PackageTransfer(CellCancellation* cancellation, const std::string& cell)
            : cancellation(cancellation), cell(cell) {
            if (cancellation) cancellation->setPackageTransferring(cell, true);
        }
        ~PackageTransfer() {
            if (cancellation) cancellation->setPackageTransferring(cell, false);
        }
        PackageTransfer(const PackageTransfer&) = delete;
        PackageTransfer& operator=(const PackageTransfer&) = delete;

        CellCancellation* cancellation;
        const std::string& cell;
    };

    void download(std::stop_token stop);

    const ChartSources& sources_;
    const fs::path directory_;
    const std::vector<std::string>& cells_;
    PreparationBatch* preparation_;
    CellCancellation* skip_;
    std::stop_source cancellation_;
    std::stop_callback<std::function<void()>> parentStop_;
    RefreshPolicy policy_;
    const bool refresh_;
    const bool offline_;
    const bool verifyCached_;
    std::shared_ptr<ResourceManager> resources_;
    Priority priority_;
    std::vector<std::size_t> order_;
    std::size_t localCount_{};
    std::size_t limit_{};
    std::size_t next_{};
    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::deque<std::size_t> retries_;
    std::unordered_map<std::size_t, DownloadResult> results_;
    std::optional<InventoryStore> inventory_;
    std::vector<std::jthread> workers_;
};

std::optional<Chart> cachedChart(const fs::path& file, const ResourceManager* resources, std::stop_token stop,
                                const ChartMeshRequest& request, ResourceReservation* preparation, bool touch = true);

std::vector<fs::path> localCellUpdates(const fs::path& base);

bool simplifiedSymbols(const NativePortrayalOptions& portrayal);

enum class LabelLayout { original, harbor };
std::string portrayalKey(const NativePortrayalOptions& portrayal, std::string_view layoutDigest,
                         std::stop_token stop, LabelLayout labels = LabelLayout::harbor);

bool chartOneCell(const fs::path& path);

PortrayalSettings settingsFor(const NativePortrayalOptions& options, const fs::path& path);

std::size_t driverPreparationBytes(const fs::path& base, const std::vector<unsigned>& updates,
                                  std::stop_token stop);

struct VectorPortrayal {
    std::shared_ptr<const SymbolAtlas> atlas;
    std::optional<CatalogueCompiler> catalogue;
};

class ChartCompiler {
    struct VectorResources {
        std::size_t scratchLimit{};
        // Offline bulk preparation builds every mesh once for the current
        // profile. Reusable area triangulations only pay off when a later
        // profile or catalogue change recompiles the same generation.
        bool bulkPreparation{};
        fs::path featureDatabase;
#ifdef CHART_API_HAS_FEATURE_DATABASE
        std::optional<FeatureStore> featureStore;
        std::optional<FeatureStore> featureReader;
#endif
    };

public:
    ChartCompiler(WorkerPool& workers, const ChartSources& sources, std::stop_token stop,
                  std::shared_ptr<const VectorPortrayal> portrayal);

    bool vectorReady() const { return static_cast<bool>(vector_); }
    const std::shared_ptr<const VectorPortrayal>& vectorPortrayal() const { return vectorPortrayal_; }

    void prepareVector(const ChartSources& sources, std::stop_token stop, bool parallelIndexReads,
                       ChartLoader::Purpose purpose);

private:
    void prepareVectorPortrayal(const ChartSources& sources, std::stop_token stop, ChartLoader::Purpose purpose);

public:
    // The compiler is reused between batches. Keep the shared atlas and
    // feature index, and select the cache for this safety profile.
    void updateSafety(const ChartSources& sources, std::stop_token stop, bool needsVector);

    std::uint64_t portrayalRevision() const { return portrayalRevision_; }
    std::string configurationFor(const fs::path& base, bool s101, std::stop_token stop) const;
    std::string defaultConfiguration(std::stop_token stop) const { return meshConfiguration({}, stop); }

    const fs::path& cacheDirectory() const { return cacheDirectory_; }
    const fs::path& featureDatabase() const { return vector_->featureDatabase; }
    const ResourceManager* resources() const { return resources_.get(); }

    ResourceReservation bulkScratch(std::size_t bytes) const;
    WorkerPool& workers() const { return workers_; }
    InventoryStore& inventory() const { return inventory_; }
    RasterTileCache& rasterCache() const { return rasterCache_; }

    std::size_t decoderBudget(std::size_t estimate, bool s101) const;

    ResourceReservation reservePreparation(const fs::path& source, std::size_t bytes, std::stop_token stop) const;

    void retain(Chart& chart, const ChartMeshRequest& request) const;

    std::optional<Chart> read(const fs::path& mesh, std::stop_token stop, const ChartMeshRequest& request,
                              ResourceReservation* preparation = nullptr) const;

    // Attaches the symbol atlas to a compiled or cached chart. Its vertex colors
    // stay palette tokens, so the chart suits every palette.
    void display(Chart& chart) const;

    Chart compileToCache(const fs::path& path, const ChartRecordSource& dataset, const fs::path& workspace,
                         const fs::path& mesh, const fs::path& areaPath, bool indexedRecords, std::stop_token stop,
                         bool preview = false) const;

#ifdef CHART_API_HAS_FEATURE_DATABASE
    bool beginInitialImport() const {
        vector_->featureReader.reset();
        return featureStore()->beginInitialImport();
    }
    // Queued cells may share a transaction, so exact lookups use the writer.
    void deferFeatureCommits(bool deferred) const {
        if (deferred) vector_->featureReader.reset();
        featureStore()->deferCommitSync(deferred);
    }
    FeatureStore* featureStore() const { return vector_->featureStore ? &*vector_->featureStore : nullptr; }
    const FeatureStore* featureReader() const {
        return vector_->featureReader ? &*vector_->featureReader : featureStore();
    }
#endif

private:
    NativePortrayalOptions implicitSafetyDefaults(const PortrayalSettings& defaults) const;

    std::string meshConfiguration(const NativePortrayalOptions& portrayal, std::stop_token stop) const;

    WorkerPool& workers_;
    NativePortrayalOptions portrayal_;
    std::string textLanguage_;
    fs::path cacheDirectory_;
    std::shared_ptr<ResourceManager> resources_;
    mutable InventoryStore inventory_;
    mutable RasterTileCache rasterCache_;
    std::shared_ptr<const VectorPortrayal> vectorPortrayal_;
    std::unique_ptr<VectorResources> vector_;
    std::string configuration_;
    std::uint64_t portrayalRevision_{};
};

// Keep the generation and cell leases until the corresponding feature
// transaction is durable. Coverage may include multiple exclusions.
struct InitialCell {
    // Only new bundles are built outside the published namespace.
    fs::path stagingRoot;
    std::optional<CacheLock> lock;
    std::shared_ptr<DatasetGeneration> generation;
    CoveragePartSource coverage;
    InventoryRevision revision;
    std::vector<InventoryObservation> observations;
#ifdef CHART_API_HAS_FEATURE_DATABASE
    // Absent when the feature index already existed. Each cell then commits
    // separately, and the group sync makes those commits durable.
    const FeatureStore::GroupWriter* write{};
#endif
};

struct ChartIndex {
    const ChartCompiler& compiler;
    std::string source;
    std::string member;
    const std::string& fingerprint;
    InitialCell* initial{};

    [[nodiscard]] std::optional<std::string> meshVersion() const;

    [[nodiscard]] bool write(const ChartRecordSource& dataset, std::stop_token stop,
                             const std::function<void()>& work = {}) const;

    // Rows staged by an earlier attempt become durable with this publication.
    void retain() const;

    std::optional<ChartRecordSource> read(std::stop_token stop) const;
};

class OvertakenPublications;

#if defined(CHART_API_HAS_FEATURE_DATABASE) && defined(__linux__)
#define CHART_API_BACKGROUND_PUBLICATION 1
// Publishes the new cells of one background batch in groups. Workers
// build each cell in a private directory and commit its rows without a WAL
// sync. A separate thread flushes and activates finished cells together, as
// flushes are slow on an SD card and a cell by itself needs more than twenty.
// A new viewport does not wait for that thread.
class BackgroundPublication {
public:
    using Finished = std::function<void(std::size_t, std::exception_ptr)>;

    BackgroundPublication(const ChartCompiler& compiler, std::size_t cells);
    // Waits until every added cell is published.
    ~BackgroundPublication();
    BackgroundPublication(const BackgroundPublication&) = delete;
    BackgroundPublication& operator=(const BackgroundPublication&) = delete;

    // For the worker that prepares this cell. Installed cells keep the
    // individual path, which preserves their active generation.
    InitialCell* stage(std::size_t index, const std::string& identity);
    enum class Unstaged { failed, installed, busy };
    // The preparation of a staged cell threw. `busy` cells belong to another
    // lane or process. Never wait for one while other unpublished cells are
    // locked.
    Unstaged discard(std::size_t index, const std::string& identity, const std::exception& failure);
    void add(std::size_t index);

    // For the coordinator. Reports the cells published so far.
    void deliver(const Finished& finished);
    // No worker is left. Publishes the remaining cells and reports them. After
    // a stop request it returns at once, and the thread does the rest.
    void finish(const Finished& finished, std::stop_token stop);
    [[nodiscard]] bool done();

private:
    void run();
    void checkpoint() const;
    void publish(std::span<const std::size_t> group);
    void flush(std::span<const std::size_t> group);
    [[nodiscard]] bool activate(std::span<const std::size_t> group) const;
    void recordFailure(const InitialCell& cell, const std::exception_ptr& error) const;

    const ChartCompiler& compiler_;
    const TemporaryDirectory directory_;
    std::vector<std::unique_ptr<InitialCell>> cells_;
    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::vector<std::size_t> ready_;
    std::vector<std::pair<std::size_t, std::exception_ptr>> results_;
    std::chrono::steady_clock::time_point oldest_;
    bool closing_{}, published_{}, done_{};
    std::thread thread_;
};

// Owns the publications that still have work to do after their batch.
class OvertakenPublications {
    std::vector<std::unique_ptr<BackgroundPublication>> publications_;

public:
    void keep(std::unique_ptr<BackgroundPublication> publication);
};
#endif

std::string inventoryKey(const fs::path& path, const std::string& member);

// Installed local charts are keyed by their source's cache record, as UTF-8
// text, so a chart kept inside the cache, such as an extracted archive,
// keeps its key in a copy of the cache on any system.
std::string recordInventoryKey(std::string_view record, std::string_view member);

std::string localInventoryKey(const fs::path& cacheDirectory, const fs::path& origin, const std::string& member);

InventoryRevision preparedRevision(ChartProvider provider, std::string identity, const fs::path& source,
                                   const std::string& member, const std::string& key,
                                   const ChartRecordSource& dataset, const Chart& chart,
                                   std::optional<std::size_t> archiveIndex, const CoveragePartConsumer& coverage);

struct GenerationManifest {
    fs::path source;
    fs::path mesh;
    std::string member;
};

fs::path safeArtifactPath(const fs::path& directory, const fs::path& relative);

GenerationManifest readGenerationManifest(const fs::path& cacheDirectory, const InventoryRevision& revision);

void writeGenerationManifest(const fs::path& path, const fs::path& bundle, bool deferred, const fs::path& source,
                             const fs::path& mesh, std::string_view member, const fs::path& cacheRoot);

void copyGenerationInput(const fs::path& source, const fs::path& target, std::stop_token stop);

// Downloaded NOAA archives are replaced by rename and never rewritten in
// place. Share the verified inode instead of storing a second copy in each
// generation. Fall back to a copy across file systems or without links.
bool linkCachedArchive(const fs::path& file, const fs::path& output, const fs::path& cacheDirectory);

// OSEA normalization changes affect stored feature records as well as meshes.
// Keep the upstream tile checksum independent of this local generation key.
inline constexpr std::string_view oseaNormalization = "osea-15-v7";
static_assert(oseaNormalization.starts_with("osea-"));
inline constexpr auto oseaMeshFamily = oseaNormalization.substr(5);

bool currentOseaGeneration(const InventoryRevision& revision);

// Source fingerprints include the logical filename. Probe the other view
// names with a temporary link to the verified input, so concurrent cold
// prepares can share one immutable inode even before inventory activation.
bool linkOseaSource(const fs::path& verified, const fs::path& output,
                    const DatasetGeneration& generation, const fs::path& bundle, unsigned views, std::stop_token stop);

fs::path stageGenerationInputs(const ChartCompiler& compiler, const DatasetGeneration& generation,
                               const fs::path& bundle, ChartProvider provider,
                               const fs::path& input, std::span<const fs::path> files, std::string_view context,
                               std::stop_token stop, const ProviderCell* advertised, bool syncWithLedger);

std::vector<unsigned> updateFiles(const fs::path& base);

ChartRecordSource readGenerationDataset(const fs::path& base, const std::vector<unsigned>& updates,
                                        const fs::path& workspace, std::stop_token stop, bool s101,
                                        std::size_t decoderBytes, bool wholeCellFits, std::size_t bufferBytes);

// GDAL 3.10 searches from .001 even for reissued S-57 bases. Private
// numbered copies let it validate the original embedded edition and UPDN.
fs::path reissuedDriverPath(const fs::path& base, const std::vector<unsigned>& updates,
                           const fs::path& directory, std::stop_token stop);

bool olderEdition(const DatasetMetadata& incoming, const InventoryRevision& installed);

// Each spool replay opens its own cursor. An idle worker can index the
// cell alongside portrayal. With a full pool, get() performs the deferred
// write here. Always join before the caller releases the spool or staging
// directory, including on cancellation or failed portrayal.
inline auto compileWhileIndexing(WorkerPool& workers, auto write, const auto& compile) {
    const auto index = std::async(std::launch::deferred, std::move(write)).share();
    workers.tryPost(currentJobPriority(), [index] { index.wait(); });
    std::exception_ptr failure;
    try {
        compile();
    } catch (...) {
        failure = std::current_exception();
    }
    return std::pair{index.get(), failure};
}

// A second replay needs a record buffer and SQLite's assembled row.
// Use only space already admitted for this tile's decoder.
std::size_t oseaWriterBytes(const ChartCompiler& compiler, std::size_t decoderBytes, std::size_t largestGeometry);

std::optional<Chart> prepareGeneration(const ChartCompiler& compiler, ChartProvider provider, std::string identity,
                                      const fs::path& origin, const fs::path& input, std::string member,
                                      std::optional<std::size_t> archiveIndex, std::string key,
                                      const std::optional<InventoryRevision>& installed, std::stop_token stop,
                                      const ChartMeshRequest& request, bool warmOnly = false, bool preserveActive = false,
                                      const ProviderCell* advertised = nullptr,
                                      const std::function<void(std::size_t)>& decoderFinished = {},
                                      InitialCell* initial = nullptr);

std::optional<Chart> loadPacked(const ChartCompiler& compiler, const PackedChart& packed,
                               std::stop_token stop, ChartMeshRequest request, bool warmOnly, bool restrictToPack);

std::optional<Chart> loadPublished(const ChartCompiler& compiler, const InventoryRevision& revision,
                                   std::stop_token stop, const ChartMeshRequest& request, bool warmOnly = false);

std::optional<Chart> loadNoaa(const ChartSources& sources, const ChartCompiler& compiler, const std::string& cell,
                              std::stop_token stop, std::string& refreshFailure,
                              const StagedNoaaCell* staged = nullptr, bool warmOnly = false,
                              bool downloadedAlias = false, InitialCell* initial = nullptr);

// A cold urban cell may contain hundreds of thousands of records. Use the
// pack's spatial block directory to portray just the requested page while
// the loader prepares the complete cell. Never publish a subset as installed.
std::optional<Chart> previewOseaPage(const ChartSources& sources, const ChartCompiler& compiler,
                                    const ProviderCell& cell, const fs::path& tile, std::stop_token stop);

std::optional<Chart> loadProviderCell(const ChartSources& sources, const ChartCompiler& compiler,
                                      const ProviderCell& cell, std::stop_token stop, bool warmOnly,
                                      std::string& refreshFailure, bool useCachedArchive = false,
                                      const std::function<void(std::size_t)>& decoderFinished = {},
                                      InitialCell* initial = nullptr);

fs::path localLockDirectory(const ChartCompiler& compiler);

fs::path localArchiveLock(const fs::path& lockDir, const fs::path& origin, std::stop_token stop);

std::optional<Chart> loadLocalGeneration(const ChartCompiler& compiler, const fs::path& source,
                          const std::string& member, std::optional<std::size_t> archiveIndex,
                          std::string_view expectedFingerprint, std::stop_token stop, const ChartMeshRequest& request,
                          bool warmOnly = false);

Chart loadLocalCell(const fs::path& source, const ChartCompiler& compiler, std::stop_token stop,
                    const ChartMeshRequest& request);

Chart loadInventoryCell(const ChartInventoryCell& cell, const ChartCompiler& compiler, std::stop_token stop,
                        const ChartMeshRequest& request);

void streamLocalArchive(const fs::path& source, const ChartCompiler& compiler, WorkerPool& pool,
                        const std::function<void(Chart)>& onChart, std::stop_token stop, const ChartMeshRequest& request);
} // namespace chart_loading

using namespace chart_loading;



namespace chart_loading {
std::size_t cacheChartPackages(const ChartSources& sources, const std::vector<std::string>& cells, bool verifyCached,
                               const std::function<void(LoadProgress)>& onProgress, std::stop_token stop);
} // namespace chart_loading


struct ChartLoader::Impl {
    Impl(WorkerPool& workers, Purpose purpose) : pool(workers), purpose(purpose) {}

    WorkerPool& pool;
    const Purpose purpose;
    std::optional<ChartCompiler> compiler;
    std::shared_ptr<const VectorPortrayal> sharedPortrayal;
#ifdef CHART_API_BACKGROUND_PUBLICATION
    // Uses the compiler until its destructor returns.
    OvertakenPublications overtaken;
#endif

    // Null where background cells are published one by one.
    OvertakenPublications* groupedPublication() {
#ifdef CHART_API_BACKGROUND_PUBLICATION
        return &overtaken;
#else
        return nullptr;
#endif
    }

    const ChartCompiler& prepareCompiler(const ChartSources& sources, std::stop_token stop,
                                         Priority priority, bool needsVector, bool parallelIndexReads = false) {
        if (!compiler && !needsVector && !sources.featureDatabase.empty() && !sources.enableNoaa &&
            sources.localInputs.empty() && sources.localCells.empty() && !sources.providers.empty() &&
            std::ranges::all_of(sources.providers, isRasterProvider)) {
            throw std::runtime_error("Raster charts do not supply records for --feature-db");
        }
        if (!compiler || (needsVector && !compiler->vectorReady())) {
            pool.submit(priority, [&] {
                if (!compiler) compiler.emplace(pool, sources, stop, std::move(sharedPortrayal));
                if (needsVector) compiler->prepareVector(sources, stop, parallelIndexReads, purpose);
                compiler->updateSafety(sources, stop, needsVector);
            }).get();
        } else {
            compiler->updateSafety(sources, stop, needsVector);
        }
        return *compiler;
    }
};




} // namespace chart
