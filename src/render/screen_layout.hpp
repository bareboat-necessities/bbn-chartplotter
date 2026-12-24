/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/navigation.hpp"
#include "core/scale_visibility.hpp"

#include <span>

namespace chart {

// Values match chart.vert. Bit 1 is reserved for pre-resolved colors.
enum class ChartOffsets : std::uint32_t { standard = 0, upright = 1, line = 4 };

constexpr ChartOffsets chartOffsets(ChartLayer layer, bool upright) {
    if (layer == ChartLayer::contours) return ChartOffsets::line;
    return upright ? ChartOffsets::upright : ChartOffsets::standard;
}

inline Point annotationPixel(const Vertex& vertex, Point origin, const View& view, ViewBasis basis,
                             ChartOffsets mode = ChartOffsets::standard, float glyphScale = 1) {
    const Point world{origin.x + vertex.x - view.center.x, origin.y + vertex.y - view.center.y};
    const double worldScale = std::abs(vertex.offsetScale) / view.metersPerPixel;
    const bool figure = isDisplayFigure(vertex);
    const double scale = vertex.offsetScale == 0 ? 1 :
        vertex.offsetScale < 0 ? std::clamp(worldScale, figure ? double{vertex.v} : 0.0, 1.0) : worldScale;
    const double glyphOffsetScale = scale * glyphScale;
    Point offset{vertex.offsetX * glyphOffsetScale, vertex.offsetY * glyphOffsetScale};
    const auto dot = [](Point a, Point b) { return a.x * b.x + a.y * b.y; };
    // Match chart.vert in logical pixels, with positive Y up.
    const bool pen = vertex.u < 0 && vertex.offsetScale < 0 && !figure;
    const bool rotateOffset = pen || figure || mode == ChartOffsets::line ||
        (mode != ChartOffsets::upright && (vertex.u < 0 || vertex.offsetScale > 0));
    if (rotateOffset) {
        const auto projected = Point{dot(offset, basis.horizontal), dot(offset, basis.vertical)};
        if (pen) {
            const Point normal{projected.x, projected.y / dot(basis.vertical, basis.vertical)};
            const auto factor = std::hypot(offset.x, offset.y) / std::max(std::hypot(normal.x, normal.y), 1e-12);
            offset = {normal.x * factor, normal.y * factor};
        } else {
            offset = projected;
        }
    }
    return {dot(world, basis.horizontal) / view.metersPerPixel + offset.x,
            dot(world, basis.vertical) / view.metersPerPixel + offset.y};
}

// Enlarged symbols reach further beyond the edge of the screen.
[[nodiscard]] inline double symbolMargin(double symbolScale) {
    return chartSymbolMarginPixels * std::max(1., symbolScale);
}

// The catalogue draws the ring of a major light with a radius of 26 mm.
inline constexpr double lightRingPixels = 98.0;
// Lights further apart than this never affect each other's rings.
inline constexpr double lightCrowdingPixels = 330.0;

// Largest size, relative to the catalogue, of the ring and sectors of each
// light. Positions are in logical pixels. On wider views a light close to
// another gets a smaller ring, so that crowded coasts stay legible, while an
// isolated light keeps its full ring. Sizes change continuously with the zoom.
// Only the first count lights get a size. The others are their neighbours.
[[nodiscard]] std::vector<float> lightFigureScales(std::span<const Point> lights, std::size_t count, double groundMpp);

// Navigation aids yield only to other aids. A hazard yields to another symbol
// only when it covers a real share of it, and never to a less dangerous hazard:
// ranks compare them, and lower is more dangerous. A hazard's depth readout may
// cross aids and hazards, so showing one never hides the other.
enum class LayoutRole : std::uint8_t { annotation, navigationAid, hazard, hazardDepth };

// All bounds and offsets are in logical pixels relative to the view center.
class ScreenLayout {
public:
    ScreenLayout() = default;
    explicit ScreenLayout(Bounds screen, std::span<const Bounds> overlays = {});
    void reset(Bounds screen, std::span<const Bounds> overlays = {});

    // Exact footprint checks for anchored marks. No placement gap is added.
    void reserve(Bounds pixels, std::uint64_t association);
    [[nodiscard]] double overlapFraction(Bounds pixels, std::uint64_t association);

    // Callers offer groups from highest to lowest collision priority. Only
    // required portrayals bypass collisions. A nonzero association lets a
    // dependent mark overlap its own body while still avoiding sibling marks.
    [[nodiscard]] std::optional<Point> place(Bounds pixels, bool movable = false, bool mandatory = false,
                                             std::uint64_t association = 0, bool body = false,
                                             LayoutRole role = LayoutRole::annotation, float rank = 0);

private:
    static constexpr std::size_t noEntry = std::numeric_limits<std::size_t>::max();
    struct Occupied {
        Bounds box;
        std::uint64_t association;
        bool body{};
        LayoutRole role{};
        float rank{};
    };
    struct BucketEntry {
        std::size_t occupied;
        std::size_t next;
    };

    template<class Visit>
    bool visit(Bounds box, Visit&& function) {
        const auto col = [&](double x) {
            return static_cast<std::size_t>((std::clamp(x, screen_.west, screen_.east) - screen_.west) / bucketSize_);
        };
        const auto row = [&](double y) {
            return static_cast<std::size_t>((std::clamp(y, screen_.south, screen_.north) - screen_.south) / bucketSize_);
        };
        for (auto y = row(box.south), end = row(box.north); y <= end; ++y) {
            for (auto x = col(box.west), last = col(box.east); x <= last; ++x) {
                if (function(bucketHeads_[y * columns_ + x])) return true;
            }
        }
        return false;
    }

    template<class Visit>
    bool visitOverlaps(Bounds box, Visit&& function) {
        return visit(box, [&](std::size_t entry) {
            for (; entry != noEntry; entry = bucketEntries_[entry].next) {
                const auto& other = occupied_[bucketEntries_[entry].occupied];
                if (box.intersects(other.box) && function(other)) return true;
            }
            return false;
        });
    }

    void insert(Occupied footprint);

    Bounds screen_;
    double bucketSize_{32};
    std::size_t columns_{};
    std::vector<std::size_t> bucketHeads_;
    std::vector<BucketEntry> bucketEntries_;
    std::vector<Occupied> occupied_;
};

[[nodiscard]] double soundingSpacingPixels(double groundMpp, const VisibilitySettings& settings);

// Choose the least depth and an additional producer-identified shoal, when
// present, in nested geographic cells. Finer cells reveal more observations
// independent of the view's center and bearing. Supply only eligible points.
class SoundingGrid {
public:
    void reset(double projectedMetresPerPixel, double spacingPixels);
    void consider(Point projected, double metricDepth, std::uint64_t stableId, std::size_t candidate,
                  bool isolated = false);
    [[nodiscard]] bool selected(Point projected, std::size_t candidate) const;

private:
    static constexpr std::size_t noEntry = std::numeric_limits<std::size_t>::max();
    struct Observation {
        Point projected;
        double depth;
        std::uint64_t stableId;
        std::size_t candidate;
    };
    struct Entry {
        std::uint64_t cell;
        Observation shoal;
        std::size_t isolated{noEntry};
    };
    struct IsolatedCandidates {
        Observation first;
        std::optional<Observation> second;
    };

    [[nodiscard]] std::optional<std::uint64_t> cell(Point projected) const;
    [[nodiscard]] std::size_t bucket(std::uint64_t key) const;
    void grow();

    double cellSize_{};
    std::vector<Entry> entries_;
    std::vector<IsolatedCandidates> isolated_;
    std::vector<std::size_t> buckets_;
};

} // namespace chart
