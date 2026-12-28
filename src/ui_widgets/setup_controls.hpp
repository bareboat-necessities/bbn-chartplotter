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
};
struct SetupControls {
    OverlayBlock block{1000};
    OverlayPainter paint{1000};
    double w{}, h{}, left{}, right{}, top{}, bottom{};
    unsigned bg = color(7, 24, 40), card = color(22, 51, 72), ink = color(241, 249, 252), accent = color(70, 226, 199);
    std::vector<Control> controls;
    std::vector<Row> rows;
    int page{}, pages{}, focus = -1;
    bool rtl{};
    void box(Bounds b, unsigned c) { paint.box(b, {0, c, 0}, 1, 8); }
    void label(Bounds b, std::string s, double size = 17, unsigned tint = 0) {
        paint.text(b.center(), std::move(s), b.east - b.west - 10, size, tint ? tint : ink, 5);
    }
    void button(Bounds b, std::string s, Click click, bool active = false) {
        box(b, active ? accent : card);
        label(b, std::move(s), 17, active ? bg : ink);
        if (click)
            controls.push_back({b, std::move(click)});
    }
    void row(std::string s, Click click = {}, bool selected = false) {
        rows.push_back({std::move(s), std::move(click), selected});
    }
    void list(double x, double width) {
        int count = std::max(1, int((bottom - top) / 54));
        pages = std::max(1, (int(rows.size()) + count - 1) / count);
        page = std::clamp(page, 0, pages - 1);
        for (int i = 0; i < count && page * count + i < int(rows.size()); ++i) {
            auto &item = rows[page * count + i];
            double y = top + i * 54;
            Bounds b{x, y, x + width, y + 49};
            if (item.click)
                button(b, item.label, std::move(item.click), item.selected);
            else
                label(b, item.label, 16, item.selected ? accent : ink);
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
        paint.box({x, y, x + width, y + height}, {0, card, 0}, 2, height / 2);
        if (ratio > 0)
            paint.box({x, y, x + std::max(height, width * std::min(1., ratio)), y + height}, {0, tint, 0}, 3,
                      height / 2);
    }
    int paginate(int total, double stride) {
        int count = std::max(1, int((bottom - top) / stride));
        pages = std::max(1, (total + count - 1) / count);
        page = std::clamp(page, 0, pages - 1);
        return count;
    }
    void footer(std::string back, Click prev, std::string next, Click advance) {
        double width = right - left, gap = pages > 1 ? 112 : 8;
        double start = std::min(190., (width - gap) * .42);
        auto place = [&](double x, double span) {
            return rtl ? Bounds{right - x - span, h - 60, right - x, h - 8}
                       : Bounds{left + x, h - 60, left + x + span, h - 8};
        };
        if (prev)
            button(place(0, start), back, prev);
        if (pages > 1) {
            button(place(start + 6, 47), rtl ? "▶" : "◀", [this] { turn(-1); });
            button(place(start + 59, 47), rtl ? "◀" : "▶", [this] { turn(1); });
        }
        if (advance)
            button(place(start + gap, width - start - gap), next, advance, true);
    }
    void begin(Point size) {
        controls.clear();
        rows.clear();
        pages = 1;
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
