/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/screen_layout.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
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

void ScreenLayout::reserve(Bounds pixels, std::uint64_t association) {
    if (pixels.valid() && pixels.intersects(screen_)) insert({pixels, association});
}

double ScreenLayout::overlapFraction(Bounds pixels, std::uint64_t association) {
    const double width = pixels.east - pixels.west;
    const double height = pixels.north - pixels.south;
    if (!pixels.valid() || !pixels.intersects(screen_) || !std::isfinite(width) || !std::isfinite(height) ||
        width <= 0 || height <= 0) return 0;

    constexpr double maximumOverlap = 0.5;
    double fraction = 0;
    visitOverlaps(pixels, [&](const Occupied& other) {
        if (other.association == association) return false;
        const double horizontal = std::min(pixels.east, other.box.east) - std::max(pixels.west, other.box.west);
        const double vertical = std::min(pixels.north, other.box.north) - std::max(pixels.south, other.box.south);
        fraction = std::max(fraction, std::min(horizontal / width, vertical / height));
        return fraction >= maximumOverlap;
    });
    return std::min(fraction, maximumOverlap);
}

std::optional<Point> ScreenLayout::place(Bounds pixels, bool movable, bool mandatory, std::uint64_t association,
                                         bool body, LayoutRole role, float rank) {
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
    // Neighboring hazards can be far apart on the ground, so slight contact is
    // fine. Compare the width and height that both symbols share, without their
    // padding, with those of the smaller one. Comparing areas instead leaves
    // stacks of symbols that are hard to tell apart.
    constexpr double coveredShare = 0.25;
    const auto covers = [&](const Bounds& a, const Bounds& b) {
        const auto axis = [&](double low, double high, double otherLow, double otherHigh) {
            const double shared = std::min(high, otherHigh) - std::max(low, otherLow) - 2 * gap;
            return shared > coveredShare * (std::min(high - low, otherHigh - otherLow) - 2 * gap);
        };
        return axis(a.west, a.east, b.west, b.east) && axis(a.south, a.north, b.south, b.north);
    };
    for (const double dy : std::span{offsets}.first(tall ? offsets.size() : 5)) {
        if (dy != 0 && !movable) break;
        const Bounds box{padded.west, padded.south + dy, padded.east, padded.north + dy};
        if (!box.intersects(screen_) || (dy != 0 && (box.south < screen_.south || box.north > screen_.north))) {
            continue;
        }
        const bool blocked = !mandatory && visitOverlaps(box, [&](const Occupied& other) {
            using enum LayoutRole;
            if (role == navigationAid && other.role != navigationAid) return false;
            if (role == hazard && other.role == hazard && other.rank > rank) return false;
            if (role == hazard && other.body && !covers(box, other.box)) return false;
            if (role == hazardDepth && (other.role == navigationAid || other.role == hazard)) return false;
            return !other.body || association == 0 || other.association != association;
        });
        if (!blocked) {
            insert({box, association, body, role, rank});
            return Point{0, dy};
        }
    }
    return std::nullopt;
}

double soundingSpacingPixels(double groundMpp, const VisibilitySettings& settings) {
    constexpr double closeGroundMpp = 2.0;
    constexpr double midGroundMpp = 14.0;
    // Start thinning sooner in general-use views while retaining close detail.
    const double progress = std::clamp((groundMpp - closeGroundMpp) / (midGroundMpp - closeGroundMpp), 0.0, 1.0);
    const double extraSpacing = settings.mode == DeclutterMode::full ? 0.0 : 18.0 * progress;
    const double spacing = std::clamp(17.0 + 8 * std::log2(1 + groundMpp / 2) + extraSpacing, 17.0, 65.0);
    const double density = std::isfinite(settings.soundingDensity)
        ? std::clamp(static_cast<double>(settings.soundingDensity), 0.25, 2.0) : 1.0;
    const double modeFactor = settings.mode == DeclutterMode::overview ? 1.55 :
                              settings.mode == DeclutterMode::full ? 0.70 : 1.0;
    return spacing * modeFactor / density;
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

std::vector<float> lightFigureScales(std::span<const Point> lights, std::size_t count, double groundMpp) {
    // Approach and harbour views keep every sector at its catalogue size. The
    // smallest size falls from there to a coastal view of 100 m per pixel.
    constexpr double fullSizeMpp = 12.5, crowdedMpp = 100, smallestPixels = 16;
    constexpr double radiusPerSpacing = 0.3;
    // Separate records of one light can lie slightly apart. A ground distance
    // keeps two lights apart, or together, at every zoom.
    constexpr double sameLightMetres = 25;
    static_assert(lightCrowdingPixels * radiusPerSpacing >= lightRingPixels);
    std::vector<float> scales(count, 1);
    if (!(groundMpp > fullSizeMpp)) return scales;
    const auto crowding = std::min(std::log2(groundMpp / fullSizeMpp) / std::log2(crowdedMpp / fullSizeMpp), 1.0);
    const auto minimum = std::lerp(lightRingPixels, smallestPixels, crowding);

    std::vector<std::size_t> order(lights.size());
    std::iota(order.begin(), order.end(), std::size_t{});
    std::ranges::sort(order, {}, [&](std::size_t i) { return lights[i].x; });
    for (std::size_t place = 0; place < order.size(); ++place) {
        if (order[place] >= count) continue;
        const auto light = lights[order[place]];
        auto nearest = lightCrowdingPixels;
        // Returns whether lights further along the axis can still be nearer.
        const auto consider = [&](Point other) {
            if (std::abs(other.x - light.x) >= nearest) return false;
            const auto distance = std::hypot(other.x - light.x, other.y - light.y);
            if (distance * groundMpp > sameLightMetres) nearest = std::min(nearest, distance);
            return true;
        };
        for (auto i = place; i > 0 && consider(lights[order[i - 1]]);) --i;
        for (auto i = place + 1; i < order.size() && consider(lights[order[i]]);) ++i;
        scales[order[place]] = static_cast<float>(
            std::clamp(nearest * radiusPerSpacing, minimum, lightRingPixels) / lightRingPixels);
    }
    return scales;
}

} // namespace chart
