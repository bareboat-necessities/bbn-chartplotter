/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "facade/runtime/cached_coverage_overlay.hpp"
#include "charts/inland_overview.hpp"
#include "charts/pack_roots.hpp"
#include "downloader/chart_provider.hpp"
#include "noaa/noaa_catalog.hpp"
#include "raster/brazil_chart_inputs.hpp"
#include "render/renderer.hpp"

#include <SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <utility>

namespace chart {
namespace {

namespace fs = std::filesystem;
constexpr auto outlineId = std::numeric_limits<OverlayId>::max() - 2;
constexpr auto rescanInterval = std::chrono::seconds(4);

Bounds geographicBounds(View view, Point size, double padding) {
    const auto bounds = viewportBounds(view, size, padding);
    return {bounds.west / metersPerDegree, toGeographic({0, bounds.south}).latitude,
            bounds.east / metersPerDegree, toGeographic({0, bounds.north}).latitude};
}

bool containsWrapped(Bounds page, Bounds visible) {
    const auto shift = 360 * std::round((page.center().x - visible.center().x) / 360);
    visible.west += shift;
    visible.east += shift;
    return page.contains(visible);
}

std::vector<fs::file_time_type> cacheStamp(const fs::path& cache) {
    std::vector<fs::file_time_type> stamp;
    const auto note = [&](const fs::path& path) {
        std::error_code error;
        stamp.push_back(fs::last_write_time(path, error));
    };
    note(cache / "chart-inventory.sqlite");
    note(cache / "chart-inventory.sqlite-wal");
    note(brazilRasterBlockDirectory(cache));
    note(cache / "noaa");
    note(cache / "noaa" / "catalog-v1.txt");
    for (const auto provider : activeChartProviders) {
        if (provider == ChartProvider::noaa) continue;
        if (provider == ChartProvider::openseamap) {
            for (auto region : oseaRegions) note(oseaCataloguePath(cache, region));
        } else {
            note(providerCataloguePath(cache, provider));
        }
        note(cache / "providers" / chartProvider(provider).id / "packages");
    }
    return stamp;
}

} // namespace

CachedCoverageOverlay::CachedCoverageOverlay(fs::path cache, std::shared_ptr<ResourceManager> resources,
                                             std::uint32_t wakeEvent)
    : cache_(std::move(cache)), resources_(std::move(resources)), wakeEvent_(wakeEvent),
      worker_([this, mounts = currentPacks()](std::stop_token stop) {
          PackScope scope(mounts);
          load(stop);
      }) {}

bool CachedCoverageOverlay::update(Renderer& renderer, View view, Point size, bool enabled,
                                   ChartProviderSelection providers, std::shared_ptr<const ChartQuilt> quilt) {
    const bool overview = usesWorldOverview(view, size);
    const bool detail = !overview && view.metersPerPixel <= minimumViewMetresPerPixel;
    const bool inland = enabled && !overview && !detail;
    if (inland) providers = inlandOverviewProviders(noaaViewport(view, size), providers);
    else quilt.reset();
    const bool active = enabled && (overview || detail || providers.mask != 0);
    std::optional<CoveragePaths> paths;
    const bool wasReady = ready_;
    bool providersChanged{};
    {
        const std::lock_guard lock(mutex_);
        const auto displayed = displayedSize(view, size);
        const bool nextPage = active && detail && (!footprint_ ||
            !containsWrapped(*footprint_, geographicBounds(view, displayed, 2)));
        providersChanged = providers != providers_ || inland != inland_ || quilt != quilt_;
        if (providersChanged || active != active_ || nextPage || (active && overview && footprint_)) {
            cancel_.request_stop();
            cancel_ = {};
            providers_ = providers;
            inland_ = inland;
            quilt_ = std::move(quilt);
            active_ = active;
            footprint_ = active && detail ? std::optional{geographicBounds(view, displayed, 192)} : std::nullopt;
            ++revision_;
            pending_ = {};
            changed_.notify_one();
        }
        paths = std::exchange(pending_.paths, {});
        if (paths && paths->empty()) pending_.retry = false;
        ready_ = !active || (pending_.ready() && (!paths || paths->empty()));
    }
    if (!active || providersChanged || (paths && paths->empty())) {
        if (!std::exchange(visible_, false)) return ready_ != wasReady;
        renderer.applyOverlayBatch({{}, {outlineId}});
        return true;
    }
    if (!paths) return ready_ != wasReady;
    OverlayBatch batch;
    const auto style = inland
        ? OverlayStyle{.stroke = color(0, 108, 173), .lineWidthPixels = 2.4, .opacity = 0.95}
        : OverlayStyle{.stroke = color(236, 249, 255), .lineWidthPixels = 0.9, .sizePixels = 1, .opacity = 0.66};
    batch.upsert.push_back({outlineId, OverlayPaths{std::move(*paths)}, style, {.pickable = false, .zOrder = -1}});
    const auto result = renderer.applyOverlayBatch(std::move(batch));
    {
        const std::lock_guard lock(mutex_);
        pending_.retry = !result.rejected.empty();
        ready_ = pending_.ready();
        if (pending_.retry) return false;
    }
    visible_ = true;
    return true;
}

void CachedCoverageOverlay::setPeruHints(std::vector<Bounds> coverage) {
    if (peruCoverage_ == coverage) return;
    peruCoverage_ = std::move(coverage);
    peruChanged_ = true;
}

bool CachedCoverageOverlay::updatePeruHints(Renderer& renderer, View view, Point size, bool enabled) {
    constexpr auto id = outlineId - 1;
    const auto area = geographicBounds(view, size, 0);
    const bool show = enabled && !usesWorldOverview(view, size) && displayedScale(view) > 200'000 &&
        std::ranges::any_of(peruCoverage_, [&](Bounds b) { return providerCoverageIntersects(b, area); });
    if (show == peruHints_ && !(show && peruChanged_)) return false;
    OverlayBatch batch;
    if (show) {
        // The verified panel boxes can stay on the GPU throughout a pan.
        CoveragePaths paths;
        for (const auto& b : peruCoverage_) {
            paths.push_back({{b.west, b.south}, {b.east, b.south}, {b.east, b.north},
                             {b.west, b.north}, {b.west, b.south}});
        }
        batch.upsert.push_back({id, OverlayPaths{std::move(paths)},
            {.stroke = color(30, 157, 168), .lineWidthPixels = 1.6, .sizePixels = 1, .opacity = 0.85},
            {.pickable = false, .zOrder = -1}});
    } else {
        batch.remove.push_back(id);
    }
    if (!renderer.applyOverlayBatch(std::move(batch)).rejected.empty()) return false;
    peruHints_ = show;
    peruChanged_ = false;
    return true;
}

void CachedCoverageOverlay::load(std::stop_token stop) {
    InlandOverview waterways;
    std::vector<fs::file_time_type> stamp;
    std::size_t previous{}, packs{};
    std::unique_lock lock(mutex_);
    while (changed_.wait(lock, stop, [&] { return active_; })) {
        const auto revision = revision_;
        const auto footprint = footprint_;
        const auto providers = providers_;
        const auto inland = inland_;
        const auto quilt = quilt_;
        const std::stop_callback cancel(stop, [source = cancel_] { auto shared = source; shared.request_stop(); });
        const auto token = cancel_.get_token();
        const bool refresh = revision != previous || pending_.retry;
        lock.unlock();
        std::optional<CoveragePaths> paths;
        bool more = false;
        bool deferred = false;
        try {
            if (inland) {
                auto update = waterways.refresh(cache_, providers, quilt.get(), refresh, token, resources_.get());
                paths = std::move(update.paths);
                more = update.more;
                deferred = update.deferred;
            } else {
                auto current = cacheStamp(cache_);
                const auto generation = packGeneration();
                if (refresh || current != stamp || generation != packs) {
                    paths = cachedChartCoverage(cache_, footprint, token, resources_.get(), providers);
                    stamp = std::move(current);
                    packs = generation;
                }
            }
        } catch (const std::exception&) {
            if (stop.stop_requested()) return;
            paths.emplace();
        }
        lock.lock();
        if (revision_ == revision && !stop.stop_requested() &&
            pending_.publish(std::move(paths), !more && !deferred)) {
            previous = revision;
            SDL_Event event{};
            event.type = wakeEvent_;
            SDL_PushEvent(&event);
        }
        if (more && revision == revision_) continue;
        const auto interval = inland ? std::chrono::seconds(1) : rescanInterval;
        changed_.wait_for(lock, stop, interval, [&] { return revision_ != revision; });
        if (stop.stop_requested()) break;
    }
}

} // namespace chart
