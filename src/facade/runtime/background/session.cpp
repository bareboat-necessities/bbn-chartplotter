/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "facade/runtime/background/detail.hpp"

namespace chart {

void BackgroundLoader::Session::loadBatch(std::stop_token token, CellCancellation* cells ,
               const std::function<void()>& afterAdmission) {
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
            // Reuse verified geography and raster tiles. Online OSEA
            // refinement may retry a missing depth companion.
            batch.meshRequest.rasterPass = RasterPass::display;
            batch.meshRequest.oseaPass = OseaPass::refine;
            batch.offline = batch.offline || std::ranges::none_of(refine, isCommunityChart);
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

void BackgroundLoader::Session::markFinished(LoadUpdate& update, std::string error) {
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

bool BackgroundLoader::Session::startup() {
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

auto BackgroundLoader::Session::retryInventory(std::stop_token token, CachedMeshSweep& sweep) -> InventoryRetry {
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

std::vector<std::string> BackgroundLoader::Session::unavailable() const {
    std::vector<std::string> cells;
    cells.reserve(retryAfter.size());
    for (const auto& entry : retryAfter) cells.push_back(entry.first);
    std::ranges::sort(cells);
    return cells;
}

bool BackgroundLoader::Session::dueForRefresh(const std::string& cell) const {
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
    if (provider == sources.providerCatalogue->end()) return false;
    const auto& resident = residency.residentCharts.at(cell).packageVersion;
    return resident != provider->second.version() && resident != provider->second.completeVersion() &&
        (status.failure.empty() || now - status.lastAttempt >= sources.cellRefresh.retryAfter);
}

void BackgroundLoader::Session::run() {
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

void BackgroundLoader::load(WorkerPool& preparation, ChartSources sources, std::stop_token stop) {
    Session(*this, preparation, sources, stop).run();
}

} // namespace chart
