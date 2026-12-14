/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "cache/resident_chart_cache.hpp"
#include "core/raster.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <tuple>
#include <utility>

namespace chart {

bool chartMeshCovers(Bounds chartBounds, const std::optional<ChartMeshPage>& page, Bounds viewport) {
    if (!page) return true;
    if (!viewport.valid() || !chartBounds.valid()) return false;
    const auto nearest = std::round((viewport.center().x - chartBounds.center().x) / worldWidth);
    for (const auto copy : {-1, 0, 1}) {
        const auto shift = (nearest + copy) * worldWidth;
        const Bounds overlap{std::max(viewport.west, chartBounds.west + shift),
                             std::max(viewport.south, chartBounds.south),
                             std::min(viewport.east, chartBounds.east + shift),
                             std::min(viewport.north, chartBounds.north)};
        if (!overlap.valid()) continue;
        auto region = page->region;
        const auto pageShift = std::round((overlap.center().x - region.center().x) / worldWidth) * worldWidth;
        region.west += pageShift;
        region.east += pageShift;
        if (!region.contains(overlap)) return false;
    }
    return true;
}

std::size_t residentBytes(const Chart& chart) {
    std::size_t bytes = sizeof(Chart) + chart.tiles.capacity() * sizeof(Tile) + chart.name.capacity() +
        chart.encSource.path.native().capacity() + chart.encSource.fingerprint.capacity() + chart.inventoryId.capacity();
    if (chart.rasterPage) {
        const auto& page = *chart.rasterPage;
        for (const auto& tile : page.tiles) bytes += sizeof(ChartRasterTile) + tile->raster.rgba.capacity();
        return bytes + sizeof(page) + page.raster.rgba.capacity() +
            page.tiles.capacity() * sizeof(std::shared_ptr<const ChartRasterTile>) +
            page.title.capacity() +
            page.producer.capacity() + page.edition.capacity() + page.revision.capacity() +
            page.publicationDate.capacity() + page.notice.capacity() + page.terms.capacity();
    }
    // The atlas is owned by the portrayal compiler and shared across its charts.
    for (const auto& tile : chart.tiles) {
        bytes += tile.vertices.capacity() * sizeof(Vertex) + tile.reliefRanges.capacity() * sizeof(ReliefRange) +
            tile.layoutRanges.capacity() * sizeof(LayoutRange) + tile.featureRanges.capacity() * sizeof(FeatureRange) +
            tile.visibilityControllers.capacity() * sizeof(VisibilityController);
    }
    return bytes;
}

void ResidentChartCache::pin(const std::string& cell) {
    pinned_.insert(cell);
}

void ResidentChartCache::add(const std::string& cell, std::size_t bytes) {
    auto& entry = entries_[cell];
    total_ = total_ - entry.bytes + bytes;
    entry.bytes = bytes;
    if (current_.contains(cell)) entry.shown = sequence_;
}

bool ResidentChartCache::retire(const std::string& cell) {
    const auto entry = entries_.find(cell);
    if (entry == entries_.end()) return false;
    total_ -= entry->second.bytes;
    entries_.erase(entry);
    return true;
}

void ResidentChartCache::show(const std::vector<std::string>& cells, std::span<const std::string> predicted) {
    previous_ = std::move(current_);
    reselect(cells, predicted);
}

void ResidentChartCache::reselect(const std::vector<std::string>& cells, std::span<const std::string> predicted) {
    ++sequence_;
    current_.clear();
    for (std::size_t rank = 0; rank < cells.size(); ++rank) {
        current_.try_emplace(cells[rank], rank);
        if (const auto found = entries_.find(cells[rank]); found != entries_.end()) found->second.shown = sequence_;
    }
    predicted_.clear();
    for (std::size_t rank = 0; rank < predicted.size(); ++rank) predicted_.try_emplace(predicted[rank], rank);
}

std::vector<std::string> ResidentChartCache::evict() {
    std::vector<std::string> retired;
    if (total_ <= budget_) return retired;

    using Rank = std::tuple<unsigned, std::size_t, std::uint64_t, std::string_view>;
    struct Candidate {
        Rank rank;
        decltype(entries_)::iterator entry;
    };
    const auto rankOf = [&](const std::string& cell, const Entry& entry) -> Rank {
        if (const auto current = current_.find(cell); current != current_.end()) return {0, current->second, 0, cell};
        if (const auto next = predicted_.find(cell); next != predicted_.end()) return {1, next->second, 0, cell};
        if (const auto previous = previous_.find(cell); previous != previous_.end()) return {2, previous->second, 0, cell};
        return {3, 0, sequence_ - entry.shown, cell};
    };
    std::vector<Candidate> candidates;
    candidates.reserve(entries_.size());
    std::size_t room = budget_;
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        const auto& [cell, entry] = *it;
        if (pinned_.contains(cell)) room -= std::min(room, entry.bytes);
        else candidates.push_back({rankOf(cell, entry), it});
    }
    std::ranges::sort(candidates, {}, &Candidate::rank);
    for (const auto& candidate : candidates) {
        const auto& [cell, entry] = *candidate.entry;
        if (entry.bytes <= room) {
            room -= entry.bytes;
        } else {
            total_ -= entry.bytes;
            retired.push_back(cell);
            entries_.erase(candidate.entry);
        }
    }
    return retired;
}

std::vector<std::string> ResidentChartCache::evictOffscreen(const std::unordered_set<std::string>& displayed) {
    std::vector<std::string> retired;
    std::erase_if(entries_, [&](const auto& entry) {
        if (current_.contains(entry.first) || pinned_.contains(entry.first) || displayed.contains(entry.first)) return false;
        retired.push_back(entry.first);
        total_ -= entry.second.bytes;
        return true;
    });
    std::ranges::sort(retired);
    return retired;
}

} // namespace chart
