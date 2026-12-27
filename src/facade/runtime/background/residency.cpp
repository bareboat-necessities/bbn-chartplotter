/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "facade/runtime/background/detail.hpp"

namespace chart {

void BackgroundLoader::LoaderResidency::configure() {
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
        })) owner.mutex_.pending = true;
    };
}

void BackgroundLoader::LoaderResidency::syncResidency() {
    if (memoryGeneration == owner.generation_) return;
    if (owner.desiredReselected_) cache.reselect(owner.desiredCells_, owner.predictedCells_);
    else cache.show(owner.desiredCells_, owner.predictedCells_);
    memoryGeneration = owner.generation_;
    resourceLimited.clear();
}

void BackgroundLoader::LoaderResidency::retire(LoadUpdate& update, const std::string& cell) {
    residentCharts.erase(cell);
    std::erase_if(update.charts, [&](const auto& entry) { return entry.id() == cell; });
    if (std::ranges::find(update.retiredCells, cell) == update.retiredCells.end()) {
        update.retiredCells.push_back(cell);
    }
}

bool BackgroundLoader::LoaderResidency::evictOptional(bool stalePages) {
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
    })) owner.mutex_.pending = true;
    return true;
}

void BackgroundLoader::LoaderResidency::admit(Chart chart, std::stop_token token, bool awaitingRefinement, bool predicted) {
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

void BackgroundLoader::LoaderResidency::trimCache(std::stop_token token) {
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

} // namespace chart
