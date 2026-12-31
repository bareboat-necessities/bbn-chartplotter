#pragma once
#include <chart_api/chart/widgets/setup_controls.hpp>
#include <chart_api/chart/palette.hpp>
#include <format>
#include <optional>

namespace chart::app::setup {
using widgets::fitText;
using widgets::textWidth;

inline widgets::SetupColors panelTheme(ChartPalette palette) {
    widgets::SetupColors c;
    if (palette == ChartPalette::night) {
        // One dim red hue at night. Icons and words tell the cards apart.
        c.bg = color(32, 14, 21);
        c.card = color(60, 29, 34);
        c.accent = color(244, 126, 99);
        c.ink = color(237, 167, 146);
        c.sky = c.amber = c.coral = c.violet = color(222, 140, 116);
        c.sea = color(48, 21, 27);
        c.land = color(116, 62, 54);
    } else if (palette == ChartPalette::dusk) {
        c.bg = color(14, 21, 35);
        c.card = color(28, 41, 58);
        c.ink = color(239, 212, 183);
        c.accent = color(136, 186, 185);
        c.sky = color(122, 164, 200);
        c.amber = color(214, 166, 104);
        c.coral = color(208, 126, 106);
        c.violet = color(158, 146, 200);
        c.sea = color(30, 56, 80);
        c.land = color(150, 134, 100);
    }
    return c;
}

// The frame that every setup page shares: a way back, a title, the steps as
// pictures, one message at most and one main action.
struct PackControls : widgets::SetupControls {
    struct Step {
        std::string icon;
        bool done{};
        widgets::Click click{};
    };
    Bounds foot{};
    widgets::Click confirm; // What Enter does while nothing has the focus.

    bool split() const { return !narrow(); }
    // Lay out from left to right, then flip for Arabic and Persian.
    Bounds mirror(Bounds b) const {
        return rtl ? Bounds{left + right - b.east, b.south, left + right - b.west, b.north} : b;
    }

    void start(Point size) {
        begin(size);
        confirm = {};
        top = 10;
        bottom = h - 10;
        const double height = shallow() ? 48 : 54;
        foot = {left, h - height - 8, right, h - 8};
    }

    void header(const std::string &title, widgets::Click back, bool close, const std::vector<Step> &stages = {},
                int current = 0) {
        const double y = shallow() ? 27 : 32, side = 44;
        double from = left, to = right;
        if (back) {
            const auto b = mirror({left, y - side / 2, left + side, y + side / 2});
            paint.box(b, {edge(), card, 1}, 1, side / 2);
            icon(b.center(), close ? "close-google" : rtl ? "arrow-right-google" : "arrow-left-google", 24, ink);
            press(b, std::move(back));
            from += side + 12;
        }
        top = y + side / 2 + 8;
        const bool stacked = !stages.empty() && (narrow() || to - from < 66 * stages.size() + 220);
        if (!stages.empty()) {
            const int n = int(stages.size());
            const double pitch = stacked ? (to - from) / n : 66, radius = 18;
            const double first = to - pitch * n;
            for (int i = 0; i < n; ++i) {
                const auto &stage = stages[i];
                const auto b = mirror({first + pitch * i, y - side / 2, first + pitch * (i + 1), y + side / 2});
                const auto c = b.center();
                const bool here = i == current;
                if (i + 1 < n) {
                    const double x = first + pitch * (i + 1), gap = pitch / 2 - radius - 4;
                    const auto link = mirror({x - gap, y - 1.5, x + gap, y + 1.5});
                    paint.box(link, {0, stage.done ? accent : edge(), 0}, 1, 1.5);
                }
                paint.box({c.x - radius, c.y - radius, c.x + radius, c.y + radius},
                          {here || stage.done ? accent : edge(), here ? accent : card, 1.5}, 2, radius);
                icon(c, stage.icon, 23, here ? bg : stage.done ? accent : muted());
                press(b, stage.click);
            }
            if (!stacked)
                to = first - 8;
        }
        if (stacked) {
            label(mirror({left, top - 4, right, top + 28}), title, 21, ink, true, true);
            top += 34;
        } else
            label(mirror({from, y - 24, to, y + 24}), title, 22, ink, true, true);
    }

    // The only place for an error or a note.
    void banner(const std::string &text, bool warn = true) {
        if (text.empty())
            return;
        const unsigned tint = warn ? amber : sky;
        const double height = fitText(text, right - left - 60, 40, 16, 14).lines.size() > 1 ? 52 : 38;
        const Bounds b{left, top, right, top + height};
        paint.box(b, {tint, blend(card, tint, 14), 1}, 1, 10);
        icon(mirror({left, top, left + 46, b.north}).center(), warn ? "warning-google" : "info", 24, tint);
        label(mirror({left + 46, top, right - 8, b.north}), text, 16, ink, false, true);
        top = b.north + 8;
    }

    // Keep the content above the main action.
    void reserve() { bottom = foot.south - 8; }

    // The main action sits at the thumb. The space beside it is for a summary.
    Bounds footer(const std::string &text, const std::string &symbol, widgets::Click click, double beside = 0) {
        reserve();
        Bounds b = foot;
        b.west = split() ? std::max(left + beside, right - std::clamp((right - left) * .46, 260., 400.)) : left + beside;
        const Bounds rest = mirror({left, foot.south, b.west - 8, foot.north});
        confirm = click;
        const bool onward = symbol == "arrow-right-google";
        primary(mirror(b), text, onward && rtl ? "arrow-left-google" : symbol, std::move(click));
        return rest;
    }

    void mark(Point c, bool checked, unsigned tint, const std::string &text = {}) {
        const double r = 14;
        paint.box({c.x - r, c.y - r, c.x + r, c.y + r}, {checked ? tint : muted(), checked ? tint : bg, 1.5}, 5, r);
        if (checked)
            stroke({{c.x - 6, c.y}, {c.x - 2, c.y + 5}, {c.x + 7, c.y - 5}}, bg, 2.6, 6);
        else
            label({c.x - r - 4, c.y - 10, c.x + r + 4, c.y + 10}, text, 14, ink, true);
    }

    // A picture and a list side by side, or one above the other on a phone.
    std::pair<Bounds, Bounds> panes(double share, double portraitHeight) const {
        Bounds side{left, top, right, bottom}, body = side;
        if (split()) {
            side.east = left + (right - left) * share;
            body.west = side.east + 14;
            return {mirror(side), mirror(body)};
        }
        side.north = top + portraitHeight;
        body.south = side.north + 8;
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
