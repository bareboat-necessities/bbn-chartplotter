/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/pack_context.hpp"
#include "relief/loading/detail.hpp"

namespace chart {

ReliefLoader::Impl::Impl(WorkerPool& preparation, fs::path cache, bool offline, bool viewportOnly, unsigned prefetchNm,
     std::function<void()> wake, ReliefRasterSource rasters, std::shared_ptr<ResourceManager> resources,
     bool cacheOnly )
    : preparation_(preparation), resources_(std::move(resources)), cache_(std::move(cache)), offline_(offline),
      viewportOnly_(viewportOnly), cacheOnly_(cacheOnly), prefetchNm_(viewportOnly ? 0 : prefetchNm),
      wake_(std::move(wake)), download_(std::move(rasters.download)), rasterRetry_(rasters.retry),
      enabledSources_(rasters.providers), avoidDuplicateGlobal_(rasters.providers == defaultReliefProviders()),
      prewarmHeightfields_(rasters.prewarmHeightfields) {
    readsSources_ = cacheOnly_ ? enabledSources_ : readableReliefProviders(enabledSources_);
    if (prewarmHeightfields_ || !viewportOnly_) {
        world_ = std::make_shared<WorldTerrainSource>(cache_, fs::path{}, resources_);
        store_ = std::make_shared<RegionalTerrainStore>(cache_, resources_);
        prewarmInventory_ = std::make_unique<RegionalTerrainInventory>(cache_, readsSources_);
    }
    if (!viewportOnly_) {
        background_ = std::jthread([this, mounts=currentPacks()](std::stop_token stop) { PackScope packScope(mounts); prepareBackground(stop); });
    }
    for (std::size_t index = 0; index < sources.size(); ++index) {
        if (readsSources_[index]) downloaders_[index] = std::jthread([this, mounts=currentPacks(), index](std::stop_token stop) { PackScope packScope(mounts); load(index, stop); });
    }
}

void ReliefLoader::Impl::setCharts(std::span<const std::shared_ptr<const Chart>> charts) {
    if (std::ranges::equal(chartOwners_, charts)) return;
    const std::lock_guard lock(mutex_);
    cancelCoverageProof();
    chartOwners_.assign(charts.begin(), charts.end());
    coverageCharts_.clear();
    coverageCharts_.reserve(charts.size());
    for (const auto& chart : chartOwners_) {
        if (!chart || chart->rasterPage) continue;
        ChartTiles coverage{chart.get(), {}};
        for (const auto& tile : chart->tiles) {
            if (tile.layer == ChartLayer::coverage && tile.bounds.valid() && !tile.vertices.empty()) {
                coverage.tiles.push_back(&tile);
            }
        }
        if (!coverage.tiles.empty()) coverageCharts_.push_back(std::move(coverage));
    }
    ++chartRevision_;
}

bool ReliefLoader::Impl::request(View view, Point size, Activity charts, bool enabled,
             std::optional<std::span<const ReliefTile>> exactTiles ) {
    const ViewRequest request{view, size, charts, enabled, chartRevision_};
    {
        const std::lock_guard lock(mutex_);
        if (cancelled_ || (!exactTiles && lastRequest_ == request)) return false;
    }
    const terrain_trace::Scope trace("regional_acquisition_selection");
    auto selection = exactTiles ? ReliefSelection{{exactTiles->begin(), exactTiles->end()}, {}} :
        enabled ? selectReliefTiles(view, size, prefetchNm_) : ReliefSelection{};
    auto ids = selection.visible;
    ids.insert(ids.end(), selection.nearby.begin(), selection.nearby.end());
    std::ranges::sort(selection.visible);

    std::vector<ReliefCoverageTile> coverage;
    if (!ids.empty() && !coverageCharts_.empty() && !reliefIsPlanar(view.relief.mode) &&
        protectsNauticalCoverage(view)) {
        const ViewFootprint footprint(view, size, chartSymbolMarginPixels);
        std::vector<const ChartTiles*> active;
        active.reserve(coverageCharts_.size());
        for (const auto& chart : coverageCharts_) active.push_back(&chart);
        forEachVisibleTile(active, footprint, [&](std::size_t, const chart::Tile& tile, double shift) {
            coverage.push_back({&tile, shift});
        });
    }

    const std::lock_guard lock(mutex_);
    if (cancelled_) return false;
    const bool visibleChanged = visible_ != selection.visible;
    const bool chartSourcesChanged = !lastRequest_ || request.chartRevision != lastRequest_->chartRevision ||
        visibleCoverage_ != coverage;
    charts_ = charts;
    shown_ = enabled && usesRelief(view);
    if (ids != ids_ || visibleChanged) {
        std::map<ReliefTile, std::shared_ptr<Tile>> next;
        std::vector<std::shared_ptr<Tile>> ordered;
        ordered.reserve(ids.size());
        for (const auto id : ids) {
            const auto found = tiles_.find(id);
            auto tile = found == tiles_.end() ? std::make_shared<Tile>(id, readsSources_) : found->second;
            const bool onScreen = std::ranges::binary_search(selection.visible, id);
            if (viewportOnly_ && !onScreen && tile->visible) stopTransfers(*tile);
            deferred_.erase(id);
            tile->deferred = false;
            if (onScreen && !tile->visible && !cacheOnly_) {
                for (std::size_t index = 0; index < tile->parts.size(); ++index) {
                    auto& part = tile->parts[index];
                    if (readsSources_[index] && part.phase == Phase::done &&
                        (part.cachedNoCoverage || (offline_ && part.rasters.empty()))) part.phase = Phase::unchecked;
                }
            }
            tile->visible = onScreen;
            if (next.emplace(id, tile).second) ordered.push_back(std::move(tile));
        }
        // Keep running provider requests alive. Store only a tile id for
        // queued work outside the new viewport, then drain it in small groups.
        for (const auto& old : ordered_) {
            if (next.contains(old->id)) continue;
            if (viewportOnly_) {
                stopDownloads(*old);
            } else if (!finished(*old)) {
                if (std::ranges::any_of(old->parts, [](const Part& part) {
                    return part.phase == Phase::checking || part.phase == Phase::loading;
                })) {
                    old->visible = old->charted = false;
                    old->deferred = true;
                    next.emplace(old->id, old);
                    ordered.push_back(old);
                } else {
                    deferred_.insert(old->id);
                }
            }
        }
        ids_ = std::move(ids);
        visible_ = std::move(selection.visible);
        tiles_ = std::move(next);
        ordered_ = std::move(ordered);
        terrainInputsDirty_ = true;
    }
    if (chartSourcesChanged) {
        for (const auto& tile : ordered_) {
            if (std::exchange(tile->charted, false)) terrainInputsDirty_ = true;
        }
        visibleCoverage_ = std::move(coverage);
    }
    if (visibleChanged || chartSourcesChanged) requestCoverageProof(view.center.x);
    lastRequest_ = request;
    if (viewportOnly_) {
        for (const auto& tile : ordered_) {
            if (!mayProbe(*tile)) stopDownloads(*tile);
            else if (!mayTransfer(*tile)) stopTransfers(*tile);
        }
        prioritizeVisibleTransfers();
    }
    if (visibleChanged || chartSourcesChanged) normalized_ = 0;
    publish();
    return visibleChanged;
}

std::shared_ptr<const RegionalReliefCoverage> ReliefLoader::Impl::takeTerrainInputs() {
    const std::lock_guard lock(mutex_);
    applyCoverageProof();
    if (cancelled_ || !std::exchange(terrainInputsDirty_, false)) return {};
    auto coverage = std::make_shared<RegionalReliefCoverage>();
    coverage->reserve(ordered_.size());
    for (const auto& tile : ordered_) {
        if (tile->deferred) continue;
        auto entry = inputFor(*tile);
        if (entry.charted || !entry.rasters.empty()) coverage->push_back(std::move(entry));
    }
    if ((terrainInputs_ && *terrainInputs_ == *coverage) || (!terrainInputs_ && coverage->empty())) return {};
    terrainInputs_ = std::move(coverage);
    return terrainInputs_;
}

ReliefLoader::ReliefLoader(WorkerPool& preparation, fs::path cacheDirectory,
                           bool offline, bool viewportOnly, unsigned prefetchNm,
                           std::function<void()> wake, ReliefRasterSource rasters,
                           std::shared_ptr<ResourceManager> resources)
    : impl_(std::make_unique<Impl>(preparation, std::move(cacheDirectory), offline, viewportOnly, prefetchNm,
                                  std::move(wake), std::move(rasters), std::move(resources))) {}

ReliefLoader::~ReliefLoader() = default;

void ReliefLoader::setCharts(std::span<const std::shared_ptr<const Chart>> charts) { impl_->setCharts(charts); }

bool ReliefLoader::requestViewport(View view, Point logicalSize, Activity charts, bool enabled) {
    return impl_->request(view, logicalSize, charts, enabled);
}

std::optional<ReliefUpdate> ReliefLoader::take() { return impl_->take(); }

std::shared_ptr<const RegionalReliefCoverage> ReliefLoader::takeTerrainInputs() { return impl_->takeTerrainInputs(); }

void ReliefLoader::wait() { impl_->wait(); }

ReliefPreparationResult prepareCachedRelief(WorkerPool& preparation, const fs::path& cache,
    std::shared_ptr<ResourceManager> resources,
    const ReliefDownloadProgress& progress, std::stop_token stop, ReliefProviderSelection providers) {
    const auto cached = cachedReliefTiles(cache, providers, stop);
    const auto checkStop = [&] {
        if (stop.stop_requested()) throw std::runtime_error("Cached relief preparation canceled");
    };
    checkStop();
    if (cached.empty()) return {};
    const std::vector<ReliefTile> tiles(cached.begin(), cached.end());
    ReliefLoader::Impl loader(preparation, cache, true, true, 0, {},
        {.providers = providers, .prewarmHeightfields = true}, resources, true);
    const std::stop_callback cancel(stop, [&loader] { loader.cancel(); });
    const auto batchSize = std::min(std::max<std::size_t>(terrainPrepareBatchSize, preparation.size()), maxVisible);
    ReliefPreparationResult outcome{.total = tiles.size()};
    for (std::size_t first = 0; first < tiles.size(); first += batchSize) {
        loader.requestCachedTiles(std::span(tiles).subspan(first, std::min(batchSize, tiles.size() - first)));
        loader.wait();
        checkStop();
    }
    loader.flushInventory();
    for (std::size_t first = 0; first < tiles.size();) {
        const auto batch = std::span(tiles).subspan(first, std::min(batchSize, tiles.size() - first));
        checkStop();
        const auto results = loader.prepare(batch);
        for (std::size_t index = 0; index < batch.size(); ++index) {
            const auto& result = results[index];
            outcome.ready += result.normalized;
            outcome.reused += result.reused;
            outcome.built += result.normalized && !result.reused;
            outcome.skipped += result.skipped;
            outcome.failed += !result.normalized && !result.skipped;
            if (progress) progress(first + index + 1, tiles.size(), reliefTileLabel(batch[index]) + ' ' + result.status);
        }
        checkStop();
        first += batch.size();
    }
    return outcome;
}

} // namespace chart
