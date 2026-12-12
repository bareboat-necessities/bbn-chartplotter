/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/screen_layout.hpp"

#include <array>
#include <tuple>

namespace chart {

ScreenLayout::ScreenLayout(Bounds screen, std::span<const Bounds> overlays) {
    reset(screen, overlays);
}

void ScreenLayout::reset(Bounds screen, std::span<const Bounds> overlays) {
    occupied_.clear();
    bucketEntries_.clear();
    const double width = screen.east - screen.west;
    const double height = screen.north - screen.south;
    if (!screen.valid() || !std::isfinite(width) || !std::isfinite(height)) {
        screen_ = {};
        return;
    }
    screen_ = screen;
    bucketSize_ = 32;
    // Bound bucket storage even for exceptionally large window coordinates.
    constexpr std::size_t maximumBuckets = 1 << 20;
    while ((width / bucketSize_ + 1) * (height / bucketSize_ + 1) > maximumBuckets) bucketSize_ *= 2;
    columns_ = static_cast<std::size_t>(width / bucketSize_) + 1;
    const auto rows = static_cast<std::size_t>(height / bucketSize_) + 1;
    bucketHeads_.assign(columns_ * rows, noEntry);
    for (const auto box : overlays) {
        if (box.valid() && box.intersects(screen_)) insert({box, 0});
    }
}

void ScreenLayout::insert(Occupied footprint) {
    const auto index = occupied_.size();
    occupied_.push_back(footprint);
    visit(footprint.box, [&](std::size_t& head) {
        bucketEntries_.push_back({index, head});
        head = bucketEntries_.size() - 1;
        return false;
    });
}

std::optional<Point> ScreenLayout::place(Bounds pixels, bool movable, bool mandatory, std::uint64_t association) {
    if (!pixels.valid() || !pixels.intersects(screen_)) return std::nullopt;
    constexpr double gap = 1.5;
    const Bounds padded{pixels.west - gap, pixels.south - gap, pixels.east + gap, pixels.north + gap};
    constexpr double compactRow = 12.0;
    const double height = padded.north - padded.south;
    const double row = std::min(compactRow, height);
    // Allow a tall label to clear a whole occupied row after trying closer
    // positions. Leave one pixel between padded boxes, whose edges are inclusive.
    const double fullRow = height + 1.0;
    const std::array offsets{0., row, -row, 2 * row, -2 * row, fullRow, -fullRow, 2 * fullRow, -2 * fullRow};
    const bool tall = fullRow > 2 * compactRow && height <= screen_.north - screen_.south;
    for (const double dy : std::span{offsets}.first(tall ? offsets.size() : 5)) {
        if (dy != 0 && !movable) break;
        const Bounds box{padded.west, padded.south + dy, padded.east, padded.north + dy};
        if (!box.intersects(screen_) || (dy != 0 && (box.south < screen_.south || box.north > screen_.north))) {
            continue;
        }
        const bool blocked = !mandatory && visit(box, [&](std::size_t entry) {
            for (; entry != noEntry; entry = bucketEntries_[entry].next) {
                const auto& other = occupied_[bucketEntries_[entry].occupied];
                if (association != 0 && other.association == association) continue;
                if (box.intersects(other.box)) return true;
            }
            return false;
        });
        if (!blocked) {
            insert({box, association});
            return Point{0, dy};
        }
    }
    return std::nullopt;
}

void SoundingGrid::reset(double projectedMetresPerPixel, double spacingPixels) {
    entries_.clear();
    isolated_.clear();
    std::ranges::fill(buckets_, noEntry);
    if (!std::isfinite(projectedMetresPerPixel) || projectedMetresPerPixel <= 0 ||
        !std::isfinite(spacingPixels) || spacingPixels <= 0) {
        cellSize_ = 0;
        return;
    }
    constexpr int finestLevel = 30;
    const double target = std::clamp(projectedMetresPerPixel * spacingPixels, std::ldexp(worldWidth, -finestLevel),
                                     worldWidth);
    // Hysteresis spans 12% around each boundary between adjacent dyadic levels.
    const double change = std::sqrt(2.0 * 1.12);
    if (target >= cellSize_ / change && target <= cellSize_ * change) return;
    const auto level = static_cast<int>(std::round(std::log2(worldWidth / target)));
    cellSize_ = std::ldexp(worldWidth, -level);
}

std::optional<std::uint64_t> SoundingGrid::cell(Point projected) const {
    if (cellSize_ == 0 || !std::isfinite(projected.x) || !std::isfinite(projected.y) ||
        std::abs(projected.y) > worldWidth) return std::nullopt;
    // Anchor the grid at a fixed meridian away from the antimeridian. Its
    // periodic width makes equivalent world copies address the same cell.
    const double x = std::remainder(projected.x - worldWidth / 6, worldWidth) + worldWidth / 2;
    const auto col = x >= worldWidth ? 0U : static_cast<std::uint32_t>(std::floor(x / cellSize_));
    const auto row = static_cast<std::int32_t>(std::floor(projected.y / cellSize_));
    return static_cast<std::uint64_t>(static_cast<std::uint32_t>(row)) << 32 | col;
}

std::size_t SoundingGrid::bucket(std::uint64_t key) const {
    const auto hash = (key ^ (key >> 33)) * 0xff51afd7ed558ccdULL;
    const auto mask = buckets_.size() - 1;
    auto index = static_cast<std::size_t>(hash ^ (hash >> 33)) & mask;
    while (buckets_[index] != noEntry && entries_[buckets_[index]].cell != key) index = (index + 1) & mask;
    return index;
}

void SoundingGrid::grow() {
    buckets_.assign(buckets_.empty() ? 64 : buckets_.size() * 2, noEntry);
    for (std::size_t i = 0; i < entries_.size(); ++i) buckets_[bucket(entries_[i].cell)] = i;
}

void SoundingGrid::consider(Point projected, double metricDepth, std::uint64_t stableId, std::size_t candidate,
                            bool isolated) {
    const auto key = cell(projected);
    if (!key || !std::isfinite(metricDepth)) return;
    projected.x = std::remainder(projected.x, worldWidth);
    const Observation incoming{projected, metricDepth, stableId, candidate};
    const auto priority = [](const Observation& observation) {
        return std::tuple{observation.depth, observation.stableId, observation.projected.y,
                          observation.projected.x, observation.candidate};
    };
    if (buckets_.empty()) grow();
    auto index = bucket(*key);
    if (buckets_[index] == noEntry) {
        if (entries_.size() == buckets_.size() / 2) {
            grow();
            index = bucket(*key);
        }
        entries_.push_back({*key, incoming});
        buckets_[index] = entries_.size() - 1;
    }
    auto& winner = entries_[buckets_[index]];
    if (priority(incoming) < priority(winner.shoal)) winner.shoal = incoming;
    if (!isolated) return;
    // A producer-evidenced isolated shoal can be significant even when there
    // is a shallower observation nearby. Offer both to collision arbitration.
    if (winner.isolated == noEntry) {
        isolated_.push_back({incoming, std::nullopt});
        winner.isolated = isolated_.size() - 1;
        return;
    }
    auto& shoals = isolated_[winner.isolated];
    if (incoming.candidate == shoals.first.candidate) return;
    if (priority(incoming) < priority(shoals.first)) {
        shoals.second = shoals.first;
        shoals.first = incoming;
    } else if (!shoals.second || priority(incoming) < priority(*shoals.second)) {
        shoals.second = incoming;
    }
}

bool SoundingGrid::selected(Point projected, std::size_t candidate) const {
    const auto key = cell(projected);
    if (!key || buckets_.empty()) return false;
    const auto entry = buckets_[bucket(*key)];
    if (entry == noEntry) return false;
    const auto& winner = entries_[entry];
    if (winner.shoal.candidate == candidate) return true;
    if (winner.isolated == noEntry) return false;
    const auto& shoals = isolated_[winner.isolated];
    if (shoals.first.candidate != winner.shoal.candidate) return shoals.first.candidate == candidate;
    return shoals.second && shoals.second->candidate == candidate;
}

} // namespace chart
