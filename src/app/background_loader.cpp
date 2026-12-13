/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/background_loader.hpp"
#include "charts/dataset_generation.hpp"
#include "core/raster.hpp"
#include "charts/cache_pruning.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "noaa/noaa_cell.hpp"

#include <SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <exception>
#include <unistd.h>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <syncstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace chart {
namespace {

using Clock = std::chrono::steady_clock;

// A view must stay still this long before its cells are selected, so
// continuous panning does not start and cancel work every frame.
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
// Backpressure keeps a busy or suspended window from accumulating decoded results.
constexpr std::size_t pendingChartLimit = 2;
constexpr std::size_t mebibyte = 1024 * 1024;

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

bool overlapsWrapped(Bounds area, Bounds other, double period) {
    const auto shift = std::round((area.center().x - other.center().x) / period) * period;
    return area.intersects({other.west + shift, other.south, other.east + shift, other.north});
}

bool overlapsViewport(const ChartArea& first, const ChartArea& second) {
    const auto bounds = [](const ChartArea& area) {
        return Bounds{area.west, area.south, area.east < area.west ? area.east + 360 : area.east, area.north};
    };
    return overlapsWrapped(bounds(first), bounds(second), 360);
}

void stabilizeViewportBand(ChartViewport& viewport, const ChartViewport& previous) {
    if (viewport.view && overlapsViewport(viewport.area, previous.area)) {
        viewport.maxUsageBand = chartBandForViewScale(displayedScale(*viewport.view), previous.maxUsageBand);
    }
}

} // namespace

std::size_t decodedChartBudget(unsigned cacheMiB) {
    if (cacheMiB != 0) return cacheMiB * mebibyte;
    const long pages = ::sysconf(_SC_PHYS_PAGES);
    const long pageSize = ::sysconf(_SC_PAGESIZE);
    if (pages <= 0 || pageSize <= 0) return 256 * mebibyte;
    const auto physical = static_cast<std::uint64_t>(pages) * static_cast<std::uint64_t>(pageSize);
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

void BackgroundLoader::requestViewport(NoaaViewport viewport) {
    if (!followViewport_) return;
    const std::lock_guard lock(mutex_);
    if (viewport_) stabilizeViewportBand(viewport, viewport_->viewport);
    if (viewport_ && viewport_->viewport == viewport) return;
    // A distant jump cannot use the previous visible batch. For a nearby
    // pan or zoom, the watcher checks which cells and mesh pages still serve it.
    if (activity_ == Activity::background || selectingViewport_ ||
        (loadingViewport_ && !overlapsViewport(loadingViewport_->area, viewport.area))) {
        viewportStop_.request_stop();
    }
    viewport_ = {viewport, Clock::now()};
    viewportPending_ = true;
    changed_.notify_all();
}

void BackgroundLoader::requestSafety(SafetyConfiguration configuration, NoaaViewport viewport) {
    if (!followViewport_) return;
    const std::lock_guard lock(mutex_);
    if (configuration.revision <= safety_.revision) return;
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
    return !cell.installedOnly() && !cell.snapshotOnly && !std::filesystem::is_regular_file(
        providerPackagePath(sources.cacheDirectory, cell), ignored);
}

std::vector<ChartInventoryCell> withRemoteInventory(const ChartSources& sources,
        std::span<const ChartInventoryCell> local, const ChartViewport& viewport) {
    std::vector<ChartInventoryCell> result(local.begin(), local.end());
    if (!sources.providerCatalogue || viewport.maxUsageBand <= 1 ||
        viewport.area.north - viewport.area.south > 20) return result;
    result.reserve(result.size() + sources.providerCatalogue->size());
    for (const auto& [id, cell] : *sources.providerCatalogue) {
        result.push_back(cell.inventoryCell(sources.cacheDirectory));
    }
    return result;
}

} // namespace

void BackgroundLoader::watch(std::stop_token done, const ChartSources& sources, CellCancellation& cells,
                             const std::vector<std::string>& unavailable, std::span<const ChartInventoryCell> local,
                             bool includeNoaa, std::span<const std::string> pending,
                             const std::function<bool(const std::string&, const NoaaViewport&)>& pinnedOnScreen,
                             const std::function<bool(const std::string&, const NoaaViewport&)>& resident) {
    std::unique_lock lock(mutex_);
    std::optional<ViewRequest> examined;
    while (changed_.wait(lock, done, [&] { return viewportPending_ && viewport_ != examined; })) {
        const auto next = *viewport_;
        if (changed_.wait_until(lock, done, next.requested + selectionSettle, [&] { return *viewport_ != next; })) {
            continue;
        }
        if (done.stop_requested()) return;
        examined = next;
        lock.unlock();
        std::optional<NoaaViewSelection> selection;
        try {
            const auto cells = withRemoteInventory(sources, local, next.viewport);
            // The watcher only reads existing metadata. The new visible batch owns cold catalogue discovery.
            std::error_code ignored;
            const bool cachedNoaa = includeNoaa && std::filesystem::is_regular_file(
                sources.cacheDirectory / "noaa" / "catalog-v1.txt", ignored);
            selection = chartCellsForViewportAndNearby(next.viewport, cells, sources.cacheDirectory, cachedNoaa,
                                                       false, sources.offline, done, 0, {}, unavailable);
        } catch (const std::exception&) {
            // The main loop reports selection errors when it handles this view.
        }
        lock.lock();
        // Show the new view's charts at once, without waiting for this batch.
        if (selection && *viewport_ == next) {
            stageDesired(next.viewport, *selection);
            auto visible = std::move(selection->visible);
            for (const auto& cell : pinned_) {
                if (pinnedOnScreen(cell, next.viewport) && std::ranges::find(visible, cell) == visible.end()) {
                    visible.push_back(cell);
                }
            }
            cells.keepOnly(visible);
            const auto ready = [&](const std::string& cell) { return resident(cell, next.viewport); };
            const auto& loading = sources.meshRequest.viewport;
            const auto& required = next.viewport.meshViewport;
            const auto nextNeeded = std::ranges::find_if_not(visible, ready);
            bool obsoletePage = false;
            if (nextNeeded != visible.end() && loading && required && isRasterCell(sources, *nextNeeded)) {
                const auto bounds = required->rasterRequired.value_or(required->required);
                obsoletePage = !chartMeshCovers(bounds, ChartMeshPage{loading->preferred}, bounds) ||
                    !sameRasterScale(loading->metresPerPixel, required->metresPerPixel);
            }
            // ENC preparation writes a full mesh independent of the requested page. If the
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

void BackgroundLoader::stageDesired(const NoaaViewport& viewport, const NoaaViewSelection& selection, bool reselect) {
    ++generation_;
    desiredCells_ = selection.visible;
    const auto predictions = std::span{selection.nearby}.first(std::min(decodedPrefetchCells, selection.nearby.size()));
    predictedCells_.assign(predictions.begin(), predictions.end());
    desiredReselected_ = reselect;
    if (stage([&](LoadUpdate& update) {
        update.desired = desiredCharts(generation_, viewport, selection, pinned_);
        update.progress.emplace();
        update.error.clear();
        update.finished = false;
        update.finishedViewportGeneration.reset();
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

void BackgroundLoader::load(WorkerPool& preparation, ChartSources sources, std::stop_token stop) {
    ChartLoader loader(preparation);
    ResidentChartCache resident(cacheBytes_);
    struct ResidentChart {
        std::string fingerprint;
        Bounds bounds;
        std::optional<ChartMeshPage> page;
        std::uint64_t portrayalRevision;
        std::string packageVersion;
        bool raster{};
        double rasterRequestScale{};
        double rasterSamplingFloor{};
    };
    std::unordered_map<std::string, ResidentChart> residentCharts;
    if (followViewport_) sources.meshRequest.residentLimit = cacheBytes_;
    const auto covers = [](const ResidentChart& chart, const NoaaViewport& view) {
        if (!view.meshViewport) return true;
        const auto& request = *view.meshViewport;
        const auto required = chart.raster ? request.rasterRequired.value_or(request.required) : request.required;
        return chartMeshCovers(chart.bounds, chart.page, required) &&
            (!chart.raster || sameRasterScale(chart.rasterRequestScale, request.metresPerPixel, chart.rasterSamplingFloor));
    };
    const auto current = [&](const std::string& cell, const NoaaViewport& view) {
        const auto found = residentCharts.find(cell);
        return found != residentCharts.end() &&
            (found->second.raster || found->second.portrayalRevision == sources.portrayalRevision) &&
            covers(found->second, view);
    };
    const auto pinnedOnScreen = [&](const std::string& cell, const NoaaViewport& view) {
        const auto found = residentCharts.find(cell);
        return found != residentCharts.end() && (!view.meshViewport ||
            overlapsWrapped(view.meshViewport->required, found->second.bounds, worldWidth));
    };
    sources.refreshStatus = [this](std::string key, RefreshStatus status) {
        publish([&](LoadUpdate& update) { update.refresh.insert_or_assign(std::move(key), std::move(status)); });
    };
    if (pinStartupCells_) {
        for (const auto& cell : sources.remoteCells) {
            if (std::ranges::find(pinned_, cell) == pinned_.end()) pinned_.push_back(cell);
            resident.pin(cell);
        }
        for (const auto& cell : sources.noaaCells) {
            try {
                const auto name = normalizeNoaaCell(cell);
                if (std::ranges::find(pinned_, name) == pinned_.end()) pinned_.push_back(name);
                resident.pin(name);
            } catch (const std::exception&) {
                // The initial batch reports invalid cell IDs alongside other source errors.
            }
        }
    }
    std::uint64_t memoryGeneration{};
    std::unordered_set<std::string> resourceLimited;
    std::unordered_set<std::string> supersededPages;
    // Only the loading thread owns the cache. The mutex synchronizes it with
    // the latest desired generation and the UI's pending updates.
    const auto syncResidency = [&] {
        if (memoryGeneration == generation_) return;
        if (desiredReselected_) resident.reselect(desiredCells_, predictedCells_);
        else resident.show(desiredCells_, predictedCells_);
        memoryGeneration = generation_;
        resourceLimited.clear();
    };
    const auto retire = [&](LoadUpdate& update, const std::string& cell) {
        residentCharts.erase(cell);
        std::erase_if(update.charts, [&](const auto& entry) { return entry.id() == cell; });
        if (std::ranges::find(update.retiredCells, cell) == update.retiredCells.end()) {
            update.retiredCells.push_back(cell);
        }
    };
    const auto evictOptional = [&](bool stalePages = false) {
        const std::lock_guard lock(mutex_);
        syncResidency();
        auto retired = resident.evictOffscreen(displayedCharts_);
        if (stalePages && viewport_ && viewport_->viewport.meshViewport) {
            // Once replacement fails admission, even a displayed fallback
            // must release its reservations before the sole retry.
            for (const auto& cell : resourceLimited) {
                const auto found = residentCharts.find(cell);
                if (found != residentCharts.end() && !covers(found->second, viewport_->viewport) &&
                    resident.retire(cell)) retired.push_back(cell);
            }
        }
        if (retired.empty()) return false;
        if (sources.resources) sources.resources->recordEvictions(retired.size());
        if (stage([&](LoadUpdate& update) {
            for (const auto& cell : retired) retire(update, cell);
        })) wake();
        return true;
    };
    sources.resourceLimited = [&](std::string_view cell, std::string_view reason) {
        const std::lock_guard lock(mutex_);
        syncResidency();
        const std::string id(cell);
        if ((viewport_ ? current(id, viewport_->viewport) : resident.contains(id)) ||
            !resourceLimited.insert(id).second) return;
        if (stage([&](LoadUpdate& update) {
            update.resourceLimitedCells.emplace_back(id, generation_);
            update.resourceLimits.insert_or_assign(id, reason);
        })) wake();
    };
    const auto admit = [&](Chart chart, std::stop_token token) {
        std::unique_lock lock(mutex_);
        if (!changed_.wait(lock, token, [&] { return !updates_ || updates_->charts.size() < pendingChartLimit; }) ||
            token.stop_requested()) return;
        if (followViewport_ && !chart.rasterPage && chart.portrayalRevision != sources.portrayalRevision) return;
        syncResidency();
        const auto id = chart.id();
        if (chart.meshPage && viewport_ && viewport_->viewport.meshViewport) {
            const auto& request = *viewport_->viewport.meshViewport;
            const auto required = chart.rasterPage ? request.rasterRequired.value_or(request.required) : request.required;
            if (!chartMeshCovers(chart.bounds, chart.meshPage, required) ||
                (chart.rasterPage && !sameRasterScale(chart.rasterPage->requestedMetresPerPixel, request.metresPerPixel,
                                                      chart.rasterPage->minimumProjectedMetresPerPixel))) {
                // A newer view needs a different page extent or raster level.
                supersededPages.insert(id);
                return;
            }
        }
        const auto rasterScale = chart.rasterPage ? chart.rasterPage->requestedMetresPerPixel : 0.0;
        const auto samplingFloor = chart.rasterPage ? chart.rasterPage->minimumProjectedMetresPerPixel : 0.0;
        const auto& fingerprint = chart.generation ? chart.generation->version().fingerprint : chart.encSource.fingerprint;
        const auto prior = residentCharts.find(id);
        if (followViewport_ && prior != residentCharts.end() && prior->second.fingerprint == fingerprint &&
            prior->second.portrayalRevision == chart.portrayalRevision &&
            (!prior->second.page || prior->second.page == chart.meshPage) && prior->second.rasterRequestScale == rasterScale &&
            prior->second.packageVersion == chart.sourcePackageVersion) {
            return;
        }
        const bool replacing = resident.contains(id);
        resident.add(id, residentBytes(chart));
        const auto retired = followViewport_ ? resident.evict() : std::vector<std::string>{};
        if (sources.resources) sources.resources->recordEvictions(retired.size());
        const bool notify = stage([&](LoadUpdate& update) {
            for (const auto& cell : retired) {
                if (cell != id || replacing) retire(update, cell);
                if (generation_ == 0 || std::ranges::find(desiredCells_, cell) != desiredCells_.end()) {
                    if (resourceLimited.insert(cell).second) {
                        update.resourceLimitedCells.emplace_back(cell, generation_);
                        update.resourceLimits.insert_or_assign(cell, "Decoded chart residency budget exceeded");
                    }
                }
            }
            if (resident.contains(id)) {
                if (replacing) {
                    std::erase_if(update.charts, [&](const auto& entry) { return entry.id() == id; });
                    update.retiredCells.push_back(id);
                }
                residentCharts[id] = {fingerprint, chart.bounds, chart.meshPage, chart.portrayalRevision,
                                      chart.sourcePackageVersion, bool(chart.rasterPage), rasterScale, samplingFloor};
                resourceLimited.erase(id);
                update.resourceLimits.erase(id);
                std::erase_if(update.resourceLimitedCells, [&](const auto& entry) { return entry.first == id; });
                update.charts.push_back(std::move(chart));
            }
            if (followViewport_) update.memory = ChartMemoryStatus{resident.bytes(), resident.budget(), resourceLimited.size()};
        });
        lock.unlock();
        if (notify) wake();
    };
    const auto loadBatch = [&](std::stop_token token, CellCancellation* cells = nullptr) {
        try {
            auto batch = sources;
            // Repage an installed chart immediately. Optional updates can run once the view has coverage.
            if (cells) batch.refreshCachedCells = false;
            loader.stream(batch, [&](Chart chart) { admit(std::move(chart), token); },
                [&](LoadProgress progress) {
                    publish([&](LoadUpdate& update) {
                        if (viewportPending_ || token.stop_requested()) return;
                        update.progress.emplace(std::move(progress));
                        update.finished = false;
                    });
                }, token, cells);
        } catch (const ResourcePressure& pressure) {
            for (const auto& cell : sources.noaaCells) sources.resourceLimited(cell, pressure.what());
            for (const auto& cell : sources.remoteCells) sources.resourceLimited(cell, pressure.what());
            for (const auto* cell : sources.localCells) sources.resourceLimited(cell->id(), pressure.what());
            throw;
        }
    };
    auto nextTrim = Clock::time_point::min();
    bool trimPending = false;
    const auto trimCache = [&](std::stop_token token) {
        if (!sources.resources) return;
        try {
            const auto disk = trimChartCacheToBudget(sources.cacheDirectory,
                sources.resources->snapshot().budget.diskBytes, token);
            sources.resources->recordEvictions(disk.removed.entries);
            if (!token.stop_requested()) {
                sources.resources->observeDiskCache(disk.retainedBytes);
                publish([&](LoadUpdate& update) { update.diskCacheOverBudget = disk.overBudget; });
                trimPending = false;
            }
        } catch (const std::exception& failure) {
            if (!token.stop_requested()) std::osyncstream(std::cerr) << "Chart cache quota: " << failure.what() << '\n';
        }
        nextTrim = Clock::now() + (token.stop_requested() ? quotaRetryDelay : quotaInterval);
    };
    const auto finish = [&](std::string error, const ViewRequest* completedViewport = nullptr) {
        trimPending = true;
        publish([&](LoadUpdate& update) {
            syncResidency();
            if (followViewport_) update.memory = ChartMemoryStatus{resident.bytes(), resident.budget(), resourceLimited.size()};
            update.progress.reset();
            update.error = std::move(error);
            update.finished = true;
            if (completedViewport && !viewportPending_ && viewport_ == *completedViewport) {
                update.finishedViewportGeneration = generation_;
            }
        });
    };

    std::string initialError;
    ChartInventory inventory;
    const auto startupToken = viewportStop_.get_token();
    const bool requestedNoaa = sources.enableNoaa &&
        (sources.localInputs.empty() || !sources.noaaCells.empty() || sources.area.has_value());
    std::map<ChartProvider, Clock::time_point> providerPoll;
    const auto refreshProviders = [&](std::vector<ChartProvider> providers, std::stop_token token) {
        const auto now = Clock::now();
        std::erase_if(providers, [&](auto provider) {
            const auto checked = providerPoll.find(provider);
            return checked != providerPoll.end() && (sources.offline || now < checked->second);
        });
        if (providers.empty()) return;
        auto catalogues = loadProviderCatalogues(sources, providers, token);
        if (token.stop_requested()) return;
        sources.providerCatalogue = std::move(catalogues);
        for (const auto provider : providers) providerPoll[provider] = now + std::chrono::minutes(1);
    };
    try {
        if (followViewport_ && !sources.localInputs.empty()) {
            publish([](LoadUpdate& update) { update.progress = LoadProgress{0, 0, "Finding local ENC cells"}; });
            inventory = discoverLocalChartInventory(sources.localInputs, sources.cacheDirectory, stop,
                                                    sources.resources.get());
            sources.localInputs.clear();
            if (const auto home = inventory.projectedBounds(); home.valid()) {
                publish([&](LoadUpdate& update) { update.inventoryBounds = home; });
            }
            if (!inventory.errors.empty()) {
                initialError = std::to_string(inventory.errors.size()) + " local ENC source(s) could not be indexed.";
                for (const auto& error : inventory.errors) initialError += "\n" + error;
            }
        }
        const auto token = followViewport_ ? startupToken : stop;
        const std::stop_callback cancel(stop, [source = viewportStop_]() mutable { source.request_stop(); });
        refreshProviders(requestedProviderCatalogues(sources), token);
        loadBatch(token);
    } catch (const std::exception& failure) {
        if (!startupToken.stop_requested()) {
            if (!initialError.empty()) initialError += '\n';
            initialError += failure.what();
        }
    }
    if (stop.stop_requested()) return;
    {
        const std::lock_guard lock(mutex_);
        activity_ = Activity::idle;
        selectingViewport_ = false;
        // An explicit cell that did not load is reported now; later views
        // neither wait for it nor retry it.
        if (!startupToken.stop_requested()) {
            std::erase_if(pinned_, [&](const std::string& cell) {
                return !resident.contains(cell) && !resourceLimited.contains(cell);
            });
        }
    }
    bool awaitingInventory = inventory.cells.empty() && !inventory.deferred.empty() &&
        !(requestedNoaa && noaaCatalogueForView(sources, false)) && initialError.empty();
    if (!awaitingInventory) {
        if (!followViewport_ && !warmCachedMeshes_) trimCache(stop);
        finish(std::move(initialError));
    }
    if (!followViewport_ && !warmCachedMeshes_) return;

    sources.area.reset();
    sources.localInputs.clear();
    sources.refresh = false;
    std::unordered_map<std::string, const ChartInventoryCell*> localById;
    const auto indexLocal = [&] {
        sources.localCells.clear();
        localById.clear();
        for (const auto& cell : inventory.cells) localById.emplace(cell.id(), &cell);
    };
    indexLocal();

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
    };
    std::deque<CachedMeshJob> cachedMeshJobs;
    std::unordered_map<std::string, CachedMeshSource> preparedMeshSources;
    std::shared_ptr<const ProviderCatalogue> cachedMeshCatalogue;
    auto nextMeshScan = Clock::time_point::min();
    std::optional<CachedMeshResult> cachedMeshResult;
    // Use a separate compiler snapshot because the viewport loader can switch
    // portrayal profiles while the cache job finishes writing an older one.
    ChartLoader cacheLoader(preparation);
    std::jthread cachedMeshWorker;
    const auto scanCachedMeshes = [&](std::stop_token token) {
        auto found = discoverCachedEncSources(sources.cacheDirectory, true, activeChartProviders,
                                              sources.providerCatalogue, token, sources.resources.get());
        if (token.stop_requested()) return;
        std::deque<CachedMeshJob> jobs;
        const auto add = [&](std::string id, const std::filesystem::path& path) {
            if (auto source = cachedMeshSource(path)) {
                const auto prior = preparedMeshSources.find(id);
                if (prior == preparedMeshSources.end() || prior->second != *source) {
                    jobs.push_back({std::move(id), std::move(*source)});
                }
            }
        };
        for (const auto& cell : inventory.cells) {
            if (token.stop_requested()) return;
            add(cell.id(), cell.source);
        }
        for (const auto& [id, path] : found.archives) {
            if (token.stop_requested()) return;
            if (!localById.contains(id) && !localById.contains("file:" + id)) add(id, path);
        }
        std::erase_if(preparedMeshSources, [&](const auto& entry) {
            return !localById.contains(entry.first) && !found.archives.contains(entry.first);
        });
        cachedMeshJobs = std::move(jobs);
        cachedMeshCatalogue = std::move(found.providerCatalogue);
        nextMeshScan = Clock::now() + cachedMeshRescanDelay;
    };
    const auto recordCachedMesh = [&](CachedMeshResult result) {
        if (result.revision != sources.portrayalRevision) return;
        if (!result.failure) {
            if (result.finished) preparedMeshSources.insert_or_assign(result.job.cell, std::move(result.job.source));
            else cachedMeshJobs.push_front(std::move(result.job));
            return;
        }
        try {
            std::rethrow_exception(result.failure);
        } catch (const ResourcePressure&) {
            // Admission may succeed on the next sweep.
        } catch (const std::exception& error) {
            std::osyncstream(std::cerr) << "Cached ENC " << result.job.cell << ": " << error.what() << '\n';
        }
        if (!result.finished) {
            cachedMeshJobs.clear();
            nextMeshScan = Clock::now() + cachedMeshRescanDelay;
        }
    };
    const auto prepareCachedMesh = [&](std::stop_token token) {
        std::unique_lock guard(mutex_);
        if (viewportPending_ || token.stop_requested()) return;
        auto job = std::move(cachedMeshJobs.front());
        cachedMeshJobs.pop_front();
        std::optional<ChartInventoryCell> local;
        if (const auto found = localById.find(job.cell); found != localById.end()) local = *found->second;
        auto cached = sources;
        cached.providerCatalogue = cachedMeshCatalogue;
        cached.refreshStatus = {};
        cached.resourceLimited = {};
        auto prepare = [cached = std::move(cached), job = std::move(job), local = std::move(local)]
            (ChartLoader& warmer, std::stop_token workStop) mutable {
            CachedMeshResult result{std::move(job), cached.portrayalRevision};
            const auto done = [&](const std::string&, std::exception_ptr failure) {
                result.failure = std::move(failure);
                result.finished = true;
            };
            try {
                if (local) {
                    const std::array<const ChartInventoryCell*, 1> input{&*local};
                    warmer.warmCached(cached, input, {}, done, workStop);
                } else {
                    warmer.warmCached(cached, {}, std::span(&result.job.cell, 1), done, workStop);
                }
            } catch (const std::exception&) {
                if (!workStop.stop_requested()) result.failure = std::current_exception();
            }
            return result;
        };
        if (preparation.size() <= 1) {
            guard.unlock();
            recordCachedMesh(prepare(loader, token));
            return;
        }
        // The pool reserves a worker for visible charts. A running disk-only
        // build can commit once while the next viewport loads on that lane.
        cacheLoader.reusePortrayal(loader);
        cachedMeshWorker = std::jthread([&, prepare = std::move(prepare)](std::stop_token done) mutable {
            std::stop_source cancellation;
            const auto cancel = [&] { cancellation.request_stop(); };
            const std::stop_callback shutdown(stop, cancel);
            const std::stop_callback workerStop(done, cancel);
            auto result = prepare(cacheLoader, cancellation.get_token());
            const std::lock_guard lock(mutex_);
            cachedMeshResult = std::move(result);
            changed_.notify_all();
        });
        warmingCachedMesh_ = true;
    };

    const auto retryInventory = [&](std::stop_token token) {
        try {
            const auto result = retryLocalChartInventory(inventory, sources.cacheDirectory, token,
                                                         sources.resources.get());
            if (result == InventoryRetry::added) {
                indexLocal();
                nextMeshScan = Clock::time_point::min();
                if (const auto home = inventory.projectedBounds(); home.valid()) {
                    publish([&](LoadUpdate& update) { update.inventoryBounds = home; });
                }
                if (std::exchange(awaitingInventory, false)) finish({});
            } else if (result == InventoryRetry::failed) {
                awaitingInventory = false;
                finish("A local ENC source could not be indexed.\n" + inventory.errors.back());
            }
            return result;
        } catch (const std::exception& failure) {
            if (!token.stop_requested()) finish(failure.what());
            return InventoryRetry::deferred;
        }
    };
    const auto select = [&](const NoaaViewport& viewport, bool checkRefresh, std::stop_token token, NoaaMotion motion,
                            const std::vector<std::string>& unavailable) {
        const auto regional = chartProvidersForView(sources.providers, viewport);
        if (checkRefresh) refreshProviders(regional, token);
        if (token.stop_requested()) return NoaaViewSelection{};
        const bool includeNoaa = requestedNoaa && noaaCatalogueForView(sources, !regional.empty());
        const auto combined = withRemoteInventory(sources, inventory.cells, viewport);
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
    };
    std::unordered_map<std::string, Clock::time_point> retryAfter;
    std::unordered_set<std::string> warmed;
    std::deque<std::string> nearbyToWarm;
    bool preferCachedMeshes = true;
    std::optional<NoaaViewport> previousView;
    NoaaMotion motion;
    const auto unavailable = [&] {
        std::vector<std::string> cells;
        cells.reserve(retryAfter.size());
        for (const auto& entry : retryAfter) cells.push_back(entry.first);
        std::ranges::sort(cells);
        return cells;
    };
    const auto installedOnly = [&](const auto& id) {
        if (!sources.providerCatalogue) return false;
        const auto found = sources.providerCatalogue->find(id);
        return found != sources.providerCatalogue->end() && found->second.installedOnly();
    };
    const auto snapshotOnly = [&](const auto& id) {
        if (!sources.providerCatalogue) return false;
        const auto found = sources.providerCatalogue->find(id);
        return found != sources.providerCatalogue->end() && found->second.snapshotOnly;
    };
    const auto unknownRegionalCell = [&](const std::string& id) {
        return id.find(':') != std::string::npos &&
            (!sources.providerCatalogue || !sources.providerCatalogue->contains(id));
    };
    // The view's charts that still need loading.
    const auto missing = [&](const NoaaViewSelection& selection, const NoaaViewport& view) {
        std::vector<std::string> cells;
        for (const auto& cell : selection.visible) {
            if (!current(cell, view)) cells.push_back(cell);
        }
        for (const auto& cell : pinned_) {
            if (pinnedOnScreen(cell, view) && !current(cell, view) && !retryAfter.contains(cell) &&
                std::ranges::find(cells, cell) == cells.end()) cells.push_back(cell);
        }
        return cells;
    };
    const auto dueForRefresh = [&](const std::string& cell) {
        if (sources.offline || localById.contains(cell) || installedOnly(cell) || snapshotOnly(cell)) return false;
        const auto status = readRefreshStatus(remoteChartArchive(sources, cell));
        const auto now = refreshNow();
        if (status.due(sources.cellRefresh, now)) return true;
        if (!sources.providerCatalogue) return false;
        const auto provider = sources.providerCatalogue->find(cell);
        return provider != sources.providerCatalogue->end() &&
            provider->second.packageVersion != residentCharts.at(cell).packageVersion &&
            (status.failure.empty() || now - status.lastAttempt >= sources.cellRefresh.retryAfter);
    };
    const auto assign = [&](ChartSources& destination, const std::vector<std::string>& cells) {
        destination.noaaCells.clear();
        destination.remoteCells.clear();
        destination.localCells.clear();
        for (const auto& cell : cells) {
            if (const auto local = localById.find(cell); local != localById.end()) {
                destination.localCells.push_back(local->second);
            } else if (destination.providerCatalogue && destination.providerCatalogue->contains(cell)) {
                destination.remoteCells.push_back(cell);
            } else {
                destination.noaaCells.push_back(cell);
            }
        }
    };
    auto attemptedSafety = sources.portrayalRevision;
    std::unique_lock lock(mutex_);
    auto retryInventoryAt = Clock::now();
    while (!stop.stop_requested()) {
        if (cachedMeshResult) {
            // Completion is published once the worker has released its work.
            cachedMeshWorker.join();
            warmingCachedMesh_ = false;
            recordCachedMesh(std::move(*cachedMeshResult));
            cachedMeshResult.reset();
            wake();
        }
        if (viewport_ && attemptedSafety != safety_.revision) {
            // Freeze one finite work set. Ordinary view requests continue to
            // coalesce while this set prepares, including during continuous pans.
            const auto view = viewport_->viewport;
            const auto requested = safety_;
            attemptedSafety = requested.revision;
            activity_ = Activity::visible;
            viewportStop_ = std::stop_source{};
            const std::stop_callback cancel(stop, [source = viewportStop_]() mutable { source.request_stop(); });
            const auto token = viewportStop_.get_token();
            lock.unlock();
            evictOptional();
            const auto room = resident.budget() - std::min(resident.budget(), resident.bytes());
            SafetyPreparation batch(requested, {sources.portrayalRevision, sources.portrayal}, room);
            const auto publishSafety = [&] {
                publish([&](LoadUpdate& update) {
                    if (!token.stop_requested()) update.safety = batch.status();
                });
            };
            publishSafety();
            std::optional<NoaaViewSelection> selected;
            std::string failure;
            try {
                selected = select(view, false, token, {}, {});
                auto desired = desiredCharts(0, view, *selected, pinned_);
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
                    assign(pending, desired.charts);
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
            if (!token.stop_requested() && safety_.revision == requested.revision) {
                if (batch.status().state == SafetyPreparationState::active) {
                    sources.portrayal = requested.portrayal;
                    sources.portrayalRevision = requested.revision;
                    retryAfter.clear();
                    warmed.clear();
                    nearbyToWarm.clear();
                    cachedMeshJobs.clear();
                    preparedMeshSources.clear();
                    nextMeshScan = Clock::time_point::min();
                    stageDesired(view, *selected);
                    syncResidency();
                    auto replacement = batch.release();
                    const auto notify = stage([&](LoadUpdate& update) {
                        // This update replaces every resident of the old portrayal
                        // before any draw call can see a replacement chart.
                        std::vector<std::string> oldVectorCharts;
                        for (const auto& [id, chart] : residentCharts) {
                            if (!chart.raster) oldVectorCharts.push_back(id);
                        }
                        for (const auto& id : oldVectorCharts) {
                            resident.retire(id);
                            retire(update, id);
                        }
                        for (auto& chart : replacement) {
                            const auto id = chart.id();
                            resident.add(id, residentBytes(chart));
                            residentCharts[id] = {chart.encSource.fingerprint, chart.bounds, chart.meshPage,
                                                  chart.portrayalRevision, chart.sourcePackageVersion};
                            update.charts.push_back(std::move(chart));
                        }
                        update.memory = ChartMemoryStatus{resident.bytes(), resident.budget(), 0};
                        update.safety = batch.status();
                    });
                    if (notify) wake();
                } else {
                    if (stage([&](LoadUpdate& update) { update.safety = batch.status(); })) wake();
                }
            }
            activity_ = Activity::idle;
            viewportPending_ = true;
            continue;
        }
        if (!viewportPending_) {
            const auto now = Clock::now();
            const auto inventoryAt = inventory.deferred.empty() ? Clock::time_point::max() : retryInventoryAt;
            auto meshAt = !warmCachedMeshes_ || warmingCachedMesh_ ? Clock::time_point::max() : cachedMeshJobs.empty()
                ? nextMeshScan : now;
            // A single worker cancels its optional mesh when the viewport moves.
            // Only resume once the camera has settled long enough to make progress.
            if (preparation.size() == 1 && viewport_) {
                meshAt = std::max(meshAt, viewport_->requested + optionalPreparationSettle);
            }
            const auto nearbyAt = nearbyToWarm.empty() ? Clock::time_point::max() : now;
            const auto trimAt = sources.resources && trimPending ? nextTrim : Clock::time_point::max();
            const auto idleWorkAt = std::min({inventoryAt, meshAt, nearbyAt, trimAt});
            if (idleWorkAt == Clock::time_point::max()) {
                changed_.wait(lock, stop, [&] { return viewportPending_ || cachedMeshResult.has_value(); });
                continue;
            }
            if (changed_.wait_until(lock, stop, idleWorkAt, [&] { return viewportPending_ || cachedMeshResult.has_value(); }) ||
                stop.stop_requested()) continue;

            // Run a bounded amount of idle work before checking the viewport again.
            activity_ = Activity::background;
            viewportStop_ = std::stop_source{};
            const std::stop_callback cancel(stop, [source = viewportStop_]() mutable { source.request_stop(); });
            const auto token = viewportStop_.get_token();
            lock.unlock();
            auto retried = InventoryRetry::idle;
            const bool runMeshSweep = inventoryAt != idleWorkAt &&
                (nearbyToWarm.empty() || (preferCachedMeshes && meshAt <= now));
            if (inventoryAt == idleWorkAt) {
                retried = retryInventory(token);
                retryInventoryAt = Clock::now();
                if (retried == InventoryRetry::deferred) retryInventoryAt += inventoryRetryDelay;
            } else if (trimAt == idleWorkAt) {
                trimCache(token);
            } else if (runMeshSweep) {
                preferCachedMeshes = false;
                try {
                    if (cachedMeshJobs.empty()) scanCachedMeshes(token);
                    if (!cachedMeshJobs.empty() && !token.stop_requested()) prepareCachedMesh(token);
                } catch (const std::exception& failure) {
                    if (!token.stop_requested()) {
                        std::osyncstream(std::cerr) << "Cached ENC discovery: " << failure.what() << '\n';
                        nextMeshScan = Clock::now() + cachedMeshRescanDelay;
                    }
                }
            } else {
                preferCachedMeshes = true;
                // Give the local sweep a turn between small speculative download batches.
                std::vector<std::string> batch;
                const auto count = std::min<std::size_t>(nearbyToWarm.size(), std::max(1U, sources.downloadJobs));
                for (std::size_t index = 0; index < count; ++index) {
                    batch.push_back(std::move(nearbyToWarm.front()));
                    nearbyToWarm.pop_front();
                }
                try {
                    loader.warmRemote(sources, batch, [&](const auto& cell) { warmed.insert(cell); }, token);
                } catch (const std::exception& failure) {
                    if (!token.stop_requested()) std::osyncstream(std::cerr) << "ENC prefetch: " << failure.what() << '\n';
                }
            }
            lock.lock();
            activity_ = Activity::idle;
            if (retried == InventoryRetry::added && viewport_) viewportPending_ = true;
            if (cachedMeshJobs.empty() && nearbyToWarm.empty() && !viewportPending_) wake();
            continue;
        }
        const auto view = *viewport_;
        if (changed_.wait_until(lock, stop, view.requested + selectionSettle, [&] {
                return *viewport_ != view || safety_.revision != attemptedSafety;
            })) {
            continue;
        }
        if (stop.stop_requested()) return;
        // Catalogue selection may refresh over the network. Use the same
        // cancellable token as the batch so a safety request can interrupt it.
        activity_ = Activity::visible;
        nearbyToWarm.clear();
        preferCachedMeshes = true;
        selectingViewport_ = true;
        viewportStop_ = std::stop_source{};
        const std::stop_callback cancel(stop, [source = viewportStop_]() mutable { source.request_stop(); });
        const auto token = viewportStop_.get_token();
        lock.unlock();

        // Track the direction of travel and zoom to rank prefetch candidates.
        if (previousView && previousView->center && view.viewport.center) {
            const auto [longitude, latitude] = *view.viewport.center;
            const double east = std::remainder(longitude - previousView->center->first, 360.0) *
                                std::cos(latitude * 0.017453292519943295);
            const double north = latitude - previousView->center->second;
            const double span = view.viewport.area.north - view.viewport.area.south;
            const double previousSpan = previousView->area.north - previousView->area.south;
            if (std::hypot(east, north) > 4 * span) {
                motion = {}; // A jump, not a pan.
            } else {
                motion.east = 0.6 * east + 0.4 * motion.east;
                motion.north = 0.6 * north + 0.4 * motion.north;
            }
            motion.zoom = span < previousSpan * 0.9 ? 1 : span > previousSpan * 1.1 ? -1 : 0;
        }

        std::string error;
        std::optional<NoaaViewSelection> selection;
        std::vector<std::string> needed;
        {
            const auto now = Clock::now();
            std::erase_if(retryAfter, [&](const auto& entry) { return entry.second <= now; });
        }
        try {
            // Cells that failed recently are left out, so other charts cover their area.
            selection = select(view.viewport, true, token, motion, unavailable());
            needed = missing(*selection, view.viewport);
        } catch (const std::exception& failure) {
            if (stop.stop_requested()) return;
            error = failure.what();
        }
        assign(sources, needed);
        sources.meshRequest.viewport = view.viewport.meshViewport;
        // A mixed view can show its cached coverage without the extra pause
        // reserved for views where every cell needs a transfer.
        const bool waitForNetwork = !sources.offline && !needed.empty() && std::ranges::all_of(needed, [&](const auto& cell) {
            if (localById.contains(cell) || installedOnly(cell)) return false;
            std::error_code ignored;
            const auto archive = remoteChartArchive(sources, cell);
            return !std::filesystem::is_regular_file(archive, ignored);
        });

        lock.lock();
        selectingViewport_ = false;
        // A request that arrived during selection replaces this one.
        if (*viewport_ != view || safety_.revision != attemptedSafety || token.stop_requested()) continue;
        // Activation follows the selection now, even if nothing has to load:
        // ready charts appear or hide without waiting for downloads.
        if (selection) stageDesired(view.viewport, *selection);
        if (waitForNetwork && changed_.wait_until(lock, stop, view.requested + networkSettle, [&] {
                return *viewport_ != view || safety_.revision != attemptedSafety;
            })) {
            continue;
        }
        if (stop.stop_requested()) return;
        viewportPending_ = false;
        loadingViewport_ = view.viewport;
        syncResidency();
        lock.unlock();
        previousView = view.viewport;
        if (!needed.empty() && sources.resources && sources.resources->snapshot().pressured()) {
            const auto before = sources.resources->snapshot().releaseSequence;
            if (evictOptional()) static_cast<void>(sources.resources->waitForRelease(before, token, networkSettle));
        }
        bool retriedResources = false;
        for (int round = 0;; ++round) {
            supersededPages.clear();
            CellCancellation cancelled(needed, sources.providerCatalogue);
            if (selection && !needed.empty()) {
                const auto skipped = unavailable();
                const std::jthread monitor([&](std::stop_token done) {
                    watch(done, sources, cancelled, skipped, inventory.cells, requestedNoaa,
                          needed, pinnedOnScreen, current);
                });
                try {
                    loadBatch(token, &cancelled);
                } catch (const std::exception& failure) {
                    error = failure.what();
                }
            }
            if (token.stop_requested()) break;
            if (sources.resources && !retriedResources && !resourceLimited.empty()) {
                const auto before = sources.resources->snapshot().releaseSequence;
                if (evictOptional(true)) {
                    static_cast<void>(sources.resources->waitForRelease(before, token, networkSettle));
                    std::erase_if(needed, [&](const auto& cell) {
                        return current(cell, view.viewport) || cancelled.cancelled(cell);
                    });
                    if (!needed.empty() && !token.stop_requested()) {
                        retriedResources = true;
                        error.clear();
                        assign(sources, needed);
                        continue;
                    }
                }
            }
            // Defer repeat failures while the user is moving around the same area.
            const auto retry = Clock::now() + std::chrono::seconds(5);
            std::vector<std::string> failed;
            for (const auto& cell : needed) {
                if (!current(cell, view.viewport) && !cancelled.cancelled(cell) && !resourceLimited.contains(cell) &&
                    !supersededPages.contains(cell)) {
                    retryAfter.insert_or_assign(cell, retry);
                    failed.push_back(cell);
                }
            }
            if (failed.empty()) break;
            bool pending{};
            {
                const std::lock_guard guard(mutex_);
                if (stage([&](LoadUpdate& update) {
                    for (const auto& cell : failed) update.failedCells.emplace_back(cell, generation_);
                })) {
                    wake();
                }
                pending = viewportPending_;
            }
            // A new view, or enough attempts: what remains uncovered is reported.
            if (pending || round == maxReselections) break;
            try {
                selection = select(view.viewport, false, token, motion, unavailable());
            } catch (const std::exception& failure) {
                if (!token.stop_requested()) error = failure.what();
                break;
            }
            needed = missing(*selection, view.viewport);
            assign(sources, needed);
            {
                const std::lock_guard guard(mutex_);
                stageDesired(view.viewport, *selection, true);
                syncResidency();
            }
            if (needed.empty()) break;
        }
        if (!token.stop_requested()) {
            std::vector<std::string> nearby;
            std::vector<std::string> maintenance;
            if (selection) nearby = std::move(selection->nearby);
            const auto canPrefetch = [&] {
                return resourceLimited.empty() && (!sources.resources || !sources.resources->snapshot().pressured());
            };
            if (canPrefetch()) {
                if (selection) {
                    for (const auto& cell : selection->visible) {
                        if (current(cell, view.viewport) && dueForRefresh(cell)) maintenance.push_back(cell);
                    }
                }
                for (const auto& cell : pinned_) {
                    if (!resident.contains(cell) && !retryAfter.contains(cell)) {
                        maintenance.push_back(cell);
                    }
                }
            }
            if (!canPrefetch()) nearby.clear();
            // Before finish() wakes the main loop, so relief sees that only prefetch remains.
            lock.lock();
            loadingViewport_.reset();
            if (viewportPending_) {
                lock.unlock();
                finish(std::move(error));
                lock.lock();
                continue;
            }
            activity_ = nearby.empty() && maintenance.empty() ? Activity::idle : Activity::background;
            lock.unlock();
            finish(std::move(error), &view);
            if (!nearby.empty() || !maintenance.empty()) {
                if (preparation.size() == 1 && !maintenance.empty()) {
                    // Retrying a pinned offscreen cell shares the visible preparation worker.
                    lock.lock();
                    if (changed_.wait_until(lock, token, view.requested + optionalPreparationSettle,
                            [&] { return viewportPending_; }) || token.stop_requested()) {
                        activity_ = Activity::idle;
                        continue;
                    }
                    lock.unlock();
                }
                try {
                    if (std::ranges::any_of(maintenance, unknownRegionalCell)) {
                        auto pending = sources;
                        pending.remoteCells.clear();
                        std::ranges::copy_if(maintenance, std::back_inserter(pending.remoteCells), unknownRegionalCell);
                        refreshProviders(requestedProviderCatalogues(pending), token);
                        std::erase_if(maintenance, unknownRegionalCell);
                    }
                    loader.prefetchRemote(sources, maintenance, [&](Chart chart) {
                        admit(std::move(chart), token);
                    }, token);
                    // Offscreen predictions are warmed on disk in bounded
                    // batches so they cannot evict pages the skipper revisits.
                    std::erase_if(nearby, [&](const auto& cell) {
                        return localById.contains(cell) || resident.contains(cell) || warmed.contains(cell) || snapshotOnly(cell);
                    });
                    if (canPrefetch()) {
                        nearbyToWarm.assign(std::make_move_iterator(nearby.begin()), std::make_move_iterator(nearby.end()));
                    }
                } catch (const std::exception& failure) {
                    if (!token.stop_requested()) {
                        std::osyncstream(std::cerr) << "ENC prefetch: " << failure.what() << '\n';
                    }
                }
            }
        }
        lock.lock();
        loadingViewport_.reset();
        activity_ = Activity::idle;
        if (!viewportPending_) wake();
    }
}

} // namespace chart
