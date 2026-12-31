/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chart_api/chart/drawing.hpp>
#include <chart_api/chart/widgets/shapes.hpp>

#include <algorithm>
#include <span>
#include <string>
#include <utility>

namespace chart::widgets {

// Collects the screen overlays of one widget. They get consecutive ids and are never picked.
class OverlayPainter {
public:
    explicit OverlayPainter(OverlayId first) : first_(first) {}

    void add(OverlayGeometry geometry, const OverlayStyle& style, int z,
             OverlayCollision collision = OverlayCollision::ignore) {
        elements_.push_back({first_ + elements_.size(), std::move(geometry), style,
                             {.pickable = false, .zOrder = z, .collision = collision}});
    }
    void box(const Bounds& area, const OverlayStyle& style, int z, double radius = 0) {
        add(rectangle(area, radius), style, z);
    }
    void text(Point at, std::string value, double width, double size, std::uint32_t ink, int z, bool left = false) {
        add(OverlayAnnotation{at, std::move(value), left, width}, {ink, 0, 1, size}, z);
    }

    [[nodiscard]] std::size_t size() const { return elements_.size(); }
    [[nodiscard]] std::vector<DynamicOverlay> take() { return std::exchange(elements_, {}); }

private:
    OverlayId first_;
    std::vector<DynamicOverlay> elements_;
};

// The consecutive overlay ids that a widget has on screen.
class OverlayBlock {
public:
    explicit OverlayBlock(OverlayId first) : first_(first) {}

    [[nodiscard]] OverlayId first() const { return first_; }
    [[nodiscard]] bool empty() const { return !count_; }
    [[nodiscard]] OverlayPainter painter() const { return OverlayPainter(first_); }

    // The new drawing, and the removal of what the previous one had beyond it.
    [[nodiscard]] OverlayBatch replace(OverlayPainter painter) {
        OverlayBatch batch{painter.take(), {}};
        for (auto i = batch.upsert.size(); i < count_; ++i) batch.remove.push_back(first_ + i);
        count_ = batch.upsert.size();
        return batch;
    }
    [[nodiscard]] OverlayBatch clear() { return replace(painter()); }

    // Never act on a control that the renderer could not show.
    [[nodiscard]] bool missing(std::span<const OverlayId> unavailable) const {
        return std::ranges::any_of(unavailable, [&](OverlayId id) { return id >= first_ && id < first_ + count_; });
    }

private:
    OverlayId first_;
    std::size_t count_{};
};

} // namespace chart::widgets
