/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "facade/runtime/background/detail.hpp"

namespace chart {

void BackgroundLoader::Session::prepareSafety(std::unique_lock<UpdateMutex>& lock, CachedMeshSweep& sweep) {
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
        loader_detail::dropOptionalCoverage(desired, residency.residentCharts, sources.providerCatalogue.get(),
                                            view.maxUsageBand);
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
            if (notify) owner.mutex_.pending = true;
        } else {
            if (owner.stage([&](LoadUpdate& update) { update.safety = batch.status(); })) owner.mutex_.pending = true;
        }
    }
    owner.activity_ = Activity::idle;
    owner.viewportPending_ = true;
}

} // namespace chart
