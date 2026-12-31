#pragma once
#include <chart_api/chart/widgets/overlay_painter.hpp>
#include <chart_api/chart/widgets/panel_colors.hpp>
#include <chart_api/chart/text_layout.hpp>
#include <functional>
#include <algorithm>
#include <cmath>

namespace chart::widgets {
using Click = std::function<void()>;
struct Control {
    Bounds area;
    Click click;
    std::function<void(Point)> at{}; // For a picture where the place matters.
};
struct Row {
    std::string label;
    Click click;
    bool selected{};
    std::string value{};
    std::string icon{};
    unsigned hue{};
};
struct SetupColors {
    unsigned bg = color(9, 22, 38), card = color(22, 43, 64), ink = color(242, 248, 255),
             accent = color(70, 224, 201), sky = color(96, 190, 255), amber = color(255, 188, 92),
             coral = color(255, 128, 104), violet = color(178, 160, 255), sea = color(27, 74, 108),
             land = color(208, 190, 132);
};
// Touch-sized building blocks. An icon and a color carry the meaning where they can,
// and every card that looks like a button is one.
struct SetupControls : SetupColors {
    OverlayBlock block{1000};
    OverlayPainter paint{1000};
    double w{}, h{}, left{}, right{}, top{}, bottom{};
    std::vector<Control> controls;
    std::vector<Row> rows;
    int page{}, pages = 1, focus = -1;
    bool rtl{};
    bool narrow() const { return w < 560; }
    bool shallow() const { return h < 440; }
    static unsigned blend(unsigned a, unsigned b, int percent) {
        auto channel = [&](int shift) {
            return (((a >> shift) & 255) * (100 - percent) + ((b >> shift) & 255) * percent) / 100;
        };
        return color(channel(0), channel(8), channel(16));
    }
    unsigned muted() const { return blend(bg, ink, 70); }
    unsigned edge() const { return blend(bg, ink, 20); }
    static double wide(const Bounds &b) { return b.east - b.west; }
    static double tall(const Bounds &b) { return b.north - b.south; }

    // Text wraps at its own size. It is never squeezed to fit.
    void label(Bounds b, const std::string &s, double size = 17, unsigned tint = 0, bool bold = false,
               bool start = false) {
        if (s.empty())
            return;
        using Style = OverlayAnnotation::Style;
        const double width = std::max(8., wide(b) - 8);
        const auto fitted = fitText(s, width, tall(b), size, std::max(13., std::floor(size * .82)), bold);
        const double line = fitted.size * textPitch;
        double y = b.center().y - line * (double(fitted.lines.size()) - 1) / 2;
        for (const auto &part : fitted.lines) {
            const double length = textWidth(part, fitted.size, bold);
            const double x = !start ? b.center().x : rtl ? b.east - 4 - length : b.west + 4;
            paint.add(OverlayAnnotation{{x, y}, part, start, length + 8, bold ? Style::bold : Style::plain},
                      {tint ? tint : ink, 0, 1, fitted.size}, 6);
            y += line;
        }
    }
    void stroke(std::vector<Point> points, unsigned tint, double width = 2, int z = 5) {
        paint.add(OverlayScreenPath{std::move(points), false}, {tint, 0, width}, z);
    }
    void shape(std::vector<Point> points, unsigned fill, int z = 2, unsigned border = 0, double width = 0) {
        paint.add(OverlayScreenPath{std::move(points), true}, {border, fill, width}, z);
    }
    void chevron(Point c, bool next, unsigned tint) {
        double dx = next != rtl ? 3.5 : -3.5;
        stroke({{c.x - dx, c.y - 7}, {c.x + dx, c.y}, {c.x - dx, c.y + 7}}, tint, 2.2);
    }
    // A name that starts with # is a short text, such as 3D, in place of an icon.
    void icon(Point center, const std::string &name, double size, unsigned tint) {
        if (name.starts_with('#')) {
            label({center.x - size, center.y - size / 2, center.x + size, center.y + size / 2}, name.substr(1),
                  size * .66, tint, true);
            return;
        }
        paint.add(OverlayAnnotation{center, name, false, 0, OverlayAnnotation::Style::openBridge},
                  {tint, 0, 1, size}, 6);
    }
    void badge(Point c, double side, const std::string &name, unsigned hue, bool filled = false) {
        double r = side / 2;
        paint.box({c.x - r, c.y - r, c.x + r, c.y + r}, {0, filled ? hue : blend(card, hue, 24), 0}, 3, side * .28);
        icon(c, name, side * .64, filled ? bg : hue);
    }
    void panel(Bounds b, bool active = false, unsigned hue = 0) {
        hue = hue ? hue : accent;
        paint.box(b, {active ? hue : edge(), active ? blend(card, hue, 14) : card, active ? 2. : 1.}, 1, 12);
    }
    void press(Bounds b, Click click) {
        if (click)
            controls.push_back({b, std::move(click)});
    }
    // The one main action of a page. An icon alone suffices where the text is empty.
    void primary(Bounds b, const std::string &s, const std::string &symbol, Click click) {
        const bool enabled = bool(click);
        const unsigned tint = enabled ? bg : muted();
        paint.box(b, {0, enabled ? accent : card, 0}, 1, 14);
        if (symbol.empty())
            label(b, s, 19, tint, true);
        else {
            const double size = 26, width = wide(b) - size - 34;
            const double length = std::min(width, textWidth(s, 19, true) + 8);
            double x = b.center().x - (length + size + 6) / 2;
            icon({rtl ? b.west + b.east - x - size / 2 : x + size / 2, b.center().y}, symbol, size, tint);
            x += size + 6;
            label(rtl ? Bounds{b.west + b.east - x - length, b.south, b.west + b.east - x, b.north}
                      : Bounds{x, b.south, x + length, b.north}, s, 19, tint, true, true);
        }
        press(b, std::move(click));
    }
    void button(Bounds b, const std::string &s, Click click, unsigned tint = 0) {
        paint.box(b, {edge(), card, 1}, 1, 12);
        label(b, s, 18, tint ? tint : ink, true);
        press(b, std::move(click));
    }
    void iconButton(Bounds b, const std::string &symbol, unsigned tint, Click click, bool active = false) {
        paint.box(b, {active ? tint : edge(), active ? blend(card, tint, 22) : card, 1}, 1, 12);
        icon(b.center(), symbol, 26, click ? tint : muted());
        press(b, std::move(click));
    }
    void toggle(Point c, bool on) {
        paint.box({c.x - 22, c.y - 13, c.x + 22, c.y + 13}, {0, on ? accent : edge(), 0}, 3, 13);
        const double x = c.x + (on != rtl ? 9 : -9);
        paint.box({x - 10, c.y - 10, x + 10, c.y + 10}, {0, on ? bg : ink, 0}, 4, 10);
    }
    void switchTile(Bounds b, const std::string &symbol, unsigned hue, const std::string &name, bool on, Click click) {
        panel(b, on);
        const double y = b.center().y;
        const bool symbolized = !symbol.empty();
        auto text = b;
        (rtl ? text.west : text.east) += rtl ? 56 : -56;
        if (symbolized) {
            icon({rtl ? b.east - 26 : b.west + 26, y}, symbol, 28, on ? accent : hue);
            (rtl ? text.east : text.west) += rtl ? -42 : 42;
        } else
            (rtl ? text.east : text.west) += rtl ? -10 : 10;
        label(text, name, 16, ink, false, true);
        toggle({rtl ? b.west + 32 : b.east - 32, y}, on);
        press(b, std::move(click));
    }
    // A card with an icon. Tall, slim ones put the icon on top. A mere fact has no
    // card around it, so that nobody taps it in vain.
    void tile(Bounds b, const std::string &symbol, unsigned hue, const std::string &name, const std::string &value = {},
              Click click = {}, bool selected = false) {
        if (click || selected)
            panel(b, selected);
        const double height = tall(b), width = wide(b);
        if (width < 200 && height >= 76) {
            const double side = std::clamp(height * .42, 32., 64.), room = height - side - 14;
            const double second = value.empty() ? 0 : 22, size = value.empty() ? 15 : 14;
            const auto fitted = fitText(name, width - 16, room - second, size, 13);
            const double first = double(fitted.lines.size()) * fitted.size * textPitch + 4;
            const double spare = std::max(0., room - first - second), gap = std::min(8., spare * .4);
            double y = b.south + 7 + (spare - gap) / 2;
            badge({b.center().x, y + side / 2}, side, symbol, hue);
            y += side + gap;
            label({b.west + 4, y, b.east - 4, y + first}, name, size, value.empty() ? ink : muted());
            label({b.west + 4, y + first, b.east - 4, y + first + second}, value, 16, selected ? accent : ink, true);
        } else {
            const double side = std::clamp(height - 20, 24., 46.);
            badge({rtl ? b.east - 10 - side / 2 : b.west + 10 + side / 2, b.center().y}, side, symbol, hue);
            auto text = b;
            // A slim card needs the room for its words.
            const bool arrow = click && width >= 200;
            const double lead = side + 16, tail = arrow ? 30 : 6;
            text.west += rtl ? tail : lead;
            text.east -= rtl ? lead : tail;
            caption(text, name, value, selected);
            if (arrow)
                chevron({rtl ? b.west + 17 : b.east - 17, b.center().y}, true, selected ? accent : muted());
        }
        press(b, std::move(click));
    }
    // A name with its value beside it, or below where they do not fit on a line.
    void caption(Bounds text, const std::string &name, const std::string &value, bool selected) {
        if (value.empty()) {
            label(text, name, 17, selected ? accent : ink, selected, true);
            return;
        }
        const double height = tall(text), y = text.center().y;
        const double length = textWidth(value, 17, true) + 12;
        if (textWidth(name, 17) + 16 + length <= wide(text)) {
            Bounds first = text, second = text;
            (rtl ? first.west : first.east) += rtl ? length : -length;
            (rtl ? second.east : second.west) = rtl ? text.west + length : text.east - length;
            label(first, name, 17, muted(), false, true);
            label(second, value, 17, selected ? accent : ink, true);
        } else {
            const double first = std::min(20., height * .42), line = 20;
            const auto fitted = fitText(value, wide(text) - 8, height - first - 4, 16, 13, true);
            const double second = std::max(line, double(fitted.lines.size()) * line), start = y - (first + second) / 2;
            label({text.west, start, text.east, start + first}, name, 14, muted(), false, true);
            label({text.west, start + first, text.east, start + first + second}, value, 16, selected ? accent : ink, true,
                  true);
        }
    }
    void row(std::string s, Click click = {}, bool selected = false, std::string value = {}, std::string symbol = {},
             unsigned hue = 0) {
        rows.push_back({std::move(s), std::move(click), selected, std::move(value), std::move(symbol),
                        hue ? hue : sky});
    }
    // Page through a long list with a swipe, the wheel or the arrows at its side.
    // The arrows take no height from the list and stay clear of the footer.
    std::pair<int, int> scroller(Bounds &body, int total, int count) {
        count = std::max(1, count);
        pages = std::max(1, (total + count - 1) / count);
        page = std::clamp(page, 0, pages - 1);
        if (pages > 1) {
            const double width = 44;
            Bounds rail{rtl ? body.west : body.east - width, body.south, rtl ? body.west + width : body.east, body.north};
            (rtl ? body.west : body.east) += rtl ? width + 6 : -width - 6;
            paint.box(rail, {edge(), card, 1}, 1, 12);
            const auto c = rail.center();
            const bool low = tall(rail) < 96; // No room for the number of the page.
            if (!low)
                label({rail.west, c.y - 13, rail.east, c.y + 13}, std::format("{}/{}", page + 1, pages), 14, muted());
            for (int dir : {-1, 1}) {
                const bool enabled = page + dir >= 0 && page + dir < pages;
                const double y = c.y + dir * (low ? tall(rail) / 4 : std::max(26., tall(rail) / 4));
                stroke({{c.x - 9, y - dir * 4}, {c.x, y + dir * 5}, {c.x + 9, y - dir * 4}}, enabled ? ink : edge(), 2.6);
                if (enabled)
                    press({rail.west, dir < 0 ? rail.south : c.y, rail.east, dir < 0 ? c.y : rail.north},
                          [this, dir] { turn(dir); });
            }
        }
        return {page * count, std::min(total, (page + 1) * count)};
    }
    // Lay out equal cells and return the first and last item of this page.
    template <class Draw> void grid(Bounds body, int total, int cols, double minimum, double maximum, Draw draw) {
        constexpr double gap = 8;
        const int lines = std::max(1, int((tall(body) + gap) / (minimum + gap)));
        const int used = std::min(lines, std::max(1, (total + cols - 1) / cols));
        const double dy = std::min(maximum + gap, (tall(body) + gap) / used);
        const auto [first, last] = scroller(body, total, lines * cols);
        const double dx = (wide(body) + gap) / cols;
        for (int i = first; i < last; ++i) {
            const int n = i - first, col = rtl ? cols - 1 - n % cols : n % cols;
            const double x = body.west + col * dx, y = body.south + n / cols * dy;
            draw(Bounds{x, y, x + dx - gap, y + dy - gap}, i);
        }
    }
    void list(Bounds body, int cols = 1) {
        const auto items = std::move(rows);
        rows.clear();
        grid(body, int(items.size()), cols, 48, 62, [&](Bounds b, int i) {
            const auto &item = items[i];
            if (!item.icon.empty()) {
                tile(b, item.icon, item.hue, item.label, item.value, item.click, item.selected);
                return;
            }
            if (!item.click && item.value.empty()) {
                label(b, item.label, 17, item.selected ? accent : muted(), item.selected, true);
                return;
            }
            // A plain choice. The check mark tells the current one.
            if (item.click)
                panel(b, item.selected);
            auto text = b;
            text.west += rtl && item.selected ? 32 : 10;
            text.east -= !rtl && item.selected ? 32 : 10;
            caption(text, item.label, item.value, item.selected);
            if (item.selected && item.click)
                icon({rtl ? b.west + 18 : b.east - 18, b.center().y}, "check-google", 22, accent);
            press(b, item.click);
        });
    }
    void turn(int dir) {
        page = std::clamp(page + dir, 0, pages - 1);
        focus = -1;
    }
    void bar(double x, double y, double width, double ratio, unsigned tint, double height = 6) {
        paint.box({x, y, x + width, y + height}, {0, edge(), 0}, 2, height / 2);
        if (ratio > 0)
            paint.box({x, y, x + std::max(height, width * std::min(1., ratio)), y + height}, {0, tint, 0}, 3,
                      height / 2);
    }
    void begin(Point size) {
        controls.clear();
        rows.clear();
        pages = 1;
        paint = block.painter();
        w = size.x;
        h = size.y;
        left = std::max(narrow() ? 12. : 16., (w - 1080) / 2);
        right = w - left;
        // A shallow gradient keeps a large, empty screen from looking flat.
        constexpr int bands = 16;
        for (int i = 0; i < bands; ++i)
            paint.box({0, h * i / bands, w, h * (i + 1) / bands + 1}, {0, blend(bg, sea, i * 32 / bands), 0}, 0);
    }
    void activate(Point p) {
        for (auto &c : controls)
            if (contains(c.area, p)) {
                focus = -1;
                if (c.at) {
                    auto call = c.at;
                    call(p);
                } else {
                    auto call = c.click;
                    call();
                }
                return;
            }
    }
};
} // namespace chart::widgets
