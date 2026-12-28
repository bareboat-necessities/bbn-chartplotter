/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "facade/runtime/background_loader.hpp"
#include "facade/runtime/loader_selection.hpp"
#include "charts/dataset_generation.hpp"
#include "core/raster.hpp"
#include "enc/osea.hpp"
#include "downloader/osea_catalog.hpp"
#include "downloader/provider_viewport.hpp"
#include "downloader/peru_raster_catalog.hpp"
#include "charts/cache_pruning.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "noaa/catalogue_refresh.hpp"
#include "noaa/noaa_cell.hpp"
#include "raster/brazil_chart_inputs.hpp"

#include <SDL.h>

#include <algorithm>
#include <cmath>
#include <deque>
#include <exception>
#include "platform/files.hpp"
#include <iostream>
#include <iterator>
#include <ranges>
#include <stdexcept>
#include <syncstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>


namespace chart {
namespace background_detail {
using Clock = std::chrono::steady_clock;

// Sample moving views of local tiles periodically. Debounce expensive discovery
// when entering a new region, and leave transfer timing independent.
inline constexpr auto tileSelectionInterval = std::chrono::milliseconds(16);
inline constexpr auto selectionSettle = std::chrono::milliseconds(80);
// Downloads start only after a longer pause; cells already on disk load at once.
inline constexpr auto networkSettle = std::chrono::milliseconds(220);
inline constexpr auto packageReadyPoll = std::chrono::milliseconds(80);
// Idle discovery retries wait briefly between attempts under sustained pressure.
inline constexpr auto inventoryRetryDelay = std::chrono::milliseconds(250);
inline constexpr auto quotaRetryDelay = std::chrono::milliseconds(250);
inline constexpr auto quotaInterval = std::chrono::minutes(1);
// The first check reads every directory of the cache. Do not let it compete
// with the charts of the opening view for a slow card.
inline constexpr auto firstQuotaDelay = std::chrono::seconds(15);
inline constexpr auto cachedMeshRescanDelay = std::chrono::minutes(2);
// Cells per concurrent job of the idle sweep, and per download slot of the
// read-ahead. Larger batches keep workers busy while transfers finish.
inline constexpr unsigned cachedMeshBatch = 4;
inline constexpr unsigned nearbyBatch = 4;
inline constexpr auto optionalPreparationSettle = std::chrono::seconds(1);
// After cells fail, the same view is selected again without them at most this
// often, so other charts can cover their area.
inline constexpr int maxReselections = 2;
// The rest of the ranked prefetch area is warmed on disk.
inline constexpr std::size_t decodedPrefetchCells = 8;
inline constexpr std::size_t mebibyte = 1024 * 1024;
inline constexpr std::size_t vectorReadAheadBytes = 96 * mebibyte;

struct CachedMeshSource {
    std::filesystem::path path;
    std::filesystem::file_time_type modified;
    std::uintmax_t bytes;
    bool operator==(const CachedMeshSource&) const = default;
};

std::optional<CachedMeshSource> cachedMeshSource(const std::filesystem::path& path);

bool overlapsViewport(const ChartArea& first, const ChartArea& second);

void stabilizeViewportBand(ChartViewport& viewport, const ChartViewport& previous);
} // namespace background_detail

using namespace background_detail;



namespace background_detail {
std::uint32_t registerWakeEvent();
} // namespace background_detail



namespace background_detail {
bool isRasterCell(const ChartSources& sources, const std::string& id);

bool rasterPackagePending(const ChartSources& sources, const std::string& id);

std::vector<ChartInventoryCell> withRemoteInventory(const ChartSources& sources,
        std::span<const ChartInventoryCell> local, const ChartViewport& viewport, ChartProviderSelection providers,
        ProviderViewportIndex* index = nullptr);
} // namespace background_detail


template <class Update>
bool BackgroundLoader::stage(Update&& update) {
    const bool notify = !updates_;
    if (notify) updates_.emplace();
    update(*updates_);
    if (resources_) resources_->observeQueuedResults(updates_->charts.size());
    return notify;
}

template <class Update>
void BackgroundLoader::publish(Update&& update) {
    bool notify{};
    {
        const std::lock_guard lock(mutex_);
        notify = stage(update);
    }
    if (notify) wake();
}

// Only the loading thread owns the resident cache. The mutex synchronizes
// generation changes, worker callbacks, watcher reads and UI publication.
struct BackgroundLoader::LoaderResidency {
    BackgroundLoader& owner;
    ChartSources& sources;
    ResidentChartCache cache;
    loader_detail::ResidentCharts residentCharts;
    std::uint64_t memoryGeneration{};
    std::unordered_set<std::string> resourceLimited;
    std::unordered_set<std::string> supersededPages;
    Clock::time_point nextTrim = Clock::now() + firstQuotaDelay;
    bool trimPending = false;

    LoaderResidency(BackgroundLoader& parent, ChartSources& inputs)
        : owner(parent), sources(inputs), cache(parent.cacheBytes_) {}

    loader_detail::ResidencyView view() const {
        return {residentCharts, sources.portrayalRevision};
    }

    // ChartLoader and JobWindow drain the callbacks before the session exits.
    void configure();

    void syncResidency();

    void retire(LoadUpdate& update, const std::string& cell);

    bool evictOptional(bool stalePages = false);

    void admit(Chart chart, std::stop_token token, bool awaitingRefinement = false, bool predicted = false);

    void trimCache(std::stop_token token);
};


namespace background_detail {
// Loader-thread inventory. The watcher borrows its cells until its jthread joins.
struct ProviderInventory {
    ChartSources& sources;
    ProviderViewportIndex viewportIndex;
    ChartInventory inventory;
    loader_detail::LocalCells localById;
    std::map<ChartProvider, Clock::time_point> providerPoll;
    std::optional<std::vector<Bounds>> peruHints;
    ChartProviderSelection selection;
    std::uint64_t oseaRevision{};
    std::size_t packRevision{};

    explicit ProviderInventory(ChartSources& inputs) : sources(inputs), selection(inputs.selectedProviders()) {}

    void selectProviders(ChartProviderSelection next);

    void refreshProviders(std::vector<ChartProvider> providers, std::stop_token token);

    void indexLocal();

    NoaaViewSelection select(const NoaaViewport& viewport, bool checkRefresh, std::stop_token token,
                             NoaaMotion motion, const std::vector<std::string>& unavailable);
};
} // namespace background_detail


// The loader thread owns the sweep. Its worker uses a private ChartLoader
// and publishes only the completed result under mutex_. It joins first on teardown.
struct BackgroundLoader::CachedMeshSweep {
    BackgroundLoader& owner;
    WorkerPool& preparation;
    ChartLoader& loader;
    ChartSources& sources;
    const ProviderInventory& providers;
    std::stop_token stop;

    // Keep the sweep cursor across viewport changes. A cancelled candidate is
    // retried when the loader is idle again, and a completed one is only
    // revisited when its source or the portrayal configuration changes.
    struct CachedMeshJob {
        std::string cell;
        CachedMeshSource source;
        Clock::time_point retryAt = Clock::time_point::min();
    };
    struct CachedMeshResult {
        CachedMeshJob job;
        std::uint64_t revision;
        std::exception_ptr failure{};
        bool finished{};
        bool prediction{};
    };
    using Results = std::vector<CachedMeshResult>;
    std::deque<CachedMeshJob> cachedMeshJobs;
    std::unordered_map<std::string, CachedMeshSource> preparedMeshSources;
    std::shared_ptr<const ProviderCatalogue> cachedMeshCatalogue;
    std::uint64_t scannedOseaRevision{};
    Clock::time_point nextMeshScan = Clock::time_point::min();
    std::optional<Results> cachedMeshResult;
    // Use a separate compiler snapshot because the viewport loader can switch
    // portrayal profiles while the cache job finishes writing an older one.
    ChartLoader cacheLoader;
    std::jthread cachedMeshWorker;

    CachedMeshSweep(BackgroundLoader& parent, WorkerPool& pool, ChartLoader& foreground,
                    ChartSources& inputs, const ProviderInventory& catalogues, std::stop_token shutdown)
        : owner(parent), preparation(pool), loader(foreground), sources(inputs), providers(catalogues),
          stop(shutdown), cacheLoader(pool) {}

    void scanCachedMeshes(std::stop_token token);

    void recordCachedMesh(CachedMeshResult result);

    void prepareCachedMesh(std::stop_token token, std::optional<CachedMeshJob> prediction = {});

    void takeCompleted();
};

// One session per loading thread. Each step returns with the same lock
// ownership as the corresponding branch of the event loop.
struct BackgroundLoader::Session {
    BackgroundLoader& owner;
    WorkerPool& preparation;
    ChartSources& sources;
    std::stop_token stop;
    ChartLoader loader;
    LoaderResidency residency;
    ProviderInventory providers;
    bool awaitingInventory{};
    loader_detail::RetryTimes retryAfter;
    std::size_t retryPackRevision{};
    std::unordered_set<std::string> warmed;
    struct WarmRequest {
        std::string id;
        bool archiveOnly{};
    };
    std::deque<WarmRequest> nearbyToWarm;
    std::string predictedPack;
    bool preferCachedMeshes = true;
    std::optional<NoaaViewport> previousView;
    NoaaMotion motion;
    Clock::time_point nextTileSelection{};
    bool trackingRaster{};
    bool trackingVector{};
    std::uint64_t attemptedSafety{};
    Clock::time_point retryInventoryAt{};

    Session(BackgroundLoader& parent, WorkerPool& pool, ChartSources& inputs, std::stop_token shutdown)
        : owner(parent), preparation(pool), sources(inputs), stop(shutdown), loader(pool),
          residency(parent, inputs), providers(inputs) {}

    void loadBatch(std::stop_token token, CellCancellation* cells = nullptr,
                   const std::function<void()>& afterAdmission = {});

    void markFinished(LoadUpdate& update, std::string error);

    void finish(std::string error) {
        owner.publish([&](LoadUpdate& update) { markFinished(update, std::move(error)); });
    }

    bool startup();

    InventoryRetry retryInventory(std::stop_token token, CachedMeshSweep& sweep);

    std::vector<std::string> unavailable() const;

    bool dueForRefresh(const std::string& cell) const;

    void prepareSafety(std::unique_lock<UpdateMutex>& lock, CachedMeshSweep& sweep);

    bool canPrefetch() const {
        return residency.resourceLimited.empty() && (!sources.resources || !sources.resources->snapshot().pressured());
    }

    std::jthread watchBatch(CellCancellation& cells, const std::vector<std::string>& batch);

    enum class WarmMode { mesh, page, archive };

    void warmBatch(const ChartSources& background, const std::vector<std::string>& batch,
                   std::stop_token token, WarmMode mode = WarmMode::mesh);

    void warmNearby(CachedMeshSweep& sweep, std::stop_token token);

    void idle(std::unique_lock<UpdateMutex>& lock, CachedMeshSweep& sweep);

    void loadVisible(const ViewRequest& view, std::stop_token token, std::optional<NoaaViewSelection>& selection,
                     std::vector<std::string>& needed, std::string& error);

    // A cold regional view can require many NOAA cells. Let one download
    // slot make progress on inland archives during that foreground batch.
    // The worker owns the cursor until joined and never touches residency.
    struct InlandReadAhead {
        std::vector<std::string> ids;
        std::size_t next{};
        std::jthread worker;

        void start(ChartSources background, std::stop_token token) {
            background.downloadJobs = 1;
            background.refresh = background.refreshCachedCells = false;
            worker = std::jthread([this, background = std::move(background), token](std::stop_token settled) {
                while (next < ids.size() && !settled.stop_requested() && !token.stop_requested()) {
                    if (background.resources && background.resources->snapshot().pressured()) break;
                    try {
                        prefetchChartPackages(background, {ids[next]}, token, nullptr);
                    } catch (const std::exception& failure) {
                        if (!token.stop_requested()) std::osyncstream(std::cerr) << "ENC prefetch: " << failure.what() << '\n';
                    }
                    ++next;
                }
            });
        }
    };

    void warmVectorPages(const NoaaViewport& viewport, std::stop_token token);

    void finishViewport(std::unique_lock<UpdateMutex>& lock, const ViewRequest& view, std::stop_token token,
                        std::optional<NoaaViewSelection>& selection, std::string& error, InlandReadAhead& inland, bool finished);

    void updateViewport(std::unique_lock<UpdateMutex>& lock, CachedMeshSweep& sweep);

    void run();
};

} // namespace chart
