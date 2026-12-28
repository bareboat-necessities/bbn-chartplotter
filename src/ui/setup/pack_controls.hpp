#pragma once
#include "../../ui_widgets/setup_controls.hpp"
#include <chart_api/chart/text_layout.hpp>
#include <format>
#include <optional>

namespace chart::app::setup {
struct PackControls : widgets::SetupControls {
    bool split() const { return right - left >= 600; }

    void panel(Bounds b, bool active = false) {
        paint.box(b, {active ? accent : edge(), active ? blend(card, accent, 11) : card, 1}, 1, 10);
    }

    void mark(Point c, bool checked) {
        paint.box({c.x - 10, c.y - 10, c.x + 10, c.y + 10},
                  {checked ? accent : muted(), checked ? accent : bg, 1.5}, 2, 5);
        if (checked)
            stroke({{c.x - 6, c.y}, {c.x - 2, c.y + 4}, {c.x + 6, c.y - 5}}, bg, 2.5);
    }

    void cartIcon(Point c) {
        auto [x, y] = c;
        stroke({{x - 15, y - 13}, {x - 10, y - 13}, {x - 6, y + 5}, {x + 9, y + 5},
                {x + 13, y - 7}, {x - 8, y - 7}}, accent, 2.3);
        for (auto dx : {-4, 7})
            paint.box({x + dx - 2, y + 9, x + dx + 2, y + 13}, {0, accent, 0}, 3, 2);
    }

    void packTitle(Bounds &body, const std::string &name, std::string action = {}, widgets::Click click = {}) {
        double height = h < 480 ? 44 : 50;
        Bounds b{body.west, body.south, body.east, body.south + height};
        if (click) {
            double width = std::min(146., (b.east - b.west) * .42);
            Bounds key{b.east - width, b.south, b.east, b.north};
            panel(key);
            label(key, action, 16, accent, true);
            controls.push_back({key, std::move(click)});
            b.east = key.west - 6;
        }
        label(b, name, split() ? 23 : 20, ink, true, true);
        body.south += height + 6;
    }

    // Keep paging controls out of the pack list and off the primary action on phones.
    template<class Draw>
    void tiles(Bounds b, int total, int cols, double minimum, double maximum, Draw draw) {
        constexpr double gap = 6;
        double height = b.north - b.south + gap;
        int lines = std::max(1, int(height / (minimum + gap)));
        if (!split() && total > lines * cols && height >= 52 + minimum + gap) {
            raisedPager = true;
            height -= 52;
            lines = std::max(1, int(height / (minimum + gap)));
        }
        lines = std::min(lines, std::max(1, (total + cols - 1) / cols));
        int count = lines * cols;
        pages = std::max(1, (total + count - 1) / count);
        page = std::clamp(page, 0, pages - 1);
        double dx = (b.east - b.west + gap) / cols, dy = std::min(maximum + gap, height / lines);
        for (int i = 0; i < count && page * count + i < total; ++i) {
            double x = b.west + (rtl ? cols - 1 - i % cols : i % cols) * dx;
            double y = b.south + i / cols * dy;
            draw(Bounds{x, y, x + dx - gap, y + dy - gap}, page * count + i);
        }
    }

    std::pair<Bounds, Bounds> panes(double portraitHeight) const {
        Bounds side{left, top, right, bottom}, body = side;
        if (split()) {
            side.east = left + (right - left) * .35;
            body.west = side.east + 16;
        } else {
            side.north = top + portraitHeight;
            body.south = side.north + 8;
        }
        return {side, body};
    }

    void ring(Point c, double radius, std::optional<double> ratio, unsigned tint,
              std::optional<double> phase = {}) {
        auto arc = [&](double value, unsigned color, double start = 0.) {
            std::vector<Point> points;
            int n = std::max(1, int(96 * value));
            for (int i = 0; i <= n; ++i)
                points.push_back(widgets::polar(c, start + value * 360 * i / n, radius));
            stroke(std::move(points), color, std::min(10., radius * .16));
        };
        arc(1, edge());
        if (ratio && *ratio > 0)
            arc(*ratio, tint);
        // Activity and measured completion are independent. A slow flush
        // can move the highlight but never the percentage.
        if (phase)
            arc(ratio ? .035 : .21, ratio ? ink : tint, *phase);
        if (ratio)
            label({c.x - radius, c.y - 22, c.x + radius, c.y + 22}, std::format("{}%", int(*ratio * 100)),
                  std::min(34., radius * .48), ink, true);
    }
};
} // namespace chart::app::setup
