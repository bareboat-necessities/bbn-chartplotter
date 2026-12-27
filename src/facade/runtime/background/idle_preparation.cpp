/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/pack_context.hpp"
#include "facade/runtime/background/detail.hpp"

namespace chart {

std::jthread BackgroundLoader::Session::watchBatch(CellCancellation& cells, const std::vector<std::string>& batch) {
    return std::jthread([this, mounts=currentPacks(), &cells, &batch, skipped = unavailable()](std::stop_token done) { PackScope packScope(mounts);
        owner.watch(done, sources, cells, skipped, providers.inventory.cells, providers.selection,
                    batch, [&](const auto& id, const auto& viewport) {
                        return residency.view().pinnedOnScreen(id, viewport);
                    }, [&](const auto& id, const auto& viewport) {
                        return residency.view().current(id, viewport);
                    });
    });
}

void BackgroundLoader::Session::warmBatch(const ChartSources& background, const std::vector<std::string>& batch,
               std::stop_token token, WarmMode mode) {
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

void BackgroundLoader::Session::warmNearby(CachedMeshSweep& sweep, std::stop_token token) {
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
        const auto pack = providerPackagePath(sources.cacheDirectory, cell);
        auto source = cachedMeshSource(pack);
        if (!source && cachedOseaSlice(pack, cell, token)) source = cachedMeshSource(pack.string() + ".ranges");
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
    while (!nearbyToWarm.empty() && batch.size() < nearbyBatch * std::max(1U, sources.downloadJobs) &&
           !nearbyToWarm.front().archiveOnly && !isCommunityChart(nearbyToWarm.front().id) &&
           !isRasterCell(sources, nearbyToWarm.front().id)) {
        batch.push_back(std::move(nearbyToWarm.front().id));
        nearbyToWarm.pop_front();
    }
    warmBatch(background, batch, token);
}

void BackgroundLoader::Session::idle(std::unique_lock<UpdateMutex>& lock, CachedMeshSweep& sweep) {
    const auto now = Clock::now();
    const auto inventoryAt = providers.inventory.deferred.empty() ? Clock::time_point::max() : retryInventoryAt;
    auto meshAt = !owner.warmCachedMeshes_ || owner.warmingCachedMesh_ ? Clock::time_point::max() : sweep.cachedMeshJobs.empty()
        ? sweep.nextMeshScan : std::max(now, sweep.cachedMeshJobs.front().retryAt);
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
    // Never subtract a past sentinel from a native clock in wait_until.
    if (interrupted() || stop.stop_requested()) return;
    if (idleWorkAt > now &&
        (owner.changed_.wait_until(lock, stop, idleWorkAt, interrupted) || stop.stop_requested())) return;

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
    if (sweep.cachedMeshJobs.empty() && nearbyToWarm.empty() && !owner.viewportPending_) owner.mutex_.pending = true;
}

} // namespace chart
