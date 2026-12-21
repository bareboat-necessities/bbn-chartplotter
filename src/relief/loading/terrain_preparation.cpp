/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/loading/detail.hpp"

namespace chart {

void ReliefLoader::Impl::wait() {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [&] { return cancelled_ || ready(); });
    if (!cancelled_ && coverageResult_.valid()) {
        const auto result = coverageResult_;
        lock.unlock();
        result.wait();
        lock.lock();
        applyCoverageProof();
    }
    if (cancelled_ || !prewarmHeightfields_) return;
    const auto visible = visible_;
    RegionalReliefCoverage discovered;
    discovered.reserve(ordered_.size());
    for (const auto& tile : ordered_) discovered.push_back(inputFor(*tile));
    lock.unlock();
    for (const auto& input : discovered) {
        if (!input.rasters.empty()) prewarmIds_.insert(input.tile);
    }
    (void)prewarmInventory_->registerSources(discovered);
    if (cacheOnly_) return;
    flushInventory();
    const auto result = prepare(visible);
    lock.lock();
    normalized_ = std::ranges::count_if(result, &Prepared::normalized);
    publish();
}

void ReliefLoader::Impl::flushInventory() {
    try {
        (void)preparation_.submit(Priority::coarseTerrain, [this] {
            return prewarmInventory_->refresh(prewarmStop_.get_token());
        }).get();
    } catch (const std::exception& error) {
        std::clog << "Regional source catalogue: " << error.what() << '\n';
    }
}

auto ReliefLoader::Impl::prepare(std::span<const ReliefTile> ids) -> std::vector<Prepared> {
    RegionalReliefCoverage inputs;
    inputs.reserve(ids.size());
    for (const auto id : ids) {
        if (cacheOnly_ && !prewarmIds_.contains(id)) {
            inputs.push_back({id, {}, false});
        } else {
            inputs.push_back(prewarmInventory_->sources({id.zoom, id.x, id.y}));
        }
    }
    std::vector<Prepared> results(inputs.size());
    const auto stop = prewarmStop_.get_token();
    const auto submit = [&](RegionalReliefInputs input) {
        const auto hadRaw = prewarmIds_.contains(input.tile);
        return preparation_.submit(Priority::coarseTerrain,
            [world = world_, store = store_, input = std::move(input), stop, hadRaw] {
                return prepareInput(*world, *store, input, hadRaw, stop);
            });
    };
    const auto persist = [&](std::span<Prepared> group) {
        std::vector<RegionalTerrainTile*> tiles;
        for (auto& result : group) {
            if (!result.pending.pendingGeneration.empty()) tiles.push_back(&result.pending);
        }
        if (tiles.empty()) return;
        preparation_.submit(Priority::coarseTerrain, [&, stop] {
            store_->persistPrepared(tiles, stop);
        }).get();
        for (auto& result : group) {
            if (!result.pending.tile) continue;
            result.normalized = result.pending.persisted;
            result.status = result.normalized ? "normalized terrain prepared" : "cannot persist normalized regional terrain";
            result.pending = {};
        }
    };
    std::vector<std::future<Prepared>> pending;
    const auto batchSize = std::min(std::max<std::size_t>(terrainPrepareBatchSize, preparation_.size()), maxVisible);
    pending.reserve(std::min(batchSize, inputs.size()));
    for (std::size_t first = 0; first < inputs.size(); first += batchSize) {
        const auto count = std::min(batchSize, inputs.size() - first);
        for (std::size_t index = 0; index < count; ++index) pending.push_back(submit(inputs[first + index]));
        for (std::size_t index = 0; index < count; ++index) results[first + index] = pending[index].get();
        pending.clear();
        persist(std::span(results).subspan(first, count));
    }
    // Concurrent raster reads can temporarily exhaust their working-memory budget.
    for (std::size_t index = 0; index < results.size() && !stop.stop_requested(); ++index) {
        if (!results[index].limited) continue;
        results[index] = submit(std::move(inputs[index])).get();
        persist(std::span(results).subspan(index, 1));
    }
    world_->flushPrepared(stop);
    return results;
}

void ReliefLoader::Impl::cancel() {
    const std::lock_guard lock(mutex_);
    if (std::exchange(cancelled_, true)) return;
    prewarmStop_.request_stop();
    background_.request_stop();
    cancelCoverageProof();
    for (const auto& tile : ordered_) stopDownloads(*tile);
    for (auto& worker : downloaders_) worker.request_stop();
    changed_.notify_all();
}

void ReliefLoader::Impl::prepareBackground(std::stop_token stop) {
    using namespace std::chrono_literals;
    try {
        auto cached = cachedReliefTiles(cache_, readsSources_, stop);
        const std::lock_guard lock(mutex_);
        toPrepare_.merge(cached);
    } catch (const std::exception& error) {
        if (!stop.stop_requested()) std::clog << "Relief cache scan: " << error.what() << '\n';
    }
    RawGridChecks checks(true);
    std::unique_lock lock(mutex_);
    ReliefTile cursor{};
    while (changed_.wait(lock, stop, [&] { return !toPrepare_.empty(); }) && !stop.stop_requested()) {
        // Give other anchors a turn while one is waiting for memory.
        auto next = toPrepare_.upper_bound(cursor);
        if (next == toPrepare_.end()) next = toPrepare_.begin();
        const auto id = cursor = *next;
        toPrepare_.erase(next);
        lock.unlock();
        auto work = std::make_shared<std::packaged_task<bool()>>([&, id] {
            const TerrainTileId target{id.zoom, id.x, id.y};
            const terrain_trace::Scope trace("background_relief_prepare", target);
            RegionalReliefInputs discovered{id, {}, false};
            for (const auto source : sources) {
                if (stop.stop_requested()) return true;
                if (!readsSources_[sourceIndex(source)]) continue;
                auto raw = cachedRaw(cache_, source, id, checks, stop);
                if (!raw.hasElevation()) continue;
                auto datum = source == Source::usgs ? cachedUsgsDatum(raw.path) : std::optional<VerticalDatum>{};
                if (auto raster = describeReliefRaster(source, std::move(raw), checks, stop, std::move(datum))) {
                    discovered.rasters.emplace_back(source, std::move(*raster));
                }
            }
            if (discovered.rasters.empty() || stop.stop_requested()) return true;
            (void)prewarmInventory_->registerSources(std::span(&discovered, 1));
            (void)prewarmInventory_->refresh(stop);
            auto result = prepareInput(*world_, *store_, prewarmInventory_->sources(target), true, stop);
            if (result.limited) return false;
            if (!result.pending.pendingGeneration.empty()) {
                std::array group{&result.pending};
                store_->persistPrepared(group, stop);
                result.normalized = result.pending.persisted;
            }
            if (result.normalized) terrain_trace::instant("background_relief_ready", target, result.reused);
            return true;
        });
        auto result = work->get_future();
        auto job = preparation_.tryPostTracked(Priority::nearbyChart, [work] { (*work)(); });
        work.reset();
        bool retry = !job;
        if (job) {
            const std::stop_callback cancel(stop, [&] { preparation_.cancelQueued(*job); });
            try {
                retry = !result.get();
            } catch (const ResourcePressure&) {
                retry = true;
            } catch (const std::exception& error) {
                if (!stop.stop_requested()) std::clog << "Background relief " << reliefTileLabel(id)
                                                     << ": " << error.what() << '\n';
            }
        }
        lock.lock();
        if (retry && !stop.stop_requested()) {
            toPrepare_.insert(id);
            changed_.wait_for(lock, stop, 250ms, [] { return false; });
        }
    }
}

RegionalReliefInputs ReliefLoader::Impl::inputFor(const Tile& tile) {
    RegionalReliefInputs input{tile.id, {}, tile.charted};
    for (std::size_t index = sources.size(); index > 0; --index) {
        for (const auto& raster : tile.parts[index - 1].rasters) {
            input.rasters.push_back(raster);
        }
    }
    return input;
}

auto ReliefLoader::Impl::prepareInput(WorldTerrainSource& world, RegionalTerrainStore& store,
                             const RegionalReliefInputs& input, bool hadRaw, std::stop_token stop) -> Prepared {
    if (stop.stop_requested()) return {.status = "cancelled"};
    if (!regionalTerrainRaster(input)) {
        return {.skipped = hadRaw, .status = hadRaw ? "no eligible regional heightfield input" : "no readable cached source"};
    }
    try {
        const TerrainTileId id{input.tile.zoom, input.tile.x, input.tile.y};
        const auto base = world.load(id, stop, true);
        if (!base) return {.status = "world terrain fallback is unavailable"};
        auto result = store.load(*base, input, stop, true);
        if (stop.stop_requested()) return {.status = "cancelled"};
        if (!result.tile) return {.skipped = true, .status = "no eligible observations on the heightfield lattice"};
        if (result.cached) return {.normalized = true, .status = "normalized terrain cached", .reused = true};
        if (result.pendingGeneration.empty()) return {.status = "cannot persist normalized regional terrain"};
        return {.status = {}, .pending = std::move(result)};
    } catch (const ResourcePressure& error) {
        return {.status = error.what(), .limited = true};
    } catch (const std::exception& error) {
        return {.status = error.what()};
    }
}

} // namespace chart
