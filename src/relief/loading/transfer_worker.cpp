/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/loading/detail.hpp"

namespace chart {

void ReliefLoader::Impl::load(std::size_t index, std::stop_token shutdown) {
    HttpFetchSession connections;
    using Clock = std::chrono::steady_clock;
    const Source source = sources[index];
    const bool cop = source == Source::copernicus30 || source == Source::copernicus90;
    auto copernicus = cop ? std::make_unique<CopernicusRelief>() : nullptr;
    RawGridChecks checks(true);
    std::unique_lock lock(mutex_);
    std::shared_ptr<Tile> tile;
    bool warned = false;
    unsigned failedTransfers{}, memoryDeferrals{};
    Clock::time_point retryAfter{}, typesRetryAfter{};
    const bool optionalTypes = source == Source::gebco && enabledSources_[index] && !offline_ && !viewportOnly_;
    const auto backoff = [&] {
        const auto exponent = std::min(3u, failedTransfers);
        retryAfter = Clock::now() + rasterRetry_ * (1 << exponent);
        failedTransfers = exponent + 1;
    };
    for (;;) {
        bool fetchingTypes = false;
        const auto pick = [&] {
            const auto now = Clock::now();
            tile = nextPart(index, now >= retryAfter);
            fetchingTypes = false;
            if (tile) return true;
            if (!optionalTypes || now < typesRetryAfter) return false;
            tile = nextGebcoTypes(index);
            fetchingTypes = static_cast<bool>(tile);
            return fetchingTypes;
        };
        // While downloads are failing, wake when the retry delay has passed.
        const auto now = Clock::now();
        auto wakeAt = Clock::time_point::max();
        if (now < retryAfter) wakeAt = retryAfter;
        if (optionalTypes && now < typesRetryAfter) wakeAt = std::min(wakeAt, typesRetryAfter);
        if (!cacheOnly_ && shown_) wakeAt = std::min(wakeAt, now + sourceRefreshInterval);
        const auto readyOrActive = [&] { return pick() || (!cacheOnly_ && shown_); };
        if (wakeAt != Clock::time_point::max()) changed_.wait_until(lock, shutdown, wakeAt, pick);
        else changed_.wait(lock, shutdown, readyOrActive);
        if (shutdown.stop_requested()) return;
        if (!tile) continue;
        auto& part = tile->parts[index];
        const bool refreshing = part.phase == Phase::done && !part.retry && !fetchingTypes;
        const bool checking = part.phase == Phase::unchecked || refreshing;
        part.phase = checking ? Phase::checking : Phase::loading;
        part.stop = std::stop_source{};
        const auto token = part.stop.get_token();
        const std::stop_callback cancelJob(shutdown, [source = part.stop]() mutable { source.request_stop(); });
        const bool available = enabledSources_[index] && admitsDownload(source, tile->id);
        const bool onScreen = tile->visible;
        const bool recheckingNoCoverage = checking && part.cachedNoCoverage;
        const auto id = tile->id;
        const auto requested = sourceTile(source, id);
        if (fetchingTypes) {
            const auto path = rawPath(cache_, source, requested, ".nc");
            const auto raster = std::ranges::find(part.rasters, path, &RegionalReliefRaster::path);
            const auto identity = raster == part.rasters.end() ? std::string{} : raster->raster().identity;
            lock.unlock();
            std::optional<GebcoTypeIdentifiers> types;
            try {
                std::optional<ResourceReservation> buffer;
                if (resources_) buffer = resources_->tryReserve(ResourceKind::download, transferMemory(source),
                                                                Priority::nearbyChart);
                if (!identity.empty() && (!resources_ || buffer)) {
                    types = fetchGebcoTypes(path, identity, requested, download_, checks, token);
                }
            } catch (const std::exception&) {
                // Optional metadata never invalidates the height already presented.
            }
            lock.lock();
            if (shutdown.stop_requested()) return;
            if (!active(*tile)) continue;
            part.phase = Phase::done;
            if (!token.stop_requested() && !types) {
                ++part.sourceTypeAttempts;
                typesRetryAfter = Clock::now() + rasterRetry_;
            }
            part.sourceTypesPending = !types && part.sourceTypeAttempts < 2;
            if (types) {
                const auto prior = std::ranges::find(part.rasters, path, &RegionalReliefRaster::path);
                if (prior != part.rasters.end() && prior->raster().gebcoTypes != types) {
                    auto replacement = prior->raster();
                    replacement.gebcoTypes = std::move(types);
                    *prior = {source, std::move(replacement)};
                    if (!viewportOnly_) toPrepare_.insert(requested);
                    terrainInputsDirty_ = true;
                }
            }
            publish();
            continue;
        }
        const bool fetching = available && !checking && Clock::now() >= retryAfter;
        if (fetching) part.asked = Clock::now();
        lock.unlock();
        RawRaster raster;
        std::vector<ReliefRaster> rasters;
        bool exact = false;
        bool exactChecked = false;
        bool cachedNoCoverage = false;
        bool unverified = false;
        bool etopoVerified = false;
        bool failed = false;
        bool resourceLimited = false;
        const terrain_trace::Scope trace(checking ? "regional_raw_cache_probe" : "regional_source_acquisition",
                                         TerrainTileId{id.zoom, id.x, id.y});
        try {
            if (checking) {
                raster = cachedRaw(cache_, source, id, checks, token);
                if (!cacheOnly_ && !raster.hasElevation() && requested != id) {
                    if (auto shared = cachedRaw(cache_, source, requested, checks, token); shared) {
                        raster = std::move(shared);
                    }
                }
                // A negative entry settles this download, but cannot
                // stand in for an elevation tile during fallback searches.
                exactChecked = static_cast<bool>(raster);
                exact = raster.hasElevation();
                cachedNoCoverage = exactChecked && !exact;
                etopoVerified = source == Source::etopo && exact && raster.grid.metadata.datum == GridDatum::egm2008;
                if (!cacheOnly_ && !exact && onScreen) {
                    auto parent = requested;
                    while (parent.zoom > 1 && !raster.hasElevation() && !token.stop_requested()) {
                        parent = {parent.zoom - 1, parent.x / 2, parent.y / 2};
                        raster = cachedRaw(cache_, source, parent, checks, token);
                    }
                }
            } else if (fetching) {
                std::optional<ResourceReservation> buffer;
                if (resources_) {
                    // This is a dedicated provider thread. A short cancellable
                    // wait avoids losing a visible transfer to a busy chart
                    // worker. Prefetch must never queue ahead of visible work.
                    buffer = onScreen
                        ? resources_->reserve(ResourceKind::download, transferMemory(source), token,
                                              Priority::visibleRelief, std::chrono::milliseconds(100))
                        : resources_->tryReserve(ResourceKind::download, transferMemory(source), Priority::nearbyChart);
                }
                if (!resources_ || buffer) {
                    memoryDeferrals = 0;
                    raster = fetchRaw(cache_, source, requested, download_, checks, copernicus.get(), enabledSources_, token);
                    cachedNoCoverage = raster && !raster.hasElevation();
                } else if (!token.stop_requested()) {
                    failed = true;
                    resourceLimited = true;
                    // Memory can become available as soon as another tile
                    // finishes. Keep network failure backoff independent.
                    const auto delay = std::chrono::milliseconds(250 * (1 << memoryDeferrals));
                    memoryDeferrals = std::min(3U, memoryDeferrals + 1);
                    retryAfter = Clock::now() + std::min(rasterRetry_, Clock::duration(delay));
                }
            } else {
                // A download failed moments ago: go ahead without the raster for now.
                failed = available;
            }
            const auto add = [&](RawRaster raw) {
                if (!raw.hasElevation() || token.stop_requested()) return;
                std::optional<VerticalDatum> datum;
                if (source == Source::usgs) {
                    datum = fetching ? fetchUsgsDatums(raw.path, requested, downloadReliefMetadata, token) :
                                       cachedUsgsDatum(raw.path);
                    if (!datum && fetching) {
                        failed = true;
                        backoff();
                    } else if (!datum) unverified = exact;
                }
                if (auto input = describeReliefRaster(source, std::move(raw), checks, token, std::move(datum))) {
                    rasters.push_back(std::move(*input));
                }
            };
            if (!exact && (cachedNoCoverage || recheckingNoCoverage || (checking && offline_)) &&
                !cacheOnly_ && onScreen && requested.zoom < 18) {
                for (auto& finer : cachedFinerRasters(cache_, source, requested, checks, token)) {
                    add(std::move(finer));
                }
            }
            // The GLO-30 worker owns its cache and labels its elevations
            // even if that crop also makes the GLO-90 transfer redundant.
            if (raster && !raster.substitutedGlo30) add(std::move(raster));
        } catch (const std::exception& error) {
            if (!token.stop_requested()) {
                failed = !checking;
                if (!checking) backoff();
                if (!warned) {
                    std::cerr << "Relief " << sourceName(source) << ": " << error.what() << '\n';
                    warned = true;
                }
            }
        }
        if (fetching && !failed && !token.stop_requested()) failedTransfers = 0;
        lock.lock();
        if (shutdown.stop_requested()) return;
        if (!active(*tile)) continue;
        if (token.stop_requested()) {
            part.phase = checking ? Phase::unchecked : Phase::missing;
            publish();
            continue;
        }
        if ((cachedNoCoverage || (checking && offline_)) && !cacheOnly_ &&
            !onScreen && tile->visible && rasters.empty()) {
            // The offscreen probe did not search for ancestors or children.
            part.phase = Phase::unchecked;
            continue;
        }
        if ((!rasters.empty() || checking) &&
            !std::ranges::equal(part.rasters, rasters, {}, &RegionalReliefRaster::raster)) {
            std::vector<RegionalReliefRaster> records;
            records.reserve(rasters.size());
            for (auto& raster : rasters) records.emplace_back(source, std::move(raster));
            part.rasters = std::move(records);
            if (!viewportOnly_ && !part.rasters.empty()) toPrepare_.insert(requested);
            terrainInputsDirty_ = true;
            terrain_trace::instant("regional_raw_sources_published", TerrainTileId{id.zoom, id.x, id.y},
                                   static_cast<std::int64_t>(part.rasters.size()));
        }
        const auto missingExact = !exactChecked || unverified;
        const bool mayFetchReplacement = !refreshing || (part.verifiedExact && part.rasters.empty());
        const bool missing = available && !offline_ && checking && missingExact && mayFetchReplacement;
        part.nextCheck = Clock::now() + sourceRefreshInterval;
        part.phase = missing ? Phase::missing : Phase::done;
        part.retry = failed && !missing;
        part.cachedNoCoverage = cachedNoCoverage;
        part.resourceLimited = resourceLimited;
        if (optionalTypes && !missing) {
            const auto exactPath = rawPath(cache_, source, requested, ".nc");
            const auto matching = std::ranges::find(part.rasters, exactPath, &RegionalReliefRaster::path);
            part.sourceTypesPending = matching != part.rasters.end() &&
                !matching->raster().gebcoTypes && part.sourceTypeAttempts < 2;
        }
        if (checking) part.verifiedExact = etopoVerified;
        skipDuplicateGlobal(*tile);
        publish();
    }
}

} // namespace chart
