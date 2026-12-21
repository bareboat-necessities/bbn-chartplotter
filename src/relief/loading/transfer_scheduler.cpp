/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/loading/detail.hpp"

namespace chart {

bool ReliefLoader::Impl::ready() const {
    return std::ranges::all_of(visible_, [&](ReliefTile id) {
        const auto& tile = *tiles_.at(id);
        return std::ranges::all_of(tile.parts, [&](const auto& part) {
            return part.phase == Phase::done || (tile.charted && part.phase == Phase::missing);
        });
    });
}

bool ReliefLoader::Impl::finished(const Tile& tile) {
    return std::ranges::all_of(tile.parts, [](const Part& part) {
        return part.phase == Phase::done && !part.retry;
    });
}

void ReliefLoader::Impl::refillDeferred() {
    std::erase_if(ordered_, [&](const auto& tile) {
        if (!tile->deferred || !finished(*tile)) return false;
        tiles_.erase(tile->id);
        return true;
    });
    while (!deferred_.empty() && ordered_.size() < ids_.size() + maxVisible) {
        const auto id = *deferred_.begin();
        deferred_.erase(deferred_.begin());
        auto tile = std::make_shared<Tile>(id, readsSources_);
        tile->deferred = true;
        tiles_.emplace(id, tile);
        ordered_.push_back(std::move(tile));
    }
}

void ReliefLoader::Impl::publish() {
    if (!viewportOnly_) refillDeferred();
    const auto limited = std::ranges::count_if(visible_, [&](ReliefTile id) {
        const auto& tile = *tiles_.at(id);
        return !tile.charted && std::ranges::any_of(tile.parts, &Part::resourceLimited);
    });
    ReliefUpdate result{visible_, ready(), static_cast<std::size_t>(limited), normalized_};
    const bool statusChanged = !status_ || *status_ != result;
    if (statusChanged) {
        status_ = result;
        update_ = std::move(result);
    }
    changed_.notify_all();
    if (wake_ && (statusChanged || terrainInputsDirty_)) wake_();
}

bool ReliefLoader::Impl::mayTransfer(const Tile& tile) const {
    // A coverage proof affects portrayal only in the interactive viewer.
    // Let pending transfers yield to visible chart work without aborting
    // in-flight HTTP requests every time the camera moves.
    if (!viewportOnly_) return charts_ != Activity::visible;
    return !tile.charted && transferMayRun(tile.visible ? Activity::visible : Activity::background, charts_);
}

void ReliefLoader::Impl::prioritizeVisibleTransfers() const {
    for (std::size_t index = 0; index < sources.size(); ++index) {
        bool needsProbe = false, needsDownload = false;
        for (const auto& tile : ordered_) {
            if (!tile->visible || !mayProbe(*tile)) continue;
            const auto phase = tile->parts[index].phase;
            needsProbe |= phase == Phase::unchecked;
            needsDownload |= phase == Phase::missing && mayTransfer(*tile);
        }
        if (!needsProbe && !needsDownload) continue;
        for (const auto& tile : ordered_) {
            auto& job = tile->parts[index];
            if ((job.phase == Phase::loading && (needsProbe || !tile->visible)) ||
                (job.phase == Phase::checking && !tile->visible)) job.stop.request_stop();
        }
    }
}

auto ReliefLoader::Impl::nextPart(std::size_t source, bool retrying) const -> std::shared_ptr<Tile> {
    if (!readsSources_[source]) return {};
    return nextTransfer(retrying, [source](const Tile& tile) -> const Part& { return tile.parts[source]; },
        [&](const Tile& tile) {
            if (!avoidDuplicateGlobal_ || source != sourceIndex(Source::gebco) ||
                tile.parts[source].phase == Phase::unchecked) return true;
            const auto& etopo = tile.parts[sourceIndex(Source::etopo)];
            return etopo.phase != Phase::unchecked && etopo.phase != Phase::checking;
        });
}

auto ReliefLoader::Impl::nextGebcoTypes(std::size_t index) const -> std::shared_ptr<Tile> {
    for (const auto& tile : ordered_) {
        const auto& global = tile->parts[index];
        if (!tile->visible || !mayTransfer(*tile) || global.phase != Phase::done ||
            !global.sourceTypesPending) continue;
        const auto hasMarinePreview = std::ranges::any_of(tile->parts, [](const auto& part) {
            return std::ranges::any_of(part.rasters, [](const auto& raster) {
                return isMarinePreview(raster.raster().nativePreview);
            });
        });
        if (hasMarinePreview) return tile;
    }
    return {};
}

void ReliefLoader::Impl::skipDuplicateGlobal(Tile& tile) const {
    if (!avoidDuplicateGlobal_ || !tile.parts[sourceIndex(Source::etopo)].verifiedExact) return;
    auto& gebco = tile.parts[sourceIndex(Source::gebco)];
    if (gebco.phase == Phase::missing) gebco.phase = Phase::done;
}

} // namespace chart
