/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/screen_layout.hpp"

#include <array>

namespace chart {
namespace {

constexpr bool isMark(LayoutKind kind) {
    return kind == LayoutKind::aid || kind == LayoutKind::symbol;
}

} // namespace

ScreenLayout::ScreenLayout(Bounds screen, std::span<const Bounds> overlays)
    : screen_(screen), columns_(static_cast<std::size_t>((screen.east - screen.west) / 32) + 1),
      buckets_(columns_ * (static_cast<std::size_t>((screen.north - screen.south) / 32) + 1)) {
    for (const auto box : overlays) {
        if (box.valid() && box.intersects(screen_)) insert({box, {}, LayoutKind::none});
    }
}

void ScreenLayout::insert(Occupied footprint) {
    const auto index = occupied_.size();
    occupied_.push_back(footprint);
    visit(footprint.box, [&](auto& entries) {
        entries.push_back(index);
        return false;
    });
}

std::optional<Point> ScreenLayout::place(Bounds pixels, Point anchor, LayoutKind kind, bool movable) {
    if (!pixels.valid() || !pixels.intersects(screen_)) return std::nullopt;
    constexpr double gap = 1.5;
    const Bounds padded{pixels.west - gap, pixels.south - gap, pixels.east + gap, pixels.north + gap};
    const double row = padded.north - padded.south;
    for (const double dy : std::array{0., row, -row, 2 * row, -2 * row}) {
        if (dy != 0 && !movable) break;
        const Bounds box{padded.west, padded.south + dy, padded.east, padded.north + dy};
        if (!box.intersects(screen_) || (dy != 0 && (box.south < screen_.south || box.north > screen_.north))) {
            continue;
        }
        const bool blocked = kind != LayoutKind::aid && visit(box, [&](const auto& entries) {
            return std::ranges::any_of(entries, [&](std::size_t index) {
                const auto& other = occupied_[index];
                // Co-located point glyphs can be components of the same aid.
                if (isMark(kind) && isMark(other.kind) && other.anchor == anchor) return false;
                return box.intersects(other.box);
            });
        });
        if (!blocked) {
            insert({box, anchor, kind});
            return Point{0, dy};
        }
    }
    return std::nullopt;
}

} // namespace chart
