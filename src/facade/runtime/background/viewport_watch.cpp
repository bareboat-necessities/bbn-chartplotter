/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/pack_roots.hpp"
#include "facade/runtime/background/detail.hpp"

namespace chart {

namespace background_detail {

bool isRasterCell(const ChartSources& sources, const std::string& id) {
    if (!sources.providerCatalogue) return false;
    const auto provider = sources.providerCatalogue->find(id);
    return provider != sources.providerCatalogue->end() && isRasterProvider(provider->second.provider);
}

bool rasterPackagePending(const ChartSources& sources, const std::string& id) {
    if (sources.offline || !isRasterCell(sources, id)) return false;
    const auto& cell = sources.providerCatalogue->at(id);
    std::error_code ignored;
    return !cell.downloadUrl().empty() && !std::filesystem::is_regular_file(
        providerPackagePath(sources.cacheDirectory, cell), ignored);
}

std::vector<ChartInventoryCell> withRemoteInventory(const ChartSources& sources,
        std::span<const ChartInventoryCell> local, const ChartViewport& viewport, ChartProviderSelection providers,
        ProviderViewportIndex* index) {
    std::vector<ChartInventoryCell> result;
    if (providers.contains(ChartProvider::local)) result.assign(local.begin(), local.end());
    if (!sources.providerCatalogue) return result;
    // Only the viewer can substitute overview lines for high-resolution
    // country views. Keep the original area selector for headless preparation.
    if (usesInlandOverview(viewport)) {
        providers.set(ChartProvider::elwis, false);
        providers.set(ChartProvider::usace, false);
    }
    if (index) index->append(result, sources.providerCatalogue, sources.cacheDirectory, viewport, providers);
    else appendViewportCells(result, *sources.providerCatalogue, sources.cacheDirectory, viewport, providers);
    return result;
}

} // namespace background_detail

void BackgroundLoader::watch(std::stop_token done, const ChartSources& sources, CellCancellation& cells,
                             const std::vector<std::string>& unavailable, std::span<const ChartInventoryCell> local,
                             ChartProviderSelection providers, std::span<const std::string> pending,
                             const std::function<bool(const std::string&, const NoaaViewport&)>& pinnedOnScreen,
                             const std::function<bool(const std::string&, const NoaaViewport&)>& resident) {
    std::unique_lock lock(mutex_);
    const bool readAhead = watchingReadAhead_;
    std::optional<ViewRequest> examined;
    const bool rasterBatch = std::ranges::any_of(pending, [&](const auto& id) { return isRasterCell(sources, id); });
    const bool tracking = rasterBatch || std::ranges::any_of(pending, loader_detail::navigationVector);
    auto checkAt = Clock::now() + 2 * tileSelectionInterval;
    while (changed_.wait(lock, done, [&] { return viewportPending_ && viewport_ != examined; })) {
        if (pendingProviders_ || viewportStop_.stop_requested()) return;
        if (readAhead && std::ranges::none_of(pending, [&](const auto& id) { return cells.packageTransferring(id); })) {
            viewportStop_.request_stop();
            return;
        }
        // A cold refinement can outlast many camera events. Reconsider it
        // periodically throughout the drag.
        const auto initial = *viewport_;
        const auto deadline = tracking ? checkAt : initial.requested + selectionSettle;
        if (!readAhead && changed_.wait_until(lock, done, deadline, [&] {
                return pendingProviders_ || (!tracking && *viewport_ != initial);
            })) continue;
        if (done.stop_requested()) return;
        const auto next = *viewport_;
        checkAt = Clock::now() + 2 * tileSelectionInterval;
        examined = next;
        lock.unlock();
        std::optional<NoaaViewSelection> selection;
        try {
            const auto cells = withRemoteInventory(sources, local, next.viewport, providers);
            // The watcher only reads existing metadata. The new visible batch owns cold catalogue discovery.
            std::error_code ignored;
            const bool cachedNoaa = providers.contains(ChartProvider::noaa) && ((sources.offline && hasNoaaPacks()) || std::filesystem::is_regular_file(
                sources.cacheDirectory / "noaa" / "catalog-v1.txt", ignored));
            selection = chartCellsForViewportAndNearby(next.viewport, cells, sources.cacheDirectory, cachedNoaa,
                                                       false, sources.offline, done, 0, {}, unavailable);
        } catch (const std::exception&) {
            // The main loop reports selection errors when it handles this view.
        }
        lock.lock();
        if (done.stop_requested() || viewportStop_.stop_requested()) return;
        if (readAhead && !selection) {
            viewportStop_.request_stop();
            return;
        }
        // Show the new view's charts at once, without waiting for this batch.
        if (selection && *viewport_ == next) {
            stageDesired(next.viewport, *selection);
            auto visible = std::move(selection->visible);
            for (const auto& cell : pinned_) {
                if (pinnedOnScreen(cell, next.viewport) && std::ranges::find(visible, cell) == visible.end()) {
                    visible.push_back(cell);
                }
            }
            const auto ready = [&](const std::string& cell) { return resident(cell, next.viewport); };
            if (readAhead) {
                std::erase_if(visible, ready);
                if (!cells.keepPredictedTransfer(visible)) {
                    viewportStop_.request_stop();
                    return;
                }
                // All speculative preparation has stopped. The download
                // commits under its normal cache lock, then idle() returns.
                continue;
            }
            cells.keepOnly(visible);
            const auto& loading = sources.meshRequest.viewport;
            const auto& required = next.viewport.meshViewport;
            const auto nextNeeded = std::ranges::find_if_not(visible, ready);
            bool obsoletePage = false;
            if (nextNeeded != visible.end() && loading && required && isRasterCell(sources, *nextNeeded)) {
                const auto bounds = required->rasterRequired.value_or(required->required);
                // Only vector mesh reads promise the preferred margin.
                // Raster refinement builds the visible rectangle rounded
                // to tile boundaries. Never wait on an imaginary margin.
                const auto target = loading->rasterRequired.value_or(loading->required);
                obsoletePage = !chartMeshCovers(bounds, ChartMeshPage{target}, bounds) ||
                    !sameRasterScale(loading->metresPerPixel, required->metresPerPixel);
            } else if (nextNeeded != visible.end() && loading && required && !sources.offline &&
                       isCommunityChart(*nextNeeded)) {
                // A pan within one dense OSEA cell can leave the spatial
                // query entirely. Do not wait for its full import to finish.
                obsoletePage = !chartMeshCovers(required->required, ChartMeshPage{loading->preferred}, required->required) ||
                    (loader_detail::usesOseaPreview(sources, *nextNeeded) &&
                     required->metresPerPixel < loading->metresPerPixel * 0.85);
            }
            // Full ENC preparation writes a mesh independent of the requested page. If the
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

} // namespace chart
