#pragma once
#include "overlay_painter.hpp"
#include <functional>
#include <algorithm>

namespace chart::widgets {
using Click = std::function<void()>;
struct Control {
    Bounds area;
    Click click;
};
struct Row {
    std::string label;
    Click click;
    bool selected;
    std::string value;
};
struct SetupColors {
    unsigned bg = color(9, 22, 38), card = color(23, 45, 65), ink = color(242, 248, 255),
             accent = color(70, 224, 201);
};
struct SetupControls : SetupColors {
    OverlayBlock block{1000};
    OverlayPainter paint{1000};
    double w{}, h{}, left{}, right{}, top{}, bottom{};
    std::vector<Control> controls;
    std::vector<Row> rows;
    int page{}, pages = 1, focus = -1;
    bool rtl{};
    bool narrow() const { return w < 560; }
    bool shallow() const { return h < 480; }
    bool compact() const { return narrow() || shallow(); }
    static unsigned blend(unsigned a, unsigned b, int percent) {
        auto channel = [&](int shift) {
            return (((a >> shift) & 255) * (100 - percent) + ((b >> shift) & 255) * percent) / 100;
        };
        return color(channel(0), channel(8), channel(16));
    }
    unsigned muted() const { return blend(bg, ink, 72); }
    unsigned edge() const { return blend(bg, ink, 22); }
    void box(Bounds b, unsigned c) { paint.box(b, {0, c, 0}, 1, 8); }
    void label(Bounds b, std::string s, double size = 17, unsigned tint = 0, bool bold = false, bool start = false) {
        using Style = OverlayAnnotation::Style;
        auto p = b.center();
        if (start && !rtl)
            p.x = b.west + 5;
        paint.add(OverlayAnnotation{p, std::move(s), start && !rtl, b.east - b.west - 10,
                                    bold ? Style::bold : Style::plain}, {tint ? tint : ink, 0, 1, size}, 5);
    }
    void stroke(std::vector<Point> points, unsigned tint, double width = 2) {
        paint.add(OverlayScreenPath{std::move(points), false}, {tint, 0, width}, 4);
    }
    void chevron(Point c, bool next, unsigned tint) {
        double dx = next != rtl ? 3 : -3;
        stroke({{c.x - dx, c.y - 6}, {c.x + dx, c.y}, {c.x - dx, c.y + 6}}, tint);
    }
    void button(Bounds b, std::string s, Click click, bool active = false) {
        box(b, active ? accent : card);
        if (!s.empty())
            label(b, std::move(s), 17, active ? bg : ink, active);
        if (click)
            controls.push_back({b, std::move(click)});
    }
    void field(Bounds b, std::string name, std::string value, Click click, bool selected = false) {
        paint.box(b, {selected ? accent : edge(), selected ? blend(card, accent, 12) : card, 1}, 1, 9);
        auto text = b;
        text.west += rtl && click ? 30 : 9;
        text.east -= !rtl && click ? 30 : 9;
        if (click)
            chevron({rtl ? b.west + 17 : b.east - 17, b.center().y}, true, selected ? accent : muted());
        if (value.empty())
            label(text, std::move(name), 17, selected ? accent : ink, false, true);
        else if (text.east - text.west < 185 || value.size() > (text.east - text.west) / 22 || (!click && compact())) {
            double y = text.center().y;
            label({text.west, y - 20, text.east, y - 2}, std::move(name), 14, muted(), false, true);
            label({text.west, y, text.east, y + 20}, std::move(value), 16, selected ? accent : ink, false, true);
        } else {
            const double split = text.center().x;
            auto first = text, second = text;
            (rtl ? first.west : first.east) = split;
            (rtl ? second.east : second.west) = split;
            label(first, std::move(name), 16, muted(), false, true);
            label(second, std::move(value), 17, selected ? accent : ink, true);
        }
        if (click)
            controls.push_back({b, std::move(click)});
    }
    void row(std::string s, Click click = {}, bool selected = false, std::string value = {}) {
        rows.push_back({std::move(s), std::move(click), selected, std::move(value)});
    }
    void list(double x, double width, int cols = 1) {
        int lines = std::max(1, int((bottom - top + 6) / 54));
        double pitch = std::min(68., (bottom - top + 6) / lines);
        // On phones, keep paging separate from the primary actions.
        if (narrow() && lines > 1 && int(rows.size()) > lines * cols) {
            raisedPager = true;
            --lines;
        }
        int count = lines * cols;
        pages = std::max(1, (int(rows.size()) + count - 1) / count);
        page = std::clamp(page, 0, pages - 1);
        double dx = (width + 8) / cols;
        for (int i = 0; i < count && page * count + i < int(rows.size()); ++i) {
            auto &item = rows[page * count + i];
            double y = top + i / cols * pitch;
            double start = x + (rtl ? cols - 1 - i % cols : i % cols) * dx;
            Bounds b{start, y, start + dx - 8, y + pitch - 6};
            if (item.click || !item.value.empty())
                field(b, item.label, item.value, std::move(item.click), item.selected);
            else
                label(b, item.label, 16, item.selected ? accent : muted(), item.selected, true);
        }
    }
    void turn(int dir) {
        page = std::clamp(page + dir, 0, pages - 1);
        focus = -1;
    }
    void text(double x, double y, double width, std::string value, double size = 16, unsigned tint = 0) {
        paint.text({x, y}, std::move(value), width, size, tint ? tint : ink, 5, true);
    }
    void icon(Point center, std::string name, double size, unsigned tint) {
        paint.add(OverlayAnnotation{center, std::move(name), false, 0, OverlayAnnotation::Style::openBridge},
                  {tint, 0, 1, size}, 5);
    }
    void bar(double x, double y, double width, double ratio, unsigned tint, double height = 6) {
        paint.box({x, y, x + width, y + height}, {0, edge(), 0}, 2, height / 2);
        if (ratio > 0)
            paint.box({x, y, x + std::max(height, width * std::min(1., ratio)), y + height}, {0, tint, 0}, 3,
                      height / 2);
    }
    bool raisedPager{};
    void footer(std::string back, Click prev, std::string next, Click advance, std::string skip = {}, Click bypass = {}) {
        const double width = right - left;
        bool inlinePager = pages > 1 && !raisedPager;
        auto place = [&](double x, double length) {
            double start = rtl ? right - x - length : left + x;
            return Bounds{start, h - 60, start + length, h - 8};
        };
        double backWidth = std::min(144., (width - (inlinePager ? 112 : 8)) * .40);
        double nextWidth = std::min(208., width - backWidth - (inlinePager ? 112 : 8));
        if (bypass && pages == 1) {
            backWidth = std::min(backWidth, width * .27);
            nextWidth = std::min(nextWidth, width * .30);
            auto b = place(backWidth + 4, width - backWidth - nextWidth - 8);
            label(b, skip, 16, accent, true);
            controls.push_back({b, std::move(bypass)});
        }
        if (prev) {
            auto b = place(0, backWidth);
            paint.box(b, {edge(), bg, 2}, 1, 9);
            label(b, back, 17);
            controls.push_back({b, std::move(prev)});
        }
        if (pages > 1) {
            bool showCount = raisedPager || width - backWidth - nextWidth >= 168;
            double center = raisedPager ? width / 2 : (width + backWidth - nextWidth) / 2;
            auto pager = [&](double offset, double length) {
                auto b = place(center + offset - length / 2, length);
                if (raisedPager) {
                    b.south = bottom - 46;
                    b.north = bottom;
                }
                return b;
            };
            for (int dir : {-1, 1}) {
                auto b = pager(dir * (showCount ? 57 : 26), 46);
                bool enabled = page + dir >= 0 && page + dir < pages;
                box(b, card);
                chevron(b.center(), dir > 0, enabled ? ink : edge());
                if (enabled)
                    controls.push_back({b, [this, dir] { turn(dir); }});
            }
            if (showCount)
                label(pager(0, 66), std::to_string(page + 1) + "/" + std::to_string(pages), 15);
        }
        if (advance)
            button(place(width - nextWidth, nextWidth), next, std::move(advance), true);
    }
    void begin(Point size) {
        controls.clear();
        rows.clear();
        pages = 1;
        raisedPager = false;
        paint = block.painter();
        w = size.x;
        h = size.y;
        left = std::max(10., (w - 1000) / 2);
        right = w - left;
        top = 78;
        bottom = h - 72;
        paint.box({0, 0, w, h}, {0, bg, 0}, 0);
    }
    void activate(Point p) {
        for (auto &c : controls)
            if (contains(c.area, p)) {
                auto call = c.click;
                focus = -1;
                call();
                return;
            }
    }
};
} // namespace chart::widgets
