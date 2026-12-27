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
    unsigned bg = color(9, 29, 43), card = color(24, 56, 74), ink = color(241, 249, 252), accent = color(85, 222, 200);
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
    void footer(std::string back, Click prev, std::string next, Click advance) {
        double half = (right - left - 148) / 2;
        auto place = [&](double x, double width) {
            return rtl ? Bounds{right - x - width, h - 64, right - x, h - 8}
                       : Bounds{left + x, h - 64, left + x + width, h - 8};
        };
        if (prev)
            button(place(0, half), back, prev);
        if (pages > 1) {
            button(place(half + 6, 64), rtl ? "▶" : "◀", [this] { turn(-1); });
            button(place(half + 78, 64), rtl ? "◀" : "▶", [this] { turn(1); });
        }
        if (advance)
            button(place(half + 148, half), next, advance, true);
    }
    void begin(Point size) {
        controls.clear();
        rows.clear();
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
