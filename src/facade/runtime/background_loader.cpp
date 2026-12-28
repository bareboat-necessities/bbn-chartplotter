/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/pack_roots.hpp"
#include "facade/runtime/background/detail.hpp"

namespace chart {

namespace background_detail {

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

} // namespace background_detail

namespace background_detail {

std::uint32_t registerWakeEvent() {
    const auto type = SDL_RegisterEvents(1);
    if (type == static_cast<Uint32>(-1)) {
        throw std::runtime_error("Could not register chart loader events");
    }
    return type;
}

} // namespace background_detail

BackgroundLoader::BackgroundLoader(WorkerPool& preparation, ChartSources sources, bool followViewport,
                                   bool pinStartupCells, unsigned cacheMiB, bool warmCachedMeshes, std::function<void()> notify)
    : notify_(std::move(notify)), wakeEvent_(notify_ ? 0 : registerWakeEvent()),
      followViewport_(followViewport),
      pinStartupCells_(pinStartupCells),
      warmCachedMeshes_(warmCachedMeshes),
      cacheBytes_(decodedChartBudget(cacheMiB)),
      resources_(sources.resources),
      viewportPackGeneration_(packGeneration()),
      safety_{sources.portrayalRevision, sources.portrayal},
      worker_([this, mounts=currentPacks(), &preparation, sources = std::move(sources)](std::stop_token stop) mutable { PackScope packScope(mounts);
          load(preparation, std::move(sources), stop);
      }) {}

bool BackgroundLoader::requestViewport(NoaaViewport viewport, std::optional<ChartProviderSelection> providers) {
    if (!followViewport_) return false;
    std::unique_lock lock(mutex_);
    if (viewport_) stabilizeViewportBand(viewport, viewport_->viewport);
    // Pack activation can supply the first cells under a stationary camera.
    // The provider inventory refreshes its catalogue on the next selection.
    const auto generation = packGeneration();
    const bool mountsChanged = std::exchange(viewportPackGeneration_, generation) != generation;
    if (!providers && !mountsChanged && viewport_ && viewport_->viewport == viewport) return false;
    meshStop_.request_stop();
    const bool tracking = !providers && !mountsChanged && !starting_ && viewport_ &&
        overlapsViewport(viewport_->viewport.area, viewport.area) &&
        std::ranges::any_of(desiredCells_, loader_detail::navigationVector);
    // A provider edit changes coverage even at a stationary camera. Interrupt
    // the old selection and let the worker apply the edit after its watcher joins.
    if (providers) pendingProviders_ = providers;
    // A distant jump cannot use the previous visible batch. For a nearby
    // pan or zoom, the watcher checks which cells and mesh pages still serve it.
    const bool quiltChanged = viewport_ && viewport_->viewport.quilt != viewport.quilt;
    if (providers || mountsChanged || quiltChanged || (activity_ == Activity::background && !watchingReadAhead_) || starting_ ||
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

Activity BackgroundLoader::activity() const {
    const std::lock_guard lock(mutex_);
    if (viewportPending_) return Activity::visible;
    return activity_ == Activity::idle && warmingCachedMesh_ ? Activity::background : activity_;
}

void BackgroundLoader::wake() {
    if (notify_) { notify_(); return; }
    SDL_Event event{};
    event.type = wakeEvent_;
    SDL_PushEvent(&event);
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
        mutex_.pending = true;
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

} // namespace chart
