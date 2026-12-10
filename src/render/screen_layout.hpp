/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/navigation.hpp"

#include <span>

namespace chart {

inline Point annotationPixel(const Vertex& vertex, Point origin, const View& view, ViewBasis basis,
                             bool uprightOffsets = false) {
    const Point world{origin.x + vertex.x - view.center.x, origin.y + vertex.y - view.center.y};
    const double worldScale = std::abs(vertex.offsetScale) / view.metersPerPixel;
    const double scale = vertex.offsetScale == 0 ? 1 :
        vertex.offsetScale < 0 ? std::min(1.0, worldScale) : worldScale;
    const Point offset{vertex.offsetX * scale, vertex.offsetY * scale};
    const auto dot = [](Point a, Point b) { return a.x * b.x + a.y * b.y; };
    // Match chart.vert in logical pixels, with positive Y up.
    const bool rotateOffset = !uprightOffsets && (vertex.u < 0 || vertex.offsetScale > 0);
    return {dot(world, basis.horizontal) / view.metersPerPixel +
                (rotateOffset ? dot(offset, basis.horizontal) : offset.x),
            dot(world, basis.vertical) / view.metersPerPixel +
                (rotateOffset ? dot(offset, basis.vertical) : offset.y)};
}

// All bounds and offsets are in logical pixels relative to the view center.
class ScreenLayout {
public:
    explicit ScreenLayout(Bounds screen, std::span<const Bounds> overlays = {});

    [[nodiscard]] std::optional<Point> place(Bounds pixels, Point anchor, LayoutKind kind, bool movable = false);

private:
    struct Occupied {
        Bounds box;
        Point anchor;
        LayoutKind kind;
    };

    template<class Visit>
    bool visit(Bounds box, Visit&& function) {
        constexpr double bucketSize = 32;
        const auto col = [&](double x) {
            return static_cast<std::size_t>((std::clamp(x, screen_.west, screen_.east) - screen_.west) / bucketSize);
        };
        const auto row = [&](double y) {
            return static_cast<std::size_t>((std::clamp(y, screen_.south, screen_.north) - screen_.south) / bucketSize);
        };
        for (auto y = row(box.south), end = row(box.north); y <= end; ++y) {
            for (auto x = col(box.west), last = col(box.east); x <= last; ++x) {
                if (function(buckets_[y * columns_ + x])) return true;
            }
        }
        return false;
    }

    void insert(Occupied footprint);

    Bounds screen_;
    std::size_t columns_;
    std::vector<std::vector<std::size_t>> buckets_;
    std::vector<Occupied> occupied_;
};

} // namespace chart
