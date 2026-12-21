/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/background_loader.hpp"
#include "app/loader_selection.hpp"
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
namespace {

using Clock = std::chrono::steady_clock;

// Sample moving views of local tiles periodically. Debounce expensive discovery
// when entering a new region, and leave transfer timing independent.
constexpr auto tileSelectionInterval = std::chrono::milliseconds(16);
constexpr auto selectionSettle = std::chrono::milliseconds(80);
// Downloads start only after a longer pause; cells already on disk load at once.
constexpr auto networkSettle = std::chrono::milliseconds(220);
constexpr auto packageReadyPoll = std::chrono::milliseconds(80);
// Idle discovery retries wait briefly between attempts under sustained pressure.
constexpr auto inventoryRetryDelay = std::chrono::milliseconds(250);
constexpr auto quotaRetryDelay = std::chrono::milliseconds(250);
constexpr auto quotaInterval = std::chrono::minutes(1);
constexpr auto cachedMeshRescanDelay = std::chrono::minutes(2);
constexpr auto optionalPreparationSettle = std::chrono::seconds(1);
// After cells fail, the same view is selected again without them at most this
// often, so other charts can cover their area.
constexpr int maxReselections = 2;
// The rest of the ranked prefetch area is warmed on disk.
constexpr std::size_t decodedPrefetchCells = 8;
constexpr std::size_t mebibyte = 1024 * 1024;
constexpr std::size_t vectorReadAheadBytes = 96 * mebibyte;

struct CachedMeshSource {
    std::filesystem::path path;
    std::filesystem::file_time_type modified;
    std::uintmax_t bytes;
    bool operator==(const CachedMeshSource&) const = default;
};

std::optional<CachedMeshSource> cachedMeshSource(const std::filesystem::path& path) {
    std::error_code error;
    const auto modified = std::filesystem::last_write_time(path, error);
    if (error) return {};
    const auto bytes = std::filesystem::file_size(path, error);
    if (error) return {};
    return CachedMeshSource{path, modified, bytes};
}

bool overlapsViewport(const ChartArea& first, const ChartArea& second) {
    const auto bounds = [](const ChartArea& area) {
        return Bounds{area.west, area.south, area.east < area.west ? area.east + 360 : area.east, area.north};
    };
    return loader_detail::overlapsWrapped(bounds(first), bounds(second), 360);
}

void stabilizeViewportBand(ChartViewport& viewport, const ChartViewport& previous) {
    if (viewport.view && overlapsViewport(viewport.area, previous.area)) {
        const auto scale = displayedScale(*viewport.view);
        viewport.maxUsageBand = chartBandForViewScale(scale, previous.maxUsageBand);
        const auto prior = previous.rasterSelectionScale > 0 || !previous.view
            ? previous.rasterSelectionScale : displayedScale(*previous.view);
        viewport.rasterSelectionScale = rasterScaleForView(scale, prior);
    }
}

} // namespace

std::size_t decodedChartBudget(unsigned cacheMiB) {
    if (cacheMiB != 0) return cacheMiB * mebibyte;
    const auto physical = chart::platform::physicalMemory();
    if (!physical) return 256 * mebibyte;
    return static_cast<std::size_t>(std::clamp<std::uint64_t>(physical / 8, 64 * mebibyte, 1024 * mebibyte));
}

namespace {

std::uint32_t registerWakeEvent() {
    const auto type = SDL_RegisterEvents(1);
    if (type == static_cast<Uint32>(-1)) {
        throw std::runtime_error("Could not register chart loader events");
    }
    return type;
}

} // namespace

BackgroundLoader::BackgroundLoader(WorkerPool& preparation, ChartSources sources, bool followViewport,
                                   bool pinStartupCells, unsigned cacheMiB, bool warmCachedMeshes)
    : wakeEvent_(registerWakeEvent()),
      followViewport_(followViewport),
      pinStartupCells_(pinStartupCells),
      warmCachedMeshes_(warmCachedMeshes),
      cacheBytes_(decodedChartBudget(cacheMiB)),
      resources_(sources.resources),
      safety_{sources.portrayalRevision, sources.portrayal},
      worker_([this, &preparation, sources = std::move(sources)](std::stop_token stop) mutable {
          load(preparation, std::move(sources), stop);
      }) {}

bool BackgroundLoader::requestViewport(NoaaViewport viewport, std::optional<ChartProviderSelection> providers) {
    if (!followViewport_) return false;
    std::unique_lock lock(mutex_);
    if (viewport_) stabilizeViewportBand(viewport, viewport_->viewport);
    if (!providers && viewport_ && viewport_->viewport == viewport) return false;
    meshStop_.request_stop();
    const bool tracking = !providers && !starting_ && viewport_ &&
        overlapsViewport(viewport_->viewport.area, viewport.area) &&
        std::ranges::any_of(desiredCells_, loader_detail::navigationVector);
    // A provider edit changes coverage even at a stationary camera. Interrupt
    // the old selection and let the worker apply the edit after its watcher joins.
    if (providers) pendingProviders_ = providers;
    // A distant jump cannot use the previous visible batch. For a nearby
    // pan or zoom, the watcher checks which cells and mesh pages still serve it.
    const bool quiltChanged = viewport_ && viewport_->viewport.quilt != viewport.quilt;
    if (providers || quiltChanged || (activity_ == Activity::background && !watchingReadAhead_) || starting_ ||
        (loadingViewport_ && !overlapsViewport(loadingViewport_->area, viewport.area))) {
        viewportStop_.request_stop();
    }
    viewport_ = {viewport, Clock::now()};
    viewportPending_ = true;
    changed_.notify_all();
    // Give a local selection a small fraction of one frame to take the
    // place of the stale plan. Never wait for chart data or a transfer.
    if (!tracking) return false;
    const auto before = generation_;
    return changed_.wait_for(lock, std::chrono::milliseconds(10), [&] { return generation_ != before; });
}

void BackgroundLoader::requestSafety(SafetyConfiguration configuration, NoaaViewport viewport) {
    if (!followViewport_) return;
    const std::lock_guard lock(mutex_);
    if (configuration.revision <= safety_.revision) return;
    meshStop_.request_stop();
    safety_ = std::move(configuration);
    if (viewport_) stabilizeViewportBand(viewport, viewport_->viewport);
    if (!viewport_ || viewport_->viewport != viewport) viewport_ = {std::move(viewport), Clock::now()};
    viewportStop_.request_stop();
    viewportPending_ = true;
    changed_.notify_all();
}

void BackgroundLoader::protectDisplayedCharts(std::span<const ActiveChart> charts) {
    const std::lock_guard lock(mutex_);
    displayedCharts_.clear();
    for (const auto& entry : charts) {
        displayedCharts_.insert(entry.chart->id());
    }
}

namespace {

bool isRasterCell(const ChartSources& sources, const std::string& id) {
    if (!sources.providerCatalogue) return false;
    const auto provider = sources.providerCatalogue->find(id);
    return provider != sources.providerCatalogue->end() && isRasterProvider(provider->second.provider);
}

bool rasterPackagePending(const ChartSources& sources, const std::string& id) {
    if (sources.offline || !isRasterCell(sources, id)) return false;
    const auto& cell = sources.providerCatalogue->at(id);
    std::error_code ignored;
    return !cell.downloadUrl().empty() && !std::filesystem::is_regular_file(
        providerPackagePath(sources.cacheDirectory, cell), ignored);
}

std::vector<ChartInventoryCell> withRemoteInventory(const ChartSources& sources,
        std::span<const ChartInventoryCell> local, const ChartViewport& viewport, ChartProviderSelection providers,
        ProviderViewportIndex* index = nullptr) {
    std::vector<ChartInventoryCell> result;
    if (providers.contains(ChartProvider::local)) result.assign(local.begin(), local.end());
    if (!sources.providerCatalogue) return result;
    // Only the viewer can substitute overview lines for high-resolution
    // country views. Keep the original area selector for headless preparation.
    if (usesInlandOverview(viewport)) {
        providers.set(ChartProvider::elwis, false);
        providers.set(ChartProvider::usace, false);
    }
    if (index) index->append(result, sources.providerCatalogue, sources.cacheDirectory, viewport, providers);
    else appendViewportCells(result, *sources.providerCatalogue, sources.cacheDirectory, viewport, providers);
    return result;
}

} // namespace

void BackgroundLoader::watch(std::stop_token done, const ChartSources& sources, CellCancellation& cells,
                             const std::vector<std::string>& unavailable, std::span<const ChartInventoryCell> local,
                             ChartProviderSelection providers, std::span<const std::string> pending,
                             const std::function<bool(const std::string&, const NoaaViewport&)>& pinnedOnScreen,
                             const std::function<bool(const std::string&, const NoaaViewport&)>& resident) {
    std::unique_lock lock(mutex_);
    const bool readAhead = watchingReadAhead_;
    std::optional<ViewRequest> examined;
    const bool rasterBatch = std::ranges::any_of(pending, [&](const auto& id) { return isRasterCell(sources, id); });
    const bool tracking = rasterBatch || std::ranges::any_of(pending, loader_detail::navigationVector);
    auto checkAt = Clock::now() + 2 * tileSelectionInterval;
    while (changed_.wait(lock, done, [&] { return viewportPending_ && viewport_ != examined; })) {
        if (pendingProviders_ || viewportStop_.stop_requested()) return;
        if (readAhead && std::ranges::none_of(pending, [&](const auto& id) { return cells.packageTransferring(id); })) {
            viewportStop_.request_stop();
            return;
        }
        // A cold refinement can outlast many camera events. Reconsider it
        // periodically throughout the drag.
        const auto initial = *viewport_;
        const auto deadline = tracking ? checkAt : initial.requested + selectionSettle;
        if (!readAhead && changed_.wait_until(lock, done, deadline, [&] {
                return pendingProviders_ || (!tracking && *viewport_ != initial);
            })) continue;
        if (done.stop_requested()) return;
        const auto next = *viewport_;
        checkAt = Clock::now() + 2 * tileSelectionInterval;
        examined = next;
        lock.unlock();
        std::optional<NoaaViewSelection> selection;
        try {
            const auto cells = withRemoteInventory(sources, local, next.viewport, providers);
            // The watcher only reads existing metadata. The new visible batch owns cold catalogue discovery.
            std::error_code ignored;
            const bool cachedNoaa = providers.contains(ChartProvider::noaa) && std::filesystem::is_regular_file(
                sources.cacheDirectory / "noaa" / "catalog-v1.txt", ignored);
            selection = chartCellsForViewportAndNearby(next.viewport, cells, sources.cacheDirectory, cachedNoaa,
                                                       false, sources.offline, done, 0, {}, unavailable);
        } catch (const std::exception&) {
            // The main loop reports selection errors when it handles this view.
        }
        lock.lock();
        if (done.stop_requested() || viewportStop_.stop_requested()) return;
        if (readAhead && !selection) {
            viewportStop_.request_stop();
            return;
        }
        // Show the new view's charts at once, without waiting for this batch.
        if (selection && *viewport_ == next) {
            stageDesired(next.viewport, *selection);
            auto visible = std::move(selection->visible);
            for (const auto& cell : pinned_) {
                if (pinnedOnScreen(cell, next.viewport) && std::ranges::find(visible, cell) == visible.end()) {
                    visible.push_back(cell);
                }
            }
            const auto ready = [&](const std::string& cell) { return resident(cell, next.viewport); };
            if (readAhead) {
                std::erase_if(visible, ready);
                if (!cells.keepPredictedTransfer(visible)) {
                    viewportStop_.request_stop();
                    return;
                }
                // All speculative preparation has stopped. The download
                // commits under its normal cache lock, then idle() returns.
                continue;
            }
            cells.keepOnly(visible);
            const auto& loading = sources.meshRequest.viewport;
            const auto& required = next.viewport.meshViewport;
            const auto nextNeeded = std::ranges::find_if_not(visible, ready);
            bool obsoletePage = false;
            if (nextNeeded != visible.end() && loading && required && isRasterCell(sources, *nextNeeded)) {
                const auto bounds = required->rasterRequired.value_or(required->required);
                // Only vector mesh reads promise the preferred margin.
                // Raster refinement builds the visible rectangle rounded
                // to tile boundaries. Never wait on an imaginary margin.
                const auto target = loading->rasterRequired.value_or(loading->required);
                obsoletePage = !chartMeshCovers(bounds, ChartMeshPage{target}, bounds) ||
                    !sameRasterScale(loading->metresPerPixel, required->metresPerPixel);
            } else if (nextNeeded != visible.end() && loading && required && !sources.offline &&
                       isCommunityChart(*nextNeeded)) {
                // A pan within one dense OSEA cell can leave the spatial
                // query entirely. Do not wait for its full import to finish.
                obsoletePage = !chartMeshCovers(required->required, ChartMeshPage{loading->preferred}, required->required) ||
                    (loader_detail::usesOseaPreview(sources, *nextNeeded) &&
                     required->metresPerPixel < loading->metresPerPixel * 0.85);
            }
            // Full ENC preparation writes a mesh independent of the requested page. If the
            // same cell still comes first, let it finish and read the latest page from that mesh.
            const bool restart = restartChartBatch(pending, visible, ready,
                [&](const auto& cell) { return cells.cancelled(cell); });
            if (nextNeeded != visible.end() && (obsoletePage || restart)) {
                // A package can serve another cell and every zoom level. Let a still-needed
                // transfer finish before restarting preparation for the current view.
                while (cells.packageTransferring(*nextNeeded) ||
                       (obsoletePage && !restart && rasterPackagePending(sources, *nextNeeded))) {
                    if (changed_.wait_for(lock, done, packageReadyPoll, [&] { return *viewport_ != next; })) break;
                    if (done.stop_requested()) return;
                }
                if (*viewport_ != next) continue;
            }
            if (nextNeeded == visible.end() || obsoletePage || restart) {
                viewportStop_.request_stop();
                return;
            }
        }
    }
}

Activity BackgroundLoader::activity() const {
    const std::lock_guard lock(mutex_);
    if (viewportPending_) return Activity::visible;
    return activity_ == Activity::idle && warmingCachedMesh_ ? Activity::background : activity_;
}

void BackgroundLoader::wake() {
    SDL_Event event{};
    event.type = wakeEvent_;
    SDL_PushEvent(&event);
}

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

void BackgroundLoader::stageDesired(const NoaaViewport& viewport, NoaaViewSelection& selection, bool reselect) {
    ++generation_;
    changed_.notify_all();
    desiredCells_ = selection.visible;
    const auto predictions = std::span{selection.nearby}.first(std::min(decodedPrefetchCells, selection.nearby.size()));
    predictedCells_.assign(predictions.begin(), predictions.end());
    desiredReselected_ = reselect;
    if (stage([&](LoadUpdate& update) {
        update.desired = desiredCharts(generation_, viewport, selection, pinned_);
        update.desired->stack = std::move(selection.stack);
        update.progress.emplace();
        update.error.clear();
        update.finished = false;
        update.resourceLimitedCells.clear();
        update.resourceLimits.clear();
    })) {
        wake();
    }
}

std::optional<LoadUpdate> BackgroundLoader::take() {
    const std::lock_guard lock(mutex_);
    auto update = std::exchange(updates_, std::nullopt);
    if (resources_) resources_->observeQueuedResults(0);
    changed_.notify_all();
    if (update) {
        for (auto& chart : update->charts) {
            if (chart.managedMemory) chart.managedMemory->reclassify(ResourceKind::decodedChart);
        }
    }
    return update;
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
    Clock::time_point nextTrim = Clock::time_point::min();
    bool trimPending = false;

    LoaderResidency(BackgroundLoader& parent, ChartSources& inputs)
        : owner(parent), sources(inputs), cache(parent.cacheBytes_) {}

    loader_detail::ResidencyView view() const {
        return {residentCharts, sources.portrayalRevision};
    }

    // ChartLoader and JobWindow drain the callbacks before the session exits.
    void configure() {
        if (owner.followViewport_) {
            sources.meshRequest.residentLimit = owner.cacheBytes_;
            sources.meshRequest.vectorReadAhead = sources.prefetchNm != 0;
        }
        sources.refreshStatus = [this](std::string key, RefreshStatus status) {
            owner.publish([&](LoadUpdate& update) { update.refresh.insert_or_assign(std::move(key), std::move(status)); });
        };
        if (owner.pinStartupCells_) {
            for (const auto& cell : sources.remoteCells) {
                if (std::ranges::find(owner.pinned_, cell) == owner.pinned_.end()) owner.pinned_.push_back(cell);
                cache.pin(cell);
            }
            for (const auto& cell : sources.noaaCells) {
                try {
                    const auto name = normalizeNoaaCell(cell);
                    if (std::ranges::find(owner.pinned_, name) == owner.pinned_.end()) owner.pinned_.push_back(name);
                    cache.pin(name);
                } catch (const std::exception&) {
                    // The initial batch reports invalid cell IDs alongside other source errors.
                }
            }
        }
        sources.resourceLimited = [this](std::string_view cell, std::string_view reason) {
            const std::lock_guard lock(owner.mutex_);
            syncResidency();
            const std::string id(cell);
            if ((owner.viewport_ ? view().current(id, owner.viewport_->viewport) : cache.contains(id)) ||
                !resourceLimited.insert(id).second) return;
            if (owner.stage([&](LoadUpdate& update) {
                update.resourceLimitedCells.emplace_back(id, owner.generation_);
                update.resourceLimits.insert_or_assign(id, reason);
            })) owner.wake();
        };
    }

    void syncResidency() {
        if (memoryGeneration == owner.generation_) return;
        if (owner.desiredReselected_) cache.reselect(owner.desiredCells_, owner.predictedCells_);
        else cache.show(owner.desiredCells_, owner.predictedCells_);
        memoryGeneration = owner.generation_;
        resourceLimited.clear();
    }

    void retire(LoadUpdate& update, const std::string& cell) {
        residentCharts.erase(cell);
        std::erase_if(update.charts, [&](const auto& entry) { return entry.id() == cell; });
        if (std::ranges::find(update.retiredCells, cell) == update.retiredCells.end()) {
            update.retiredCells.push_back(cell);
        }
    }

    bool evictOptional(bool stalePages = false) {
        const std::lock_guard lock(owner.mutex_);
        syncResidency();
        auto retired = cache.evictOffscreen(owner.displayedCharts_);
        if (stalePages && owner.viewport_ && owner.viewport_->viewport.meshViewport) {
            // Once replacement fails admission, even a displayed fallback
            // must release its reservations before the sole retry.
            for (const auto& cell : resourceLimited) {
                const auto found = residentCharts.find(cell);
                if (found != residentCharts.end() && !loader_detail::covers(found->second, owner.viewport_->viewport) &&
                    cache.retire(cell)) retired.push_back(cell);
            }
        }
        if (retired.empty()) return false;
        if (sources.resources) sources.resources->recordEvictions(retired.size());
        if (owner.stage([&](LoadUpdate& update) {
            for (const auto& cell : retired) retire(update, cell);
        })) owner.wake();
        return true;
    }

    void admit(Chart chart, std::stop_token token, bool awaitingRefinement = false, bool predicted = false) {
        std::unique_lock lock(owner.mutex_);
        if (!owner.changed_.wait(lock, token, [&] {
                return !owner.updates_ || loader_detail::canQueueChart(owner.updates_->charts, chart);
            }) || token.stop_requested()) return;
        if (owner.followViewport_ && !chart.rasterPage && chart.portrayalRevision != sources.portrayalRevision) return;
        syncResidency();
        const auto id = chart.id();
        const auto& fingerprint = chart.generation ? chart.generation->version().fingerprint : chart.encSource.fingerprint;
        loader_detail::ResidentChart candidate{
            fingerprint, chart.bounds, chart.meshPage, chart.portrayalRevision, chart.sourcePackageVersion,
            bool(chart.rasterPage), chart.rasterPage ? chart.rasterPage->requestedMetresPerPixel : 0.0,
            chart.rasterPage ? chart.rasterPage->minimumProjectedMetresPerPixel : 0.0, awaitingRefinement};
        // Prediction may use spare capacity only. A page for a different
        // camera must never replace an existing page or displace a fallback.
        if (predicted && (owner.viewportPending_ || cache.contains(id) ||
            residentBytes(chart) > cache.budget() - std::min(cache.budget(), cache.bytes()) ||
            std::ranges::find(owner.desiredCells_, id) != owner.desiredCells_.end())) return;
        if (!predicted && candidate.page && owner.viewport_ && !loader_detail::covers(candidate, owner.viewport_->viewport)) {
            // A newer view needs a different page extent or raster level.
            supersededPages.insert(id);
            return;
        }
        const auto prior = residentCharts.find(id);
        if (owner.followViewport_ && prior != residentCharts.end() && prior->second.fingerprint == fingerprint &&
            prior->second.portrayalRevision == chart.portrayalRevision &&
            (!prior->second.page || prior->second.page == chart.meshPage) &&
            prior->second.rasterRequestScale == candidate.rasterRequestScale &&
            prior->second.awaitingRefinement == candidate.awaitingRefinement &&
            prior->second.packageVersion == chart.sourcePackageVersion) {
            return;
        }
        const bool replacing = cache.contains(id);
        cache.add(id, residentBytes(chart));
        const auto retired = owner.followViewport_ ? cache.evict() : std::vector<std::string>{};
        if (sources.resources) sources.resources->recordEvictions(retired.size());
        const bool notify = owner.stage([&](LoadUpdate& update) {
            for (const auto& cell : retired) {
                if (cell != id || replacing) retire(update, cell);
                if (owner.generation_ == 0 || std::ranges::find(owner.desiredCells_, cell) != owner.desiredCells_.end()) {
                    if (resourceLimited.insert(cell).second) {
                        update.resourceLimitedCells.emplace_back(cell, owner.generation_);
                        update.resourceLimits.insert_or_assign(cell, "Decoded chart residency budget exceeded");
                    }
                }
            }
            if (cache.contains(id)) {
                if (replacing) {
                    std::erase_if(update.charts, [&](const auto& entry) { return entry.id() == id; });
                    update.retiredCells.push_back(id);
                }
                residentCharts.insert_or_assign(id, std::move(candidate));
                resourceLimited.erase(id);
                update.resourceLimits.erase(id);
                std::erase_if(update.resourceLimitedCells, [&](const auto& entry) { return entry.first == id; });
                update.charts.push_back(std::move(chart));
            }
            if (owner.followViewport_) update.memory = ChartMemoryStatus{cache.bytes(), cache.budget(), resourceLimited.size()};
        });
        lock.unlock();
        if (notify) owner.wake();
    }

    void trimCache(std::stop_token token) {
        if (!sources.resources) return;
        try {
            const auto disk = trimChartCacheToBudget(sources.cacheDirectory,
                sources.resources->snapshot().budget.diskBytes, token);
            sources.resources->recordEvictions(disk.removed.entries);
            if (!token.stop_requested()) {
                sources.resources->observeDiskCache(disk.retainedBytes);
                owner.publish([&](LoadUpdate& update) { update.diskCacheOverBudget = disk.overBudget; });
                trimPending = false;
            }
        } catch (const std::exception& failure) {
            if (!token.stop_requested()) std::osyncstream(std::cerr) << "Chart cache quota: " << failure.what() << '\n';
        }
        nextTrim = Clock::now() + (token.stop_requested() ? quotaRetryDelay : quotaInterval);
    }
};

namespace {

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

    explicit ProviderInventory(ChartSources& inputs) : sources(inputs), selection(inputs.selectedProviders()) {}

    void selectProviders(ChartProviderSelection next) {
        selection = next;
        sources.enableNoaa = next.contains(ChartProvider::noaa);
        sources.providers.clear();
        for (const auto provider : activeChartProviders) {
            if (provider != ChartProvider::noaa && next.contains(provider)) sources.providers.push_back(provider);
        }
    }

    void refreshProviders(std::vector<ChartProvider> providers, std::stop_token token) {
        const auto now = Clock::now();
        std::erase_if(providers, [&](auto provider) {
            const auto checked = providerPoll.find(provider);
            return checked != providerPoll.end() && (sources.offline || now < checked->second);
        });
        if (providers.empty()) return;
        auto catalogues = loadProviderCatalogues(sources, providers, token);
        if (token.stop_requested()) return;
        if (sources.providerCatalogue != catalogues &&
            std::ranges::find(providers, ChartProvider::openseamap) != providers.end()) ++oseaRevision;
        sources.providerCatalogue = std::move(catalogues);
        if (!sources.offline && std::ranges::find(providers, ChartProvider::peru) != providers.end()) {
            peruHints = peruRasterHints(*sources.providerCatalogue);
        }
        for (const auto provider : providers) providerPoll[provider] = now + std::chrono::minutes(1);
    }

    void indexLocal() {
        sources.localCells.clear();
        localById.clear();
        for (const auto& cell : inventory.cells) localById.emplace(cell.id(), &cell);
    }

    NoaaViewSelection select(const NoaaViewport& viewport, bool checkRefresh, std::stop_token token,
                             NoaaMotion motion, const std::vector<std::string>& unavailable) {
        const auto regional = chartProvidersForView(sources.providers, viewport);
        if (checkRefresh) refreshProviders(regional, token);
        if (token.stop_requested()) return NoaaViewSelection{};
        const bool includeNoaa = selection.contains(ChartProvider::noaa) && noaaCatalogueForView(sources, regional);
        const auto combined = withRemoteInventory(sources, inventory.cells, viewport, selection, &viewportIndex);
        const auto selectCells = [&](bool refresh) {
            return chartCellsForViewportAndNearby(viewport, combined, sources.cacheDirectory, includeNoaa,
                                                  refresh, sources.offline, token, sources.prefetchNm, motion, unavailable);
        };
        try {
            if (!checkRefresh || !includeNoaa) return selectCells(false);
            return withNoaaCatalogueRefresh(sources.cacheDirectory, sources.catalogueRefresh, sources.offline,
                token, selectCells, [&](std::string) {
                    sources.refreshStatus("NOAA catalogue",
                        readRefreshStatus(sources.cacheDirectory / "noaa" / "catalog-v1.txt"));
                });
        } catch (const std::exception& failure) {
            if (combined.empty() || token.stop_requested()) throw;
            std::osyncstream(std::cerr) << "NOAA catalog: " << failure.what() << '\n';
            return chartCellsForViewportAndNearby(viewport, combined, sources.cacheDirectory, false,
                                                  false, sources.offline, token, sources.prefetchNm, motion, unavailable);
        }
    }
};

} // namespace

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

    void scanCachedMeshes(std::stop_token token) {
        auto found = discoverCachedEncSources(sources.cacheDirectory, providers.selection.contains(ChartProvider::noaa),
                                              sources.providers, sources.providerCatalogue, token, sources.resources.get());
        if (token.stop_requested()) return;
        std::deque<CachedMeshJob> jobs;
        // Many OSEA cells share one immutable package. Stat it once per scan.
        std::unordered_map<std::filesystem::path, std::optional<CachedMeshSource>> packages;
        const auto add = [&](std::string id, const std::filesystem::path& path) {
            if (!providers.selection.includesCell(id)) return;
            const auto [entry, inserted] = packages.try_emplace(path);
            if (inserted) entry->second = cachedMeshSource(path);
            if (const auto& source = entry->second) {
                const auto prior = preparedMeshSources.find(id);
                if (prior == preparedMeshSources.end() || prior->second != *source) {
                    jobs.push_back({std::move(id), *source});
                }
            }
        };
        for (const auto& cell : providers.inventory.cells) {
            if (token.stop_requested()) return;
            add(cell.id(), cell.source);
        }
        for (const auto& [id, path] : found.archives) {
            if (token.stop_requested()) return;
            if (providers.localById.contains(id)) continue;
            if (const auto local = installedLocalChartId(sources.cacheDirectory, id);
                !local.empty() && providers.localById.contains(local)) continue;
            add(id, path);
        }
        std::erase_if(preparedMeshSources, [&](const auto& entry) {
            return !providers.localById.contains(entry.first) && !found.archives.contains(entry.first);
        });
        cachedMeshJobs = std::move(jobs);
        cachedMeshCatalogue = std::move(found.providerCatalogue);
        scannedOseaRevision = providers.oseaRevision;
        nextMeshScan = Clock::now() + cachedMeshRescanDelay;
    }

    void recordCachedMesh(CachedMeshResult result) {
        if (result.revision != sources.portrayalRevision || !providers.selection.includesCell(result.job.cell)) return;
        if (!result.failure) {
            if (result.finished) preparedMeshSources.insert_or_assign(result.job.cell, std::move(result.job.source));
            else if (!result.prediction) cachedMeshJobs.push_front(std::move(result.job));
            return;
        }
        try {
            std::rethrow_exception(result.failure);
        } catch (const ResourcePressure&) {
            // Admission may succeed on the next sweep.
        } catch (const std::exception& error) {
            std::osyncstream(std::cerr) << "Cached ENC " << result.job.cell << ": " << error.what() << '\n';
        }
        // Retry failures on the next scan without losing the remaining queue.
    }

    void prepareCachedMesh(std::stop_token token, std::optional<CachedMeshJob> prediction = {}) {
        std::unique_lock guard(owner.mutex_);
        if (owner.viewportPending_ || token.stop_requested()) return;
        const auto quiet = owner.viewport_ ? Clock::now() - owner.viewport_->requested : Clock::duration::max();
        const unsigned limit = loader_detail::idleMeshJobs(preparation.size(), quiet);
        Results jobs;
        if (prediction) {
            jobs.push_back({std::move(*prediction), sources.portrayalRevision, {}, false, true});
        } else {
            // Bound simultaneous decoder reservations just as for viewport loads.
            auto available = sources.resources
                ? ResourceSnapshot::optionalCapacity(sources.resources->snapshot().budget.temporaryBytes)
                : vectorReadAheadBytes;
            while (jobs.size() < limit && !cachedMeshJobs.empty()) {
                auto& job = cachedMeshJobs.front();
                const auto prior = preparedMeshSources.find(job.cell);
                if (prior != preparedMeshSources.end() && prior->second == job.source) {
                    cachedMeshJobs.pop_front(); // Already prepared by prediction.
                    continue;
                }
                if (cachedMeshCatalogue) {
                    const auto it = cachedMeshCatalogue->find(job.cell);
                    if (it != cachedMeshCatalogue->end() && it->second.osea) {
                        const auto bytes = oseaSliceReservation(it->second.osea->length);
                        if (!jobs.empty() && bytes > available) break;
                        available -= std::min(available, bytes);
                    }
                }
                jobs.push_back({std::move(job), sources.portrayalRevision});
                cachedMeshJobs.pop_front();
            }
        }
        if (jobs.empty()) return;
        std::vector<ChartInventoryCell> local;
        std::vector<std::string> remote;
        for (const auto& result : jobs) {
            const auto& id = result.job.cell;
            if (const auto it = providers.localById.find(id); it != providers.localById.end()) local.push_back(*it->second);
            else remote.push_back(id);
        }
        auto cached = sources;
        if (!prediction) cached.providerCatalogue = cachedMeshCatalogue;
        cached.offline = true;
        cached.refresh = cached.refreshCachedCells = false;
        cached.refreshStatus = {};
        cached.resourceLimited = {};
        auto prepare = [cached = std::move(cached), jobs = std::move(jobs), local = std::move(local),
                        remote = std::move(remote)](ChartLoader& warmer, std::stop_token workStop) mutable {
            const auto done = [&](const std::string& id, std::exception_ptr failure) {
                for (auto& result : jobs) {
                    if (result.job.cell != id) continue;
                    result.failure = std::move(failure);
                    result.finished = true;
                    break;
                }
            };
            try {
                std::vector<const ChartInventoryCell*> input;
                for (const auto& cell : local) input.push_back(&cell);
                warmer.warmCached(cached, input, remote, done, workStop);
            } catch (const std::exception&) {
                if (!workStop.stop_requested()) {
                    for (auto& result : jobs) if (!result.finished) result.failure = std::current_exception();
                }
            }
            return std::move(jobs);
        };
        if (preparation.size() <= 1) {
            guard.unlock();
            for (auto& result : prepare(loader, token)) recordCachedMesh(std::move(result));
            return;
        }
        // The viewport token can change while other idle tasks run. Keep a
        // separate cancellation source until this batch has drained.
        cacheLoader.reusePortrayal(loader);
        owner.meshStop_ = std::stop_source{};
        cachedMeshWorker = std::jthread([this, prepare = std::move(prepare), cancellation = owner.meshStop_]
                                        (std::stop_token done) mutable {
            const auto cancel = [&] { cancellation.request_stop(); };
            const std::stop_callback shutdown(stop, cancel);
            const std::stop_callback workerStop(done, cancel);
            auto result = prepare(cacheLoader, cancellation.get_token());
            const std::lock_guard lock(owner.mutex_);
            cachedMeshResult = std::move(result);
            owner.changed_.notify_all();
        });
        owner.warmingCachedMesh_ = true;
    }

    void takeCompleted() {
        if (cachedMeshResult) {
            // Completion is published once the worker has released its work.
            cachedMeshWorker.join();
            owner.warmingCachedMesh_ = false;
            for (auto& result : *cachedMeshResult) recordCachedMesh(std::move(result));
            cachedMeshResult.reset();
            owner.wake();
        }
    }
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
                   const std::function<void()>& afterAdmission = {}) {
        try {
            auto batch = sources;
            // Repage an installed chart immediately. Optional updates can run once the view has coverage.
            if (cells) batch.refreshCachedCells = false;
            // Use a complete cached enhancement immediately. A miss shows
            // original coverage while the first view is being refined.
            // Keep the filtered pixels on short pans. On a large pan,
            // one already loaded sheet must not force all its new neighbours
            // to finish filtering before any preview can appear.
            const auto& request = batch.meshRequest;
            const bool filtered = request.rasterScaling != RasterScaling::original && request.viewport;
            const bool overview = filtered &&
                (batch.remoteCells.empty() || std::ranges::any_of(batch.remoteCells, [&](const auto& id) {
                    if (!isRasterCell(batch, id)) return false;
                    const auto prior = residency.residentCharts.find(id);
                    if (prior == residency.residentCharts.end() || !prior->second.raster) return true;
                    const auto& resident = prior->second;
                    if (request.viewport->metresPerPixel > resident.rasterRequestScale * 1.14) return true;
                    const auto center = request.viewport->rasterRequired.value_or(request.viewport->required).center();
                    return resident.page && !chartPageIntersects(*resident.page, {center.x, center.y, center.x, center.y});
                }));
            const bool zoomIn = filtered && !overview && std::ranges::any_of(batch.remoteCells, [&](const auto& id) {
                const auto prior = residency.residentCharts.find(id);
                if (prior == residency.residentCharts.end() || !prior->second.raster) return false;
                const auto& resident = prior->second;
                const auto scale = request.viewport->metresPerPixel;
                return scale < resident.rasterRequestScale &&
                    !sameRasterScale(resident.rasterRequestScale, scale, resident.rasterSamplingFloor);
            });
            const bool preview = overview || zoomIn;
            if (preview) batch.meshRequest.rasterPass = zoomIn ? RasterPass::zoomPreview : RasterPass::preview;
            if (cells && owner.followViewport_ && !batch.offline && !batch.refresh) {
                batch.meshRequest.oseaPass = OseaPass::preview;
            }
            std::vector<std::string> refine;
            std::exception_ptr loadError;
            try {
                loader.stream(batch, [&](Chart chart) {
                    const bool pending = loader_detail::needsOseaRefinement(chart) ||
                        (preview && chart.rasterPage && !chart.rasterPage->tiles.empty() &&
                         chart.rasterPage->filteredTiles.empty());
                    if (pending) refine.push_back(chart.id());
                    residency.admit(std::move(chart), token, pending);
                    if (afterAdmission) afterAdmission();
                },
                    [&](LoadProgress progress) {
                        owner.publish([&](LoadUpdate& update) {
                            if (owner.viewportPending_ || token.stop_requested()) return;
                            update.progress.emplace(std::move(progress));
                            update.finished = false;
                        });
                    }, token, cells);
            } catch (const std::exception&) {
                // A failed neighbour must not leave a successful preview
                // marked as missing at the end of the refinement pass.
                loadError = std::current_exception();
            }
            if (!refine.empty() && !token.stop_requested()) {
                // A newer viewport gets a chance to fill its missing areas
                // before we start an expensive second pass on this one.
                if (cells) {
                    const std::lock_guard lock(owner.mutex_);
                    if (owner.viewportPending_) {
                        owner.viewportStop_.request_stop();
                        return;
                    }
                }
                // Reuse verified packs and raster tiles without another transfer.
                batch.meshRequest.rasterPass = RasterPass::display;
                batch.meshRequest.oseaPass = OseaPass::refine;
                batch.offline = true;
                batch.refresh = batch.refreshCachedCells = false;
                batch.area.reset();
                batch.localInputs.clear();
                batch.localCells.clear();
                batch.noaaCells.clear();
                batch.remoteCells = std::move(refine);
                loader.stream(batch, [&](Chart chart) { residency.admit(std::move(chart), token); },
                              {}, token, cells);
            }
            if (loadError) std::rethrow_exception(loadError);
        } catch (const ResourcePressure& pressure) {
            for (const auto& cell : sources.noaaCells) sources.resourceLimited(cell, pressure.what());
            for (const auto& cell : sources.remoteCells) sources.resourceLimited(cell, pressure.what());
            for (const auto* cell : sources.localCells) sources.resourceLimited(cell->id(), pressure.what());
            throw;
        }
    }

    void markFinished(LoadUpdate& update, std::string error) {
        residency.trimPending = true;
        residency.syncResidency();
        if (owner.followViewport_) {
            update.memory = ChartMemoryStatus{residency.cache.bytes(), residency.cache.budget(),
                                              residency.resourceLimited.size()};
        }
        update.progress.reset();
        update.error = std::move(error);
        update.finished = true;
    }

    void finish(std::string error) {
        owner.publish([&](LoadUpdate& update) { markFinished(update, std::move(error)); });
    }

    bool startup() {
        residency.configure();
        // An interactive camera already has a viewport. Start on the same
        // cancellable path as a pan, avoiding a second catalogue/area pass.
        // Keep explicit inputs, refreshes and batch jobs on the import path.
        if (owner.followViewport_ && sources.areaView && sources.area && !sources.refresh &&
            sources.noaaCells.empty() && sources.remoteCells.empty() && sources.localInputs.empty() &&
            sources.localCells.empty() && *sources.area == sources.areaView->area) {
            const std::lock_guard lock(owner.mutex_);
            if (!owner.viewport_) {
                owner.viewport_ = ViewRequest{*sources.areaView, Clock::now() - networkSettle};
                owner.viewportPending_ = true;
            }
            sources.area.reset();
            owner.starting_ = false;
            return true;
        }
        std::string initialError;
        const auto startupToken = owner.viewportStop_.get_token();
        try {
            if (owner.followViewport_ && !sources.localInputs.empty()) {
                owner.publish([](LoadUpdate& update) { update.progress = LoadProgress{0, 0, "Finding local ENC cells"}; });
                providers.inventory = discoverLocalChartInventory(sources.localInputs, sources.cacheDirectory,
                                                                  stop, sources.resources.get());
                sources.localInputs.clear();
                if (const auto home = providers.inventory.projectedBounds(); home.valid()) {
                    owner.publish([&](LoadUpdate& update) { update.inventoryBounds = home; });
                }
                if (!providers.inventory.errors.empty()) {
                    initialError = std::to_string(providers.inventory.errors.size()) + " local ENC source(s) could not be indexed.";
                    for (const auto& error : providers.inventory.errors) initialError += "\n" + error;
                }
            }
            const auto token = owner.followViewport_ ? startupToken : stop;
            const std::stop_callback cancel(stop, [source = owner.viewportStop_]() mutable { source.request_stop(); });
            providers.refreshProviders(requestedProviderCatalogues(sources), token);
            loadBatch(token);
        } catch (const std::exception& failure) {
            if (!startupToken.stop_requested()) {
                if (!initialError.empty()) initialError += '\n';
                initialError += failure.what();
            }
        }
        if (stop.stop_requested()) return false;
        {
            const std::lock_guard lock(owner.mutex_);
            owner.activity_ = Activity::idle;
            owner.starting_ = false;
            // An explicit cell that did not load is reported now; later views
            // neither wait for it nor retry it.
            if (!startupToken.stop_requested()) {
                std::erase_if(owner.pinned_, [&](const std::string& cell) {
                    return !residency.cache.contains(cell) && !residency.resourceLimited.contains(cell);
                });
            }
        }
        awaitingInventory = providers.inventory.cells.empty() && !providers.inventory.deferred.empty() &&
            !(providers.selection.contains(ChartProvider::noaa) && noaaCatalogueForView(sources, {})) && initialError.empty();
        if (!awaitingInventory) {
            if (!owner.followViewport_ && !owner.warmCachedMeshes_) residency.trimCache(stop);
            finish(std::move(initialError));
        }
        if (!owner.followViewport_ && !owner.warmCachedMeshes_) return false;

        if (sources.areaView && std::ranges::any_of(residency.residentCharts, [](const auto& item) {
                return item.second.raster;
            })) {
            previousView = sources.areaView;
            trackingRaster = true;
        }
        sources.area.reset();
        sources.localInputs.clear();
        sources.refresh = false;
        providers.indexLocal();
        return true;
    }

    InventoryRetry retryInventory(std::stop_token token, CachedMeshSweep& sweep) {
        try {
            const auto result = retryLocalChartInventory(providers.inventory, sources.cacheDirectory, token,
                                                         sources.resources.get());
            if (result == InventoryRetry::added) {
                providers.indexLocal();
                sweep.nextMeshScan = Clock::time_point::min();
                if (const auto home = providers.inventory.projectedBounds(); home.valid()) {
                    owner.publish([&](LoadUpdate& update) { update.inventoryBounds = home; });
                }
                if (std::exchange(awaitingInventory, false)) finish({});
            } else if (result == InventoryRetry::failed) {
                awaitingInventory = false;
                finish("A local ENC source could not be indexed.\n" + providers.inventory.errors.back());
            }
            return result;
        } catch (const std::exception& failure) {
            if (!token.stop_requested()) finish(failure.what());
            return InventoryRetry::deferred;
        }
    }

    std::vector<std::string> unavailable() const {
        std::vector<std::string> cells;
        cells.reserve(retryAfter.size());
        for (const auto& entry : retryAfter) cells.push_back(entry.first);
        std::ranges::sort(cells);
        return cells;
    }

    bool dueForRefresh(const std::string& cell) const {
        if (sources.offline || providers.localById.contains(cell)) return false;
        // Never consult stale publisher status for a local ZIP, installed
        // edition or snapshot. Only direct downloads have a refresh cycle.
        if (sources.providerCatalogue) {
            const auto provider = sources.providerCatalogue->find(cell);
            if (provider != sources.providerCatalogue->end() && provider->second.downloadUrl().empty()) return false;
        }
        const auto status = readRefreshStatus(remoteChartArchive(sources, cell));
        const auto now = refreshNow();
        if (status.due(sources.cellRefresh, now)) return true;
        if (!sources.providerCatalogue) return false;
        const auto provider = sources.providerCatalogue->find(cell);
        return provider != sources.providerCatalogue->end() &&
            provider->second.version() != residency.residentCharts.at(cell).packageVersion &&
            (status.failure.empty() || now - status.lastAttempt >= sources.cellRefresh.retryAfter);
    }

    void prepareSafety(std::unique_lock<std::mutex>& lock, CachedMeshSweep& sweep) {
        // Freeze one finite work set. Ordinary view requests continue to
        // coalesce while this set prepares, including during continuous pans.
        const auto view = owner.viewport_->viewport;
        const auto requested = owner.safety_;
        attemptedSafety = requested.revision;
        owner.activity_ = Activity::visible;
        owner.viewportStop_ = std::stop_source{};
        const std::stop_callback cancel(stop, [source = owner.viewportStop_]() mutable { source.request_stop(); });
        const auto token = owner.viewportStop_.get_token();
        lock.unlock();
        residency.evictOptional();
        const auto room = residency.cache.budget() - std::min(residency.cache.budget(), residency.cache.bytes());
        SafetyPreparation batch(requested, {sources.portrayalRevision, sources.portrayal}, room);
        const auto publishSafety = [&] {
            owner.publish([&](LoadUpdate& update) {
                if (!token.stop_requested()) update.safety = batch.status();
            });
        };
        publishSafety();
        std::optional<NoaaViewSelection> selected;
        std::string failure;
        try {
            selected = providers.select(view, false, token, {}, {});
            auto desired = desiredCharts(0, view, *selected, owner.pinned_);
            const auto raster = [&](const std::string& id) { return isRasterCell(sources, id); };
            std::erase_if(desired.charts, raster);
            std::erase_if(desired.unavailable, raster);
            batch.require(desired);
            if (!desired.truncated && desired.unavailable.empty()) {
                auto pending = sources;
                pending.portrayal = requested.portrayal;
                pending.portrayalRevision = requested.revision;
                pending.cellRefresh = {}; // Use installed cells. The next viewport pass can refresh them.
                pending.meshRequest.viewport = view.meshViewport;
                pending.meshRequest.residentLimit = room;
                pending.resourceLimited = [&](std::string_view cell, std::string_view reason) { batch.fail(cell, reason); };
                loader_detail::assign(pending, desired.charts, providers.localById);
                publishSafety();
                loader.stream(pending, [&](Chart chart) {
                    batch.accept(std::move(chart));
                    publishSafety();
                }, {}, token);
            }
        } catch (const std::exception& error) {
            failure = error.what();
        }
        if (!token.stop_requested()) {
            if (!selected && failure.empty()) failure = "Could not select the chart coverage for this safety profile";
            try {
                batch.finish([&](const Chart& chart) { return loader.isCurrentGeneration(chart); }, std::move(failure));
            } catch (const std::exception& error) {
                batch.finish([](const Chart&) { return false; }, error.what());
            }
        }
        lock.lock();
        if (token.stop_requested() && !stop.stop_requested() && owner.safety_.revision == requested.revision) {
            // An interrupted, still-current edit has no terminal result. Retry
            // it with the latest providers, quilt and camera after the loop
            // applies any pending provider changes.
            attemptedSafety = sources.portrayalRevision;
        }
        if (!token.stop_requested() && owner.safety_.revision == requested.revision) {
            if (batch.status().state == SafetyPreparationState::active) {
                sources.portrayal = requested.portrayal;
                sources.portrayalRevision = requested.revision;
                retryAfter.clear();
                warmed.clear();
                nearbyToWarm.clear();
                sweep.cachedMeshJobs.clear();
                sweep.preparedMeshSources.clear();
                sweep.nextMeshScan = Clock::time_point::min();
                owner.stageDesired(view, *selected);
                residency.syncResidency();
                auto replacement = batch.release();
                const auto notify = owner.stage([&](LoadUpdate& update) {
                    // This update replaces every resident of the old portrayal
                    // before any draw call can see a replacement chart.
                    std::vector<std::string> oldVectorCharts;
                    for (const auto& [id, chart] : residency.residentCharts) {
                        if (!chart.raster) oldVectorCharts.push_back(id);
                    }
                    for (const auto& id : oldVectorCharts) {
                        residency.cache.retire(id);
                        residency.retire(update, id);
                    }
                    for (auto& chart : replacement) {
                        const auto id = chart.id();
                        residency.cache.add(id, residentBytes(chart));
                        residency.residentCharts[id] = {chart.encSource.fingerprint, chart.bounds, chart.meshPage,
                                              chart.portrayalRevision, chart.sourcePackageVersion};
                        update.charts.push_back(std::move(chart));
                    }
                    update.memory = ChartMemoryStatus{residency.cache.bytes(), residency.cache.budget(), 0};
                    update.safety = batch.status();
                });
                if (notify) owner.wake();
            } else {
                if (owner.stage([&](LoadUpdate& update) { update.safety = batch.status(); })) owner.wake();
            }
        }
        owner.activity_ = Activity::idle;
        owner.viewportPending_ = true;
    }

    bool canPrefetch() const {
        return residency.resourceLimited.empty() && (!sources.resources || !sources.resources->snapshot().pressured());
    }

    std::jthread watchBatch(CellCancellation& cells, const std::vector<std::string>& batch) {
        return std::jthread([this, &cells, &batch, skipped = unavailable()](std::stop_token done) {
            owner.watch(done, sources, cells, skipped, providers.inventory.cells, providers.selection,
                        batch, [&](const auto& id, const auto& viewport) {
                            return residency.view().pinnedOnScreen(id, viewport);
                        }, [&](const auto& id, const auto& viewport) {
                            return residency.view().current(id, viewport);
                        });
        });
    }

    enum class WarmMode { mesh, page, archive };

    void warmBatch(const ChartSources& background, const std::vector<std::string>& batch,
                   std::stop_token token, WarmMode mode = WarmMode::mesh) {
        // Disk-only work can always yield immediately to the new camera.
        std::optional<CellCancellation> cells;
        std::jthread monitor;
        const auto cold = [&](const auto& id) {
            std::error_code ignored;
            return !loader_detail::installedOnly(background, id) &&
                   !std::filesystem::is_regular_file(remoteChartArchive(background, id), ignored);
        };
        if (!background.offline && std::ranges::any_of(batch, cold)) {
            // Register before dispatch so even a fast pan at the start of
            // a transfer goes through the watcher. idle() clears the flag
            // after the monitor has joined, including on errors.
            const std::lock_guard lock(owner.mutex_);
            if (token.stop_requested()) return;
            monitor = watchBatch(cells.emplace(batch, background.providerCatalogue), batch);
            owner.watchingReadAhead_ = true;
        }
        if (mode == WarmMode::archive) {
            prefetchChartPackages(background, batch, token, cells ? &*cells : nullptr);
        } else if (mode == WarmMode::page) {
            loader.prefetchRemote(background, batch, [&](Chart) { warmed.insert(batch.front()); },
                                  token, cells ? &*cells : nullptr);
        } else {
            loader.warmRemote(background, batch, [&](const auto& id) { warmed.insert(id); },
                              token, cells ? &*cells : nullptr);
        }
    }

    void warmNearby(CachedMeshSweep& sweep, std::stop_token token) {
        if (!canPrefetch()) {
            nearbyToWarm.clear();
            return;
        }
        auto background = sources;
        background.refreshCachedCells = false;
        background.refresh = false;
        const auto& first = nearbyToWarm.front().id;
        if (nearbyToWarm.front().archiveOnly) {
            const auto provider = sources.providerCatalogue->at(first).provider;
            // Keep the raster queue serial. Independent inland ZIPs can use
            // the provider's available slots in distance order.
            const auto limit = isInlandProvider(provider)
                ? std::min(std::max(1U, sources.downloadJobs), chartProvider(provider).perOrigin) : 1U;
            std::vector<std::string> batch;
            while (!nearbyToWarm.empty() && batch.size() < limit && nearbyToWarm.front().archiveOnly &&
                   sources.providerCatalogue->at(nearbyToWarm.front().id).provider == provider) {
                batch.push_back(std::move(nearbyToWarm.front().id));
                nearbyToWarm.pop_front();
            }
            warmBatch(background, batch, token, WarmMode::archive);
            return;
        }
        if (isRasterCell(sources, first)) {
            const auto& cell = sources.providerCatalogue->at(first);
            auto id = std::move(nearbyToWarm.front().id);
            nearbyToWarm.pop_front();
            // Never download Brazil blocks or the archive for speculative work.
            background.offline |= cell.snapshotOnly();
            const auto prediction = loader_detail::neighborRasterPage(*previousView, motion, cell);
            if (prediction) {
                background.meshRequest.viewport = prediction;
                background.meshRequest.rasterScaling = RasterScaling::original;
                background.meshRequest.residentLimit = std::min<std::size_t>(owner.cacheBytes_, 8 * mebibyte);
                warmBatch(background, {id}, token, WarmMode::page);
            } else if (!cell.snapshotOnly()) {
                warmBatch(background, {id}, token);
            }
            return;
        }
        if (isCommunityChart(first)) {
            auto id = std::move(nearbyToWarm.front().id);
            nearbyToWarm.pop_front();
            const auto& cell = sources.providerCatalogue->at(id);
            if (!sources.offline && cell.archiveId() == predictedPack) {
                // Keep the cancellable transfer separate from building the
                // full mesh. Only this one predicted pack may use the network.
                predictedPack.clear();
                warmBatch(background, {id}, token, WarmMode::archive);
                sweep.nextMeshScan = Clock::time_point::min();
            }
            if (token.stop_requested()) return;
            if (cell.osea) {
                const auto available = sources.resources
                    ? ResourceSnapshot::optionalCapacity(sources.resources->snapshot().budget.temporaryBytes)
                    : vectorReadAheadBytes;
                if (!loader_detail::canWarmOsea(*cell.osea, std::min(available, vectorReadAheadBytes))) return;
            }
            const auto source = cachedMeshSource(providerPackagePath(sources.cacheDirectory, cell));
            if (!source) return;
            const auto prior = sweep.preparedMeshSources.find(id);
            if (prior == sweep.preparedMeshSources.end() || prior->second != *source) {
                // Use the independent, single-job mesh lane. The foreground
                // can select another view while this generation commits.
                sweep.prepareCachedMesh(token, CachedMeshSweep::CachedMeshJob{std::move(id), *source});
            }
            return;
        }
        std::vector<std::string> batch;
        while (!nearbyToWarm.empty() && batch.size() < std::max(1U, sources.downloadJobs) &&
               !nearbyToWarm.front().archiveOnly && !isCommunityChart(nearbyToWarm.front().id) &&
               !isRasterCell(sources, nearbyToWarm.front().id)) {
            batch.push_back(std::move(nearbyToWarm.front().id));
            nearbyToWarm.pop_front();
        }
        warmBatch(background, batch, token);
    }

    void idle(std::unique_lock<std::mutex>& lock, CachedMeshSweep& sweep) {
        const auto now = Clock::now();
        const auto inventoryAt = providers.inventory.deferred.empty() ? Clock::time_point::max() : retryInventoryAt;
        auto meshAt = !owner.warmCachedMeshes_ || owner.warmingCachedMesh_ ? Clock::time_point::max() : sweep.cachedMeshJobs.empty()
            ? sweep.nextMeshScan : now;
        // Even with spare workers, keep disk and decoder bandwidth free during navigation.
        if (owner.viewport_) {
            meshAt = std::max(meshAt, owner.viewport_->requested + optionalPreparationSettle);
        }
        auto nearbyAt = nearbyToWarm.empty() ? Clock::time_point::max() : now;
        // An uninstalled Brazil neighbour must verify and decompress a
        // snapshot block from the beginning. A moving camera would cancel
        // and restart that same read on every pan. Installed tile prediction
        // has already run and visible sheets never wait here.
        if (!nearbyToWarm.empty() && owner.viewport_ &&
            loader_detail::snapshotOnly(sources, nearbyToWarm.front().id)) {
            nearbyAt = std::max(now, owner.viewport_->requested + optionalPreparationSettle);
        }
        if (!nearbyToWarm.empty() && owner.viewport_ && isCommunityChart(nearbyToWarm.front().id)) {
            // Let the camera settle before starting an optional import.
            // Predicted transfers and prepared-page reads can run earlier.
            if (owner.warmingCachedMesh_) nearbyAt = Clock::time_point::max();
            else if (sources.offline || sources.providerCatalogue->at(nearbyToWarm.front().id).archiveId() != predictedPack) {
                nearbyAt = std::max(nearbyAt, owner.viewport_->requested + optionalPreparationSettle);
            }
        }
        const auto trimAt = sources.resources && residency.trimPending ? residency.nextTrim : Clock::time_point::max();
        const auto idleWorkAt = std::min({inventoryAt, meshAt, nearbyAt, trimAt});
        const auto interrupted = [&] { return owner.viewportPending_ || sweep.cachedMeshResult.has_value(); };
        if (idleWorkAt == Clock::time_point::max()) {
            owner.changed_.wait(lock, stop, interrupted);
            return;
        }
        if (owner.changed_.wait_until(lock, stop, idleWorkAt, interrupted) || stop.stop_requested()) return;

        // Run a bounded amount of idle work before checking the viewport again.
        owner.activity_ = Activity::background;
        owner.viewportStop_ = std::stop_source{};
        const std::stop_callback cancel(stop, [source = owner.viewportStop_]() mutable { source.request_stop(); });
        const auto token = owner.viewportStop_.get_token();
        lock.unlock();
        auto retried = InventoryRetry::idle;
        const bool runMeshSweep = inventoryAt != idleWorkAt &&
            (meshAt < nearbyAt || (preferCachedMeshes && meshAt <= now));
        if (inventoryAt == idleWorkAt) {
            retried = retryInventory(token, sweep);
            retryInventoryAt = Clock::now();
            if (retried == InventoryRetry::deferred) retryInventoryAt += inventoryRetryDelay;
        } else if (trimAt == idleWorkAt) {
            residency.trimCache(token);
        } else if (runMeshSweep) {
            preferCachedMeshes = false;
            try {
                // A foreground refresh may have replaced a pack while the
                // sweep was paused. Rebuild the queue from live slices before
                // dispatch, keeping completions whose sources are unchanged.
                if (sweep.cachedMeshJobs.empty() || sweep.scannedOseaRevision != providers.oseaRevision) {
                    sweep.scanCachedMeshes(token);
                }
                if (!sweep.cachedMeshJobs.empty() && !token.stop_requested()) sweep.prepareCachedMesh(token);
            } catch (const std::exception& failure) {
                if (!token.stop_requested()) {
                    std::osyncstream(std::cerr) << "Cached ENC discovery: " << failure.what() << '\n';
                    sweep.cachedMeshJobs.clear();
                    sweep.nextMeshScan = Clock::now() + cachedMeshRescanDelay;
                }
            }
        } else {
            preferCachedMeshes = true;
            try {
                warmNearby(sweep, token);
            } catch (const std::exception& failure) {
                if (!token.stop_requested()) std::osyncstream(std::cerr) << "ENC prefetch: " << failure.what() << '\n';
            }
        }
        lock.lock();
        owner.watchingReadAhead_ = false;
        owner.activity_ = Activity::idle;
        if (retried == InventoryRetry::added && owner.viewport_) owner.viewportPending_ = true;
        if (sweep.cachedMeshJobs.empty() && nearbyToWarm.empty() && !owner.viewportPending_) owner.wake();
    }

    void loadVisible(const ViewRequest& view, std::stop_token token, std::optional<NoaaViewSelection>& selection,
                     std::vector<std::string>& needed, std::string& error) {
        if (!needed.empty() && sources.resources && sources.resources->snapshot().pressured()) {
            const auto before = sources.resources->snapshot().releaseSequence;
            if (residency.evictOptional()) static_cast<void>(sources.resources->waitForRelease(before, token, networkSettle));
        }
        bool retriedResources = false;
        for (int round = 0;; ++round) {
            residency.supersededPages.clear();
            CellCancellation cancelled(needed, sources.providerCatalogue);
            const auto attempt = [&](const std::vector<std::string>& batch) {
                if (!selection || batch.empty()) return;
                const auto monitor = watchBatch(cancelled, batch);
                // A slow or unavailable preview must never delay a complete
                // detailed view or turn it into a failed request.
                const auto previewObsolete = [&] {
                    return !selection->preview.empty() && !residency.view().current(selection->preview, view.viewport) &&
                        std::ranges::all_of(selection->visible, [&](const auto& id) {
                            return residency.view().current(id, view.viewport);
                        });
                };
                try {
                    loadBatch(token, &cancelled, [&] {
                        if (previewObsolete()) cancelled.keepOnly(selection->visible);
                    });
                } catch (const std::exception& failure) {
                    if (!previewObsolete()) error = failure.what();
                }
            };
            attempt(needed);
            if (token.stop_requested()) break;
            if (sources.resources && !retriedResources && !residency.resourceLimited.empty()) {
                const auto before = sources.resources->snapshot().releaseSequence;
                const bool evicted = residency.evictOptional(true);
                // The failed reservation can also have been transient. Other
                // workers have now released their decoder workspaces even if
                // this was an empty cache with nothing available to evict.
                // Keep the original batch, cancellation state and unrelated
                // failures for the normal reporting and reselection below.
                std::vector<std::string> retryCells;
                bool otherFailure = false;
                for (const auto& cell : needed) {
                    if (residency.view().current(cell, view.viewport) || cancelled.cancelled(cell) ||
                        residency.supersededPages.contains(cell)) continue;
                    if (residency.resourceLimited.contains(cell) && (evicted || isCommunityChart(cell))) {
                        retryCells.push_back(cell);
                    } else if (!selection || cell != selection->preview) {
                        otherFailure = true;
                    }
                }
                if (!retryCells.empty()) {
                    if (evicted) static_cast<void>(sources.resources->waitForRelease(before, token, networkSettle));
                    if (token.stop_requested()) break;
                    retriedResources = true;
                    if (!otherFailure) error.clear();
                    loader_detail::assign(sources, retryCells, providers.localById);
                    attempt(retryCells);
                    if (token.stop_requested()) break;
                }
            }
            // Defer repeat failures while the user is moving around the same area.
            const auto retry = Clock::now() + std::chrono::seconds(5);
            std::vector<std::string> failed;
            for (const auto& cell : needed) {
                if (selection && cell == selection->preview) continue;
                if (!residency.view().current(cell, view.viewport) && !cancelled.cancelled(cell) &&
                    !residency.resourceLimited.contains(cell) && !residency.supersededPages.contains(cell)) {
                    retryAfter.insert_or_assign(cell, retry);
                    failed.push_back(cell);
                }
            }
            if (failed.empty()) break;
            bool pending{};
            {
                const std::lock_guard guard(owner.mutex_);
                if (owner.stage([&](LoadUpdate& update) {
                    for (const auto& cell : failed) update.failedCells.emplace_back(cell, owner.generation_);
                })) {
                    owner.wake();
                }
                pending = owner.viewportPending_;
            }
            // A new view, or enough attempts: what remains uncovered is reported.
            if (pending || round == maxReselections) break;
            try {
                auto replacement = providers.select(view.viewport, false, token, motion, unavailable());
                // Reselection may overtake the UI's first frame of the
                // preview. Keep the fallback eligible for this same camera.
                if (selection) replacement.preview = std::move(selection->preview);
                selection = std::move(replacement);
            } catch (const std::exception& failure) {
                if (!token.stop_requested()) error = failure.what();
                break;
            }
            needed = residency.view().missing(*selection, view.viewport, owner.pinned_, retryAfter);
            loader_detail::assign(sources, needed, providers.localById);
            {
                const std::lock_guard guard(owner.mutex_);
                owner.stageDesired(view.viewport, *selection, true);
                residency.syncResidency();
            }
            if (needed.empty()) break;
        }
    }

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

    void warmVectorPages(const NoaaViewport& viewport, std::stop_token token) {
        // Selection is strictly local and uses the same coverage rules as
        // demand. Do not recurse through the nearby or download queues.
        std::error_code ignored;
        const bool noaa = providers.selection.contains(ChartProvider::noaa) &&
            std::filesystem::is_regular_file(sources.cacheDirectory / "noaa" / "catalog-v1.txt", ignored);
        std::size_t remaining = std::min(owner.cacheBytes_ / 4, vectorReadAheadBytes);
        std::size_t slots = decodedPrefetchCells;
        for (const auto& next : loader_detail::vectorZoomViews(viewport, motion.zoom)) {
            if (token.stop_requested() || !canPrefetch()) return;
            const auto cells = withRemoteInventory(sources, providers.inventory.cells, next, providers.selection,
                                                   &providers.viewportIndex);
            const auto selection = chartCellsForViewportAndNearby(next, cells, sources.cacheDirectory, noaa,
                                                                  false, true, token, 0, {}, unavailable());
            for (const auto& id : selection.visible) {
                if (!slots || token.stop_requested() || !canPrefetch()) return;
                if (!loader_detail::navigationVector(id) || residency.cache.contains(id)) continue;
                if (residency.cache.bytes() >= owner.cacheBytes_) return;
                auto request = sources.meshRequest;
                request.viewport = next.meshViewport;
                request.residentLimit = std::min(remaining, owner.cacheBytes_ - residency.cache.bytes());
                if (request.residentLimit < sizeof(Chart)) return;
                --slots;
                try {
                    auto chart = loader.readPreparedPage(sources, id, request, token);
                    if (!chart || token.stop_requested()) continue;
                    const auto bytes = residentBytes(*chart);
                    if (bytes > request.residentLimit) continue;
                    remaining -= bytes;
                    residency.admit(std::move(*chart), token, false, /*predicted=*/true);
                } catch (const ResourcePressure&) {
                    return;
                } catch (const std::exception&) {
                    // A stale or missing page is repaired by visible work.
                }
            }
        }
    }

    void finishViewport(std::unique_lock<std::mutex>& lock, const ViewRequest& view, std::stop_token token,
                        std::optional<NoaaViewSelection>& selection, std::string& error, InlandReadAhead& inland, bool finished) {
        if (!token.stop_requested()) {
            std::vector<std::string> nearby;
            std::vector<std::string> downloads;
            std::vector<std::string> maintenance;
            if (selection) nearby = std::move(selection->nearby);
            if (canPrefetch()) {
                if (selection) {
                    downloads = loader_detail::peruViewportDownloads(sources, view.viewport, selection->visible, retryAfter);
                    for (const auto& cell : selection->visible) {
                        if (residency.view().current(cell, view.viewport) && dueForRefresh(cell)) maintenance.push_back(cell);
                    }
                }
                for (const auto& cell : owner.pinned_) {
                    if (!residency.cache.contains(cell) && !retryAfter.contains(cell)) {
                        maintenance.push_back(cell);
                    }
                }
            }
            if (!canPrefetch()) nearby.clear();
            const bool communityReadAhead = sources.prefetchNm && selection && sources.providerCatalogue &&
                std::ranges::any_of(selection->visible, isCommunityChart) && canPrefetch();
            std::vector<std::string> rasterCells;
            if (trackingRaster && sources.prefetchNm && selection && canPrefetch()) {
                // Visible sheets only. Speculation never opens a remote package.
                const auto include = [&](const std::string& id) {
                    if (rasterCells.size() >= 4 || !isRasterCell(sources, id) ||
                        !residency.view().current(id, view.viewport) ||
                        std::ranges::find(rasterCells, id) != rasterCells.end()) return;
                    rasterCells.push_back(id);
                };
                for (const auto& id : selection->visible) include(id);
                for (const auto& id : owner.pinned_) include(id);
            }
            const bool vectorReadAhead = trackingVector && selection && sources.prefetchNm && canPrefetch();
            const bool backgroundWork = vectorReadAhead || !inland.ids.empty() || !downloads.empty() ||
                                        !rasterCells.empty() || communityReadAhead || !nearby.empty() || !maintenance.empty();
            // Before finish() wakes the main loop, so relief sees that only prefetch remains.
            lock.lock();
            owner.loadingViewport_.reset();
            if (owner.viewportPending_) {
                if (inland.worker.joinable()) owner.viewportStop_.request_stop();
                lock.unlock();
                if (!finished) finish(std::move(error));
                lock.lock();
                return;
            }
            owner.activity_ = backgroundWork ? Activity::background : Activity::idle;
            lock.unlock();
            if (!finished) finish(std::move(error));
            if (vectorReadAhead) {
                try {
                    warmVectorPages(view.viewport, token);
                } catch (const std::exception&) {
                    // Predictions are optional, including local catalogue misses.
                }
            }
            // Report visible completion before waiting on an in-flight ZIP.
            // A camera change now cancels that transfer through the view token.
            if (inland.worker.joinable()) inland.worker.join();
            if (backgroundWork) {
                if (!rasterCells.empty()) {
                    try {
                        for (const auto& predicted : loader_detail::rasterReadAhead(view.viewport, previousView)) {
                            if (token.stop_requested() || !canPrefetch()) break;
                            auto request = sources.meshRequest;
                            request.viewport = predicted;
                            loader.warmRasterTiles(rasterCells, request, token);
                        }
                    } catch (const std::exception&) {
                        // Speculative misses cannot fail a visible chart or
                        // suppress refreshes. Demand loading will retry.
                    }
                }
                if (preparation.size() == 1 && !maintenance.empty()) {
                    // Retrying a pinned offscreen cell shares the visible preparation worker.
                    lock.lock();
                    if (owner.changed_.wait_until(lock, token, view.requested + optionalPreparationSettle,
                            [&] { return owner.viewportPending_; }) || token.stop_requested()) {
                        owner.activity_ = Activity::idle;
                        return;
                    }
                    lock.unlock();
                }
                try {
                    const auto unknownRegionalCell = [&](const auto& id) {
                        return loader_detail::unknownRegionalCell(sources, id);
                    };
                    if (std::ranges::any_of(maintenance, unknownRegionalCell)) {
                        auto pending = sources;
                        pending.remoteCells.clear();
                        std::ranges::copy_if(maintenance, std::back_inserter(pending.remoteCells), unknownRegionalCell);
                        providers.refreshProviders(requestedProviderCatalogues(pending), token);
                        std::erase_if(maintenance, unknownRegionalCell);
                    }
                    loader.prefetchRemote(sources, maintenance, [&](Chart chart) {
                        residency.admit(std::move(chart), token);
                    }, token);
                    if (communityReadAhead && sources.providerCatalogue) {
                        auto plan = oseaReadAhead(*sources.providerCatalogue, sources.cacheDirectory,
                                                  view.viewport, sources.prefetchNm, token, motion, !sources.offline);
                        predictedPack = std::move(plan.downloadPack);
                        for (auto& id : plan.cells) {
                            if (!retryAfter.contains(id)) nearby.push_back(std::move(id));
                        }
                    }
                    // In-view archives take priority over speculative pages
                    // and do not consume either raster prediction slot.
                    std::size_t rasterCount{};
                    std::optional<BrazilRasterAvailability> brazil;
                    std::erase_if(nearby, [&](const auto& cell) {
                        if (providers.localById.contains(cell) || residency.cache.contains(cell) ||
                            warmed.contains(cell)) return true;
                        if (!isRasterCell(sources, cell)) return false;
                        if (std::ranges::find(downloads, cell) != downloads.end()) return true;
                        if (rasterCount >= 2) return true;
                        if (loader_detail::snapshotOnly(sources, cell)) {
                            if (!brazil) brazil.emplace(sources.cacheDirectory);
                            if (!brazil->contains(sources.providerCatalogue->at(cell).cell)) return true;
                        }
                        ++rasterCount;
                        return false;
                    });
                    if (canPrefetch()) {
                        for (auto& id : std::span(inland.ids).subspan(inland.next))
                            nearbyToWarm.push_back({std::move(id), true});
                        for (auto& id : downloads) nearbyToWarm.push_back({std::move(id), true});
                        for (auto& id : nearby) nearbyToWarm.push_back({std::move(id)});
                    }
                } catch (const std::exception& failure) {
                    if (!token.stop_requested()) {
                        std::osyncstream(std::cerr) << "ENC prefetch: " << failure.what() << '\n';
                    }
                }
            }
        }
        lock.lock();
        owner.loadingViewport_.reset();
        owner.activity_ = Activity::idle;
        if (!owner.viewportPending_) owner.wake();
    }

    void updateViewport(std::unique_lock<std::mutex>& lock, CachedMeshSweep& sweep) {
        const auto initial = *owner.viewport_;
        // Home can jump back to a chart already in memory. Select its
        // current page promptly. Transfers still wait for networkSettle.
        const bool tracking = (trackingRaster || trackingVector) && previousView &&
            (overlapsViewport(previousView->area, initial.viewport.area) ||
             residency.view().anyOnScreen(initial.viewport));
        const auto deadline = tracking ? nextTileSelection : initial.requested + selectionSettle;
        if (owner.changed_.wait_until(lock, stop, deadline, [&] {
                return owner.pendingProviders_ || owner.safety_.revision != attemptedSafety ||
                    (!tracking && *owner.viewport_ != initial);
            }) || stop.stop_requested()) return;
        // Read the newest camera after waiting. A steady stream of events
        // must never move the deadline into the future.
        const auto view = *owner.viewport_;
        nextTileSelection = Clock::now() + tileSelectionInterval;
        // Catalogue selection may refresh over the network. Use the same
        // cancellable token as the batch so a safety request can interrupt it.
        owner.activity_ = Activity::visible;
        nearbyToWarm.clear();
        preferCachedMeshes = false;
        // Overlapping pans can reuse the catalogue currently in flight.
        // Reselect the latest view as soon as that shared work finishes.
        owner.loadingViewport_ = view.viewport;
        owner.viewportStop_ = std::stop_source{};
        const std::stop_callback cancel(stop, [source = owner.viewportStop_]() mutable { source.request_stop(); });
        const auto token = owner.viewportStop_.get_token();
        lock.unlock();

        motion = loader_detail::updateMotion(motion, previousView, view.viewport);

        std::string error;
        std::optional<NoaaViewSelection> selection;
        std::vector<std::string> needed;
        {
            const auto now = Clock::now();
            std::erase_if(retryAfter, [&](const auto& entry) { return entry.second <= now; });
        }
        try {
            // Cells that failed recently are left out, so other charts cover their area.
            selection = providers.select(view.viewport, true, token, motion, unavailable());
            needed = residency.view().missing(*selection, view.viewport, owner.pinned_, retryAfter);
            // A General sheet is usually a few hundred KiB. Request it alongside
            // the first cold detailed pack, never ahead of cached or official work.
            if (!sources.offline && sources.prefetchNm && sources.downloadJobs > 1 && sources.providerCatalogue &&
                !needed.empty() && needed.size() == selection->visible.size() &&
                std::ranges::all_of(needed, isCommunityChart) &&
                !residency.view().anyOnScreen(view.viewport)) {
                std::error_code ec;
                if (!std::filesystem::is_regular_file(remoteChartArchive(sources, needed.front()), ec)) {
                    auto preview = oseaPreview(*sources.providerCatalogue, view.viewport, token);
                    if (!preview.empty() && !retryAfter.contains(preview)) {
                        selection->preview = preview;
                        needed.insert(needed.begin(), std::move(preview));
                    }
                }
            }
        } catch (const std::exception& failure) {
            if (stop.stop_requested()) return;
            error = failure.what();
        }
        loader_detail::assign(sources, needed, providers.localById);
        sources.meshRequest.viewport = view.viewport.meshViewport;
        // A mixed view can show its cached coverage without the extra pause
        // reserved for views where every cell needs a transfer.
        const bool waitForNetwork = previousView && !sources.offline && !needed.empty() && std::ranges::all_of(needed, [&](const auto& cell) {
            if (providers.localById.contains(cell) || loader_detail::installedOnly(sources, cell)) return false;
            std::error_code ignored;
            const auto archive = remoteChartArchive(sources, cell);
            return !std::filesystem::is_regular_file(archive, ignored);
        });

        lock.lock();
        owner.loadingViewport_.reset();
        // A request that arrived during selection replaces this one.
        if (*owner.viewport_ != view || owner.safety_.revision != attemptedSafety || token.stop_requested()) return;
        // Activation follows the selection now, even if nothing has to load:
        // ready charts appear or hide without waiting for downloads.
        if (selection) {
            const auto raster = [&](const auto& id) { return isRasterCell(sources, id); };
            trackingVector = std::ranges::any_of(selection->visible, loader_detail::navigationVector);
            trackingRaster = std::ranges::any_of(selection->visible, raster) ||
                std::ranges::any_of(owner.pinned_, raster);
            owner.stageDesired(view.viewport, *selection);
            if (providers.peruHints) {
                owner.stage([&](LoadUpdate& update) { update.peruHints = std::exchange(providers.peruHints, {}); });
            }
        }
        if (waitForNetwork && owner.changed_.wait_until(lock, stop, view.requested + networkSettle, [&] {
                return *owner.viewport_ != view || owner.safety_.revision != attemptedSafety;
            })) {
            return;
        }
        if (stop.stop_requested()) return;
        owner.viewportPending_ = false;
        owner.loadingViewport_ = view.viewport;
        // On a resident hit the selection is already final. Publish it and
        // completion atomically so the SDL thread draws this view only once.
        const bool finished = selection && needed.empty();
        if (finished) markFinished(*owner.updates_, std::move(error));
        else residency.syncResidency();
        lock.unlock();
        InlandReadAhead inland;
        if (canPrefetch() && !token.stop_requested()) {
            // The inland catalogue can still be usable if NOAA selection failed.
            const std::span<const std::string> visible = selection ? std::span(selection->visible) : std::span<std::string>{};
            inland.ids = loader_detail::inlandViewportDownloads(sources, view.viewport, visible, retryAfter);
            if (!inland.ids.empty() && !needed.empty() && sources.downloadJobs > 1) {
                inland.start(sources, token);
                --sources.downloadJobs;
            }
        }
        // Pick up siblings of newly fetched packs without waiting for the
        // periodic scan. Resident pans do not require another inventory walk.
        if (!sources.offline && sources.providerCatalogue && std::ranges::any_of(needed, [&](const auto& id) {
            if (!isCommunityChart(id)) return false;
            if (!sweep.cachedMeshCatalogue || !sweep.cachedMeshCatalogue->contains(id)) return true;
            const auto cell = sources.providerCatalogue->find(id);
            return cell != sources.providerCatalogue->end() &&
                   cell->second.archiveId() != sweep.cachedMeshCatalogue->at(id).archiveId();
        })) sweep.nextMeshScan = Clock::time_point::min();
        if (!finished) loadVisible(view, token, selection, needed, error);
        if (inland.worker.joinable()) {
            inland.worker.request_stop();
            ++sources.downloadJobs;
        }
        finishViewport(lock, view, token, selection, error, inland, finished);
        previousView = view.viewport;
    }

    void run() {
        if (!startup()) return;
        CachedMeshSweep sweep(owner, preparation, loader, sources, providers, stop);
        attemptedSafety = sources.portrayalRevision;
        std::unique_lock lock(owner.mutex_);
        retryInventoryAt = Clock::now();
        const auto allPinned = owner.pinned_;
        while (!stop.stop_requested()) {
            sweep.takeCompleted();
            if (owner.pendingProviders_) {
                trackingRaster = trackingVector = false;
                providers.selectProviders(*owner.pendingProviders_);
                owner.pendingProviders_.reset();
                owner.pinned_.clear();
                std::ranges::copy_if(allPinned, std::back_inserter(owner.pinned_),
                    [&](const auto& id) { return providers.selection.includesCell(id); });
                sweep.cachedMeshJobs.clear();
                sweep.nextMeshScan = Clock::time_point::min();
                nearbyToWarm.clear();
            }
            if (owner.viewport_ && attemptedSafety != owner.safety_.revision) {
                prepareSafety(lock, sweep);
            } else if (!owner.viewportPending_) {
                idle(lock, sweep);
            } else {
                updateViewport(lock, sweep);
            }
        }
    }
};

void BackgroundLoader::load(WorkerPool& preparation, ChartSources sources, std::stop_token stop) {
    Session(*this, preparation, sources, stop).run();
}

} // namespace chart
