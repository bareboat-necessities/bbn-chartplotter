/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/pack_roots.hpp"
#include "facade/runtime/background/detail.hpp"

namespace chart {

void BackgroundLoader::Session::loadVisible(const ViewRequest& view, std::stop_token token, std::optional<NoaaViewSelection>& selection,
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
                owner.mutex_.pending = true;
            }
            pending = owner.viewportPending_;
        }
        // A new view, or enough attempts: what remains uncovered is reported.
        if (pending || round == maxReselections) break;
        try {
            auto replacement = providers.select(view.viewport, false, token, motion, unavailable());
            // Reselection may overtake the UI's first frame of the
            // preview. Keep the fallback eligible for this same camera.
            // A preview that now fills a gap is retried like any other chart.
            if (selection && std::ranges::find(replacement.visible, selection->preview) == replacement.visible.end())
                replacement.preview = std::move(selection->preview);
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

void BackgroundLoader::Session::warmVectorPages(const NoaaViewport& viewport, std::stop_token token) {
    // Selection is strictly local and uses the same coverage rules as
    // demand. Do not recurse through the nearby or download queues.
    std::error_code ignored;
    const bool noaa = providers.selection.contains(ChartProvider::noaa) &&
        ((sources.offline && hasNoaaPacks()) || std::filesystem::is_regular_file(sources.cacheDirectory / "noaa" / "catalog-v1.txt", ignored));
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

void BackgroundLoader::Session::finishViewport(std::unique_lock<UpdateMutex>& lock, const ViewRequest& view, std::stop_token token,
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
    if (!owner.viewportPending_) owner.mutex_.pending = true;
}

void BackgroundLoader::Session::updateViewport(std::unique_lock<UpdateMutex>& lock, CachedMeshSweep& sweep) {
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
        // The provider refresh may see a newer activation than this pass.
        // Keep the retry generation separate so the next pass still clears it.
        const auto generation = packGeneration();
        if (std::exchange(retryPackRevision, generation) != generation) retryAfter.clear();
        else std::erase_if(retryAfter, [&](const auto& entry) { return entry.second <= now; });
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
                if (!preview.empty() && !retryAfter.contains(preview) &&
                    std::ranges::find(needed, preview) == needed.end()) {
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

} // namespace chart
