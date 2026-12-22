/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "ui/language.hpp"
#include "ui/status_bar.hpp"
#include "ui/touch_crosshair.hpp"
#include "render/screen_overlay.hpp"

#include <SDL.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <numeric>
#include <utility>

namespace chart::app {
namespace {

constexpr auto firstId = std::numeric_limits<OverlayId>::max() - 4000;
constexpr double rowHeight = 36;
constexpr double columnWidth = 8;
constexpr double inset = 10;
constexpr double iconSpace = 24;

struct Colors {
    std::uint32_t base, edge, text, accent, activity, warning;
};

Colors colors(ChartPalette palette) {
    if (palette == ChartPalette::night) return {
        color(21, 12, 13), color(83, 44, 37), color(211, 136, 106),
        color(184, 100, 76), color(220, 140, 95), color(246, 106, 78)};
    if (palette == ChartPalette::dusk) return {
        color(12, 23, 34), color(55, 73, 90), color(195, 207, 214),
        color(116, 170, 196), color(101, 207, 191), color(242, 173, 97)};
    return {color(11, 29, 42), color(59, 86, 103), color(239, 246, 249),
            color(126, 204, 244), color(102, 232, 200), color(255, 196, 92)};
}

// Icons are drawn on an 18-unit grid. The UI renderer strokes the paths at
// framebuffer resolution, including fractional display scales.
struct Drawing {
    std::vector<DynamicOverlay> elements;

    void add(OverlayGeometry geometry, OverlayStyle style, int z) {
        elements.push_back({firstId + elements.size(), std::move(geometry), style,
                            {.pickable = false, .zOrder = z}});
    }

    void box(double x, double y, double w, double h, std::uint32_t ink, int z = 110) {
        add(OverlayScreenPath{{{x, y}, {x+w, y}, {x+w, y+h}, {x, y+h}}, true}, {ink, ink, 0}, z);
    }

    void label(double x, double y, double width, std::string text, std::uint32_t ink, double font = 14) {
        add(OverlayAnnotation{{x, y}, std::move(text), true, width}, {ink, 0, 1, font}, 112);
    }

    void icon(StatusIcon type, double x, double y, std::uint32_t ink) {
        const auto stroke = [&](std::initializer_list<Point> points) {
            OverlayScreenPath path{points, false};
            for (auto& p : path.points) {
                p.x += x;
                p.y += y - 9;
            }
            add(std::move(path), {ink, 0, 1.7}, 111);
        };
        using enum StatusIcon;
        switch (type) {
        case scale:
            stroke({{1,5},{1,13},{17,13},{17,5},{1,5}});
            stroke({{5,5},{5,8},{5,5},{9,5},{9,10},{9,5},{13,5},{13,8}});
            break;
        case center:
            stroke({{9,17},{4,10},{3,7},{4,4},{6,2},{9,1},{12,2},{14,4},{15,7},{14,10},{9,17}});
            stroke({{9,5},{11,7},{9,9},{7,7},{9,5}});
            break;
        case resolution:
            stroke({{2,2},{16,2},{16,16},{2,16},{2,2}});
            stroke({{2,9},{16,9}});
            stroke({{9,2},{9,16}});
            break;
        case chart:
            stroke({{1,4},{6,2},{12,4},{17,2},{17,14},{12,16},{6,14},{1,16},{1,4}});
            stroke({{6,2},{6,14}});
            stroke({{12,4},{12,16}});
            break;
        case layers:
            stroke({{1,6},{9,2},{17,6},{9,10},{1,6}});
            stroke({{1,10},{9,14},{17,10}});
            break;
        case depth:
            stroke({{2,3},{16,3}});
            stroke({{9,3},{9,16},{5,12},{9,16},{13,12}});
            break;
        case rotation:
            stroke({{15,10},{14,13},{11,15},{7,15},{4,13},{2,10},{2,7},{4,4},{7,2},{11,2},{15,6}});
            stroke({{15,1},{15,6},{10,6}});
            break;
        case tilt:
            stroke({{17,14},{1,14},{14,3}});
            stroke({{8,8},{10,10},{11,14}});
            break;
        case palette:
            stroke({{10,1},{6,3},{3,6},{2,10},{4,14},{8,16},{12,15},{16,11},{12,11},{9,8},{8,5},{10,1}});
            break;
        case selection:
            stroke({{11,11},{8,13},{5,13},{2,10},{2,5},{5,2},{10,2},{13,5},{13,8},{11,11},{17,17}});
            break;
        case relief:
            stroke({{1,15},{7,3},{11,10},{14,6},{17,15},{1,15}});
            stroke({{5,8},{7,9},{9,7}});
            break;
        case safety:
            stroke({{9,1},{16,4},{15,11},{12,15},{9,17},{6,15},{3,11},{2,4},{9,1}});
            break;
        case loading:
            stroke({{9,1},{9,12},{5,8},{9,12},{13,8}});
            stroke({{2,12},{2,16},{16,16},{16,12}});
            break;
        case warning:
            stroke({{1,16},{9,1},{17,16},{1,16}});
            stroke({{9,7},{9,10}});
            stroke({{9,13},{9,13.2}});
            break;
        case memory:
            stroke({{2,4},{16,4},{16,14},{2,14},{2,4}});
            stroke({{6,7},{12,7},{12,11},{6,11},{6,7}});
            break;
        case hidden:
            stroke({{2,2},{16,16}});
            stroke({{2,6},{1,9},{5,13},{9,14},{11,14}});
            stroke({{7,4},{10,4},{14,6},{17,9},{15,12}});
            break;
        }
    }
};

// Limit labels by display columns, never splitting a UTF-8 sequence or
// squeezing a long inspection result into a few unreadable pixels.
std::size_t shorten(std::string& text, std::size_t columns) {
    std::size_t used{}, last{};
    for (std::size_t i = 0; i < text.size();) {
        if (static_cast<unsigned char>(text[i]) < 32) text[i] = ' ';
        const auto start = i++;
        while (i < text.size() && (static_cast<unsigned char>(text[i]) & 0xc0) == 0x80) ++i;
        const auto width = screenCharacterColumns(std::string_view(text).substr(start, i - start));
        if (used + width > columns) {
            text.resize(last);
            text += "…";
            return columns;
        }
        used += width;
        if (used < columns) last = i;
    }
    return used;
}

void drawFields(Drawing& drawing, const StatusContent& content, Point size, const Colors& ink) {
    const auto& fields = content.fields;
    std::vector<std::size_t> order(fields.size());
    std::iota(order.begin(), order.end(), 0);
    std::ranges::stable_sort(order, std::greater{}, [&](auto i) { return fields[i].priority; });
    struct Slot { double width{}; std::string text; };
    std::vector<Slot> slots(fields.size());
    double remaining = size.x - 36;
    const double mid = size.y - rowHeight / 2;
    for (const auto index : order) {
        if (remaining < iconSpace + 2 * inset + 4 * columnWidth) break;
        const auto& field = fields[index];
        auto& slot = slots[index];
        slot.text = field.text;
        const auto available = remaining - iconSpace - 2 * inset;
        const auto columns = static_cast<std::size_t>(std::min(available, 440.) / columnWidth);
        const auto length = shorten(slot.text, columns);
        // Never leave a partial position, angle, scale or depth on screen.
        if (slot.text != field.text && field.priority < StatusPriority::selection &&
            field.icon != StatusIcon::chart) continue;
        slot.width = iconSpace + 2 * inset + length * columnWidth;
        remaining -= slot.width;
    }

    double x{};
    for (const bool right : {false, true}) {
        if (right) x += remaining;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            const auto& field = fields[i];
            auto& slot = slots[i];
            if (!slot.width || right != (field.priority >= StatusPriority::selection)) continue;
            const auto accent = field.icon == StatusIcon::warning ? ink.warning :
                field.icon == StatusIcon::loading ? ink.activity : ink.accent;
            if (x > 0) drawing.box(x, mid - 9, 1, 18, ink.edge);
            drawing.icon(field.icon, x + inset, mid, accent);
            drawing.label(x + inset + iconSpace, mid, slot.width - 2 * inset - iconSpace + 3,
                          std::move(slot.text), right && field.icon != StatusIcon::selection ? accent : ink.text);
            x += slot.width;
        }
    }
}

} // namespace

void StatusBar::advance() {
    page_ = page_ >= pages_ ? 0 : page_ + 1;
    redraw_ = true;
}

bool StatusBar::handle(const SDL_Event& event) {
    if (event.type == SDL_WINDOWEVENT && (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST ||
        event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)) press_.reset();
    if (event.type == SDL_KEYDOWN) {
        const auto& key = event.key.keysym;
        if (key.sym == SDLK_s && (key.mod & KMOD_CTRL) && !(key.mod & (KMOD_SHIFT | KMOD_GUI | KMOD_ALT))) {
            if (!event.key.repeat) {
                enabled_ = !enabled_;
                press_.reset();
                page_ = 0;
                redraw_ = true;
            }
            return true;
        }
        if (key.sym == SDLK_ESCAPE && expanded()) {
            page_ = 0;
            redraw_ = true;
            return true;
        }
        if (key.sym == SDLK_F10 && enabled_ && height_ && content_.editor.empty()) {
            if (!event.key.repeat) advance();
            return true;
        }
    }
    if (!height_) return false;
    const auto over = [&](double y) { return y >= size_.y - height_ && y <= size_.y; };
    if (event.type == SDL_MOUSEWHEEL && event.wheel.which != SDL_TOUCH_MOUSEID) {
#if SDL_VERSION_ATLEAST(2, 26, 0)
        return over(event.wheel.mouseY);
#else
        int y{};
        SDL_GetMouseState(nullptr, &y);
        return over(y);
#endif
    }
    const bool down = event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_FINGERDOWN;
    const bool up = event.type == SDL_MOUSEBUTTONUP || event.type == SDL_FINGERUP;
    Press input;
    if (event.type == SDL_FINGERDOWN || event.type == SDL_FINGERMOTION || event.type == SDL_FINGERUP) {
        const auto& finger = event.tfinger;
        if (finger.touchId == SDL_MOUSE_TOUCHID) return false;
        input = {{finger.x * size_.x, finger.y * size_.y}, finger.touchId, finger.fingerId, true};
    } else if (event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEBUTTONUP) {
        if (event.button.which == SDL_TOUCH_MOUSEID) return false;
        input.start = {double(event.button.x), double(event.button.y)};
        input.cancelled = event.button.button != SDL_BUTTON_LEFT;
    } else if (event.type == SDL_MOUSEMOTION && event.motion.which != SDL_TOUCH_MOUSEID) {
        input.start = {double(event.motion.x), double(event.motion.y)};
    } else return false;
    if (press_) {
        if (down || input.touch != press_->touch || input.device != press_->device || input.finger != press_->finger) {
            press_->cancelled = true;
            return true;
        }
        if (std::hypot(input.start.x - press_->start.x, input.start.y - press_->start.y) > 10) press_->cancelled = true;
        if (up) {
            if (!press_->cancelled && !input.cancelled && over(input.start.y) && ready_) {
                const auto packs = [&](Point p) {
                    return expanded() && size_.x >= 300 && p.y >= size_.y - rowHeight &&
                           p.x >= size_.x - 120 && p.x < size_.x - 36;
                };
                if (packs(input.start) && packs(press_->start)) {
                    page_ = 0;
                    redraw_ = packRequest_ = true;
                } else advance();
            }
            press_.reset();
        }
        return true;
    }
    if (!down || !over(input.start.y)) return false;
    input.cancelled |= !ready_ || !content_.editor.empty();
    press_ = input;
    return true;
}

std::optional<OverlayBatch> StatusBar::draw(Point size, ChartPalette palette, StatusContent content) {
    if (!redraw_ && size_ == size && palette_ == palette && content_ == content) return {};
    if (size_ != size || !content.editor.empty()) {
        page_ = 0;
        press_.reset();
    }
    size_ = size;
    palette_ = palette;
    content_ = std::move(content);
    redraw_ = false;

    if (size.x < 2 * inset + iconSpace || size.y < rowHeight ||
        ((!enabled_ || content_.fields.empty()) && content_.editor.empty())) {
        if (rendered_.empty()) return {};
        return clear();
    }
    const auto ink = colors(palette);
    Drawing drawing;
    const auto mid = size.y - rowHeight / 2;
    const double width = size.x - 2 * inset;
    const auto columns = static_cast<std::size_t>(width / columnWidth);
    if (!content_.editor.empty()) {
        const auto rows = static_cast<std::size_t>(std::max(1., (size.y - rowHeight) / 18));
        const auto error = crosshairTextPage(content_.validation, columns, rows, 0);
        height_ = rowHeight + 18 * error.lines.size();
        drawing.icon(StatusIcon::safety, inset, mid, ink.accent);
        drawing.label(inset + iconSpace, mid, width - iconSpace, content_.editor, ink.text);
        for (std::size_t i = 0; i < error.lines.size(); ++i) {
            drawing.label(inset, size.y - height_ + 13 + 18 * i, width, error.lines[i], ink.warning, 13);
        }
    } else if (expanded()) {
        const auto rows = static_cast<std::size_t>(std::clamp((size.y - 160) / 18, 1., 6.));
        const auto detail = crosshairTextPage(content_.describe(), columns, rows, page_ - 1);
        page_ = detail.page + 1;
        pages_ = detail.pages;
        height_ = rowHeight + 18 * detail.lines.size() + 4;
        for (std::size_t i = 0; i < detail.lines.size(); ++i) {
            drawing.label(inset, size.y - height_ + 14 + 18 * i, width, detail.lines[i], ink.text);
        }
        const auto footer = pages_ == 1 ? ui::tr("Status") : std::format("{} {}/{}  ·  {}", ui::tr("Status"), page_, pages_,
            page_ < pages_ ? ui::tr("More") : ui::tr("Close"));
        const bool packs = size.x >= 300;
        drawing.label(inset, mid, width - (packs ? 114 : 26), footer, ink.accent);
        if (packs) {
            drawing.box(size.x - 120, mid - 16, 84, 32, ink.edge, 111);
            drawing.label(size.x - 99, mid, 60, "Packs", ink.text);
        }
    } else {
        pages_ = 1;
        height_ = rowHeight;
        drawFields(drawing, content_, size, ink);
    }
    if (content_.editor.empty()) {
        const auto d = expanded() ? -3. : 3.;
        const auto x = size.x - 18;
        drawing.add(OverlayScreenPath{{{x-6,mid+d},{x,mid-d},{x+6,mid+d}}, false}, {ink.accent,0,2}, 111);
    }
    const auto top = size.y - height_;
    drawing.box(0, top, size.x, height_, ink.base, 109);
    drawing.box(0, top, size.x, 1, ink.edge);
    if (content_.progress > 0) drawing.box(0, top, std::max(1., size.x * content_.progress), 2, ink.activity, 111);
    // On a pan, usually just the center text changes. Reusing the other
    // overlay IDs avoids reserving their geometry again under memory pressure.
    OverlayBatch batch;
    for (std::size_t i = 0; i < drawing.elements.size(); ++i) {
        const auto& next = drawing.elements[i];
        if (i < rendered_.size()) {
            const auto& old = rendered_[i];
            if (old.style == next.style && old.policy == next.policy && old.geometry == next.geometry) continue;
        }
        batch.upsert.push_back(next);
    }
    for (auto i = drawing.elements.size(); i < rendered_.size(); ++i) batch.remove.push_back(firstId + i);
    rendered_ = std::move(drawing.elements);
    if (batch.upsert.empty() && batch.remove.empty()) return {};
    ready_ = false;
    return batch;
}

void StatusBar::presented(std::span<const OverlayId> unavailable) {
    ready_ = !rendered_.empty() && std::ranges::none_of(unavailable, [&](auto id) {
        return id >= firstId && id < firstId + rendered_.size();
    });
    if (!ready_) press_.reset();
}

OverlayBatch StatusBar::reject() {
    // Retry on the next draw, even if the status itself has not changed.
    redraw_ = true;
    return clear();
}

OverlayBatch StatusBar::clear() {
    OverlayBatch batch;
    for (const auto& overlay : rendered_) batch.remove.push_back(overlay.id);
    rendered_.clear();
    height_ = 0;
    page_ = 0;
    ready_ = false;
    press_.reset();
    return batch;
}

} // namespace chart::app
