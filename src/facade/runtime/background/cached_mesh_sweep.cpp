/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/pack_context.hpp"
#include "facade/runtime/background/detail.hpp"

namespace chart {

void BackgroundLoader::CachedMeshSweep::scanCachedMeshes(std::stop_token token) {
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

void BackgroundLoader::CachedMeshSweep::recordCachedMesh(CachedMeshResult result) {
    if (result.revision != sources.portrayalRevision || !providers.selection.includesCell(result.job.cell)) return;
    if (!result.failure) {
        if (result.finished) preparedMeshSources.insert_or_assign(result.job.cell, std::move(result.job.source));
        else if (!result.prediction) cachedMeshJobs.push_front(std::move(result.job));
        return;
    }
    try {
        std::rethrow_exception(result.failure);
    } catch (const ResourcePressure&) {
        // A transient denial must not strand a downloaded cell until
        // the two-minute directory rescan. Retry once behind fresh jobs.
        if (!result.prediction && result.job.retryAt == Clock::time_point::min()) {
            result.job.retryAt = Clock::now() + inventoryRetryDelay;
            cachedMeshJobs.push_back(std::move(result.job));
        }
    } catch (const std::exception& error) {
        std::osyncstream(std::cerr) << "Cached ENC " << result.job.cell << ": " << error.what() << '\n';
    }
    // Retry failures on the next scan without losing the remaining queue.
}

void BackgroundLoader::CachedMeshSweep::prepareCachedMesh(std::stop_token token, std::optional<CachedMeshJob> prediction) {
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
        // Once the view has settled, share the disk flushes of several cells.
        // Movement still cancels the cells in preparation at once.
        const auto batch = limit > 1 ? limit * cachedMeshBatch : limit;
        while (jobs.size() < batch && !cachedMeshJobs.empty()) {
            auto& job = cachedMeshJobs.front();
            if (job.retryAt > Clock::now()) break;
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
                    remote = std::move(remote), limit](ChartLoader& warmer, std::stop_token workStop) mutable {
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
            warmer.warmCached(cached, input, remote, done, workStop, Priority::nearbyChart, limit);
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
    cachedMeshWorker = std::jthread([this, mounts=currentPacks(), prepare = std::move(prepare), cancellation = owner.meshStop_]
                                    (std::stop_token done) mutable { PackScope packScope(mounts);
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

void BackgroundLoader::CachedMeshSweep::takeCompleted() {
    if (cachedMeshResult) {
        // Completion is published once the worker has released its work.
        cachedMeshWorker.join();
        owner.warmingCachedMesh_ = false;
        for (auto& result : *cachedMeshResult) recordCachedMesh(std::move(result));
        cachedMeshResult.reset();
        owner.mutex_.pending = true;
    }
}

} // namespace chart
