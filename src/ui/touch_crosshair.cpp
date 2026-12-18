/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "ui/language.hpp"
#include "ui/touch_crosshair.hpp"
#include "ui/selection_inspector.hpp"
#include "render/renderer.hpp"
#include "render/screen_overlay.hpp"

#include <SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <iostream>
#include <numbers>
#include <utility>

namespace chart {
namespace {

bool contains(Bounds bounds, Point point) {
    return point.x >= bounds.west && point.x <= bounds.east &&
           point.y >= bounds.south && point.y <= bounds.north;
}

std::size_t nextCharacter(std::string_view text, std::size_t position) {
    ++position;
    while (position < text.size() && (static_cast<unsigned char>(text[position]) & 0xc0) == 0x80) ++position;
    return position;
}

struct TextLine { std::size_t end; std::size_t next; };
TextLine lineEnd(std::string_view text, std::size_t start, std::size_t columns) {
    auto position = start;
    std::size_t lastSpace = std::string_view::npos;
    std::size_t column = 0;
    while (position < text.size()) {
        if (text[position] == '\n') return {position, position + 1};
        const auto next = nextCharacter(text, position);
        const auto width = screenCharacterColumns(text.substr(position, next - position));
        // Always consume the first character, even in a one-column panel.
        // A combining mark can still join the last character of a full row.
        if (width && position != start && column + width > columns) break;
        if (text[position] == ' ') lastSpace = position;
        column += width;
        position = next;
    }
    if (position < text.size() && lastSpace != std::string_view::npos && lastSpace > start) {
        return {lastSpace, lastSpace + 1};
    }
    return {position, position};
}

OverlayScreenPath rectangle(Bounds bounds) {
    return {{{bounds.west, bounds.south}, {bounds.east, bounds.south},
             {bounds.east, bounds.north}, {bounds.west, bounds.north}}, true};
}

} // namespace

CrosshairLayout::CrosshairLayout(Point viewport, double bottomInset)
    : size{std::max(160., viewport.x), std::max(160., viewport.y)}, center{viewport.x * .5, viewport.y * .5},
      bottom(size.y - bottomInset) {
    const double middle = size.x * .5;
    inspect = {8, bottom - 56, middle - 4, bottom - 8};
    next = {middle + 4, bottom - 56, size.x - 8, bottom - 8};
    // Leave the reticle visible beside the panel on larger displays.
    const double panelWidth = size.x >= 760 ? std::min(480., size.x * .45) : size.x - 16;
    // Reclaim the summary first, then the Inspect/Next row on short displays.
    const double reserved = detailsCoverToolbar() ? 6 : bottom < 240 ? 64 : 104;
    panel = {8, 8, 8 + panelWidth, bottom - reserved};
    const double buttonWidth = panelWidth / 3;
    previousPage = {panel.west + 2, panel.north - 48, panel.west + buttonWidth - 2, panel.north - 4};
    nextPage = {panel.west + buttonWidth + 2, panel.north - 48,
                panel.west + 2 * buttonWidth - 2, panel.north - 4};
    close = {panel.west + 2 * buttonWidth + 2, panel.north - 48, panel.east - 2, panel.north - 4};
    columns = static_cast<std::size_t>(std::max(8., std::floor((panelWidth - 24) / 8.5)));
    rows = static_cast<std::size_t>(std::max(1., std::floor((panel.north - panel.south - 68) / 20)));
}

CrosshairButton CrosshairLayout::hit(Point position, bool detailsOpen) const {
    if (detailsOpen) {
        if (contains(previousPage, position)) return CrosshairButton::previousPage;
        if (contains(nextPage, position)) return CrosshairButton::nextPage;
        if (contains(close, position)) return CrosshairButton::close;
        if (detailsCoverToolbar() || contains(panel, position)) return CrosshairButton::none;
    }
    if (contains(inspect, position)) return CrosshairButton::inspect;
    if (contains(next, position)) return CrosshairButton::next;
    return CrosshairButton::none;
}

bool CrosshairLayout::blocks(Point position, bool detailsOpen) const {
    return (position.y >= bottom - 96 && position.y < bottom) || (detailsOpen && contains(panel, position));
}

CrosshairTextPage crosshairTextPage(std::string_view text, std::size_t columns,
                                   std::size_t rows, std::size_t requestedPage) {
    columns = std::clamp<std::size_t>(columns, 1, 200);
    rows = std::clamp<std::size_t>(rows, 1, 200);
    std::size_t count = 0;
    for (std::size_t cursor = 0; cursor < text.size(); ++count) cursor = lineEnd(text, cursor, columns).next;
    CrosshairTextPage result;
    result.pages = std::max<std::size_t>(1, (count + rows - 1) / rows);
    result.page = std::min(requestedPage, result.pages - 1);
    const auto first = result.page * rows;
    std::size_t line = 0;
    for (std::size_t cursor = 0; cursor < text.size() && line < first + rows; ++line) {
        const auto end = lineEnd(text, cursor, columns);
        if (line >= first) {
            auto& value = result.lines.emplace_back(text.substr(cursor, end.end - cursor));
            for (auto& c : value) if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = ' ';
        }
        cursor = end.next;
    }
    return result;
}

void TouchCrosshair::setViewport(Point size, double bottomInset) {
    if (size_ == size && bottomInset_ == bottomInset) return;
    bottomInset_ = bottomInset;
    size_ = size;
    havePresented_ = false;
    controlsReady_ = false;
    pointer_.cancelActivation();
    pending_ = enabled_;
    redraw_ = true;
}

void TouchCrosshair::invalidate(Renderer& renderer, SelectionInspector& inspector, bool moved) {
    if (!enabled_) return;
    pending_ = true;
    havePresented_ = false;
    const auto now = std::chrono::steady_clock::now();
    readyAt_ = moved ? now + std::chrono::milliseconds(120) : std::max(readyAt_, now);
    // A panel is a snapshot of a particular presented generation and position.
    if (moved) {
        detailsOpen_ = false;
        page_ = 0;
        inspector.clear(renderer);
    }
    redraw_ = true;
}

void TouchCrosshair::activate(CrosshairButton button, Renderer& renderer, SelectionInspector& inspector) {
    // A successful batch admission does not guarantee that the later CPU
    // rasterization and GPU upload of each label succeeded.
    if (!controlsReady_) return;
    if (button == CrosshairButton::inspect || button == CrosshairButton::next) {
        if (!havePresented_) {
            deferred_ = button;
            pending_ = true;
            return;
        }
        // Refresh just before a deliberate action, including a pending streamed generation.
        inspector.track(renderer, CrosshairLayout(size_).center);
        pending_ = false;
    }
    switch (button) {
    case CrosshairButton::inspect:
        inspector.inspect(renderer);
        detailsOpen_ = true;
        page_ = 0;
        break;
    case CrosshairButton::next:
        if (inspector.count() > 1) {
            inspector.next(renderer, detailsOpen_);
            page_ = 0;
        }
        break;
    case CrosshairButton::previousPage:
        if (page_) --page_;
        break;
    case CrosshairButton::nextPage:
        if (page_ + 1 < pages_) ++page_;
        else inspector.moreAssociations();
        break;
    case CrosshairButton::close: detailsOpen_ = false; break;
    case CrosshairButton::none: break;
    }
    redraw_ = true;
}

bool TouchCrosshair::handle(const SDL_Event& event, Renderer& renderer, SelectionInspector& inspector) {
    if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
        cancelGesture();
        return false;
    }
    if (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_c && !event.key.repeat) {
        enabled_ = !enabled_;
        detailsOpen_ = false;
        page_ = 0;
        cancelGesture();
        inspector.clear(renderer);
        havePresented_ = false;
        controlsReady_ = false;
        pending_ = enabled_;
        readyAt_ = {};
        redraw_ = true;
        return true;
    }
    if (!visible()) return false;
    if (event.type == SDL_KEYDOWN) {
        const auto key = event.key.keysym.sym;
        if (key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_TAB) {
            if (!event.key.repeat) activate(key == SDLK_TAB ? CrosshairButton::next : CrosshairButton::inspect,
                                            renderer, inspector);
            return true;
        }
        if (detailsOpen_ && (key == SDLK_ESCAPE || key == SDLK_PAGEUP || key == SDLK_PAGEDOWN)) {
            // A held key that began while labels were unavailable must not
            // become a delayed action when memory becomes available again.
            if (!event.key.repeat) {
                activate(key == SDLK_ESCAPE ? CrosshairButton::close :
                         key == SDLK_PAGEUP ? CrosshairButton::previousPage : CrosshairButton::nextPage,
                         renderer, inspector);
            }
            return true;
        }
    }
    const CrosshairLayout layout(size_, bottomInset_);
    const auto pointer = pointer_.handle(event, layout, detailsOpen_, controlsReady_);
    if (pointer.consumed) {
        if (pointer.activated != CrosshairButton::none) activate(pointer.activated, renderer, inspector);
        return true;
    }
    if (event.type == SDL_MOUSEWHEEL && detailsOpen_ && event.wheel.which != SDL_TOUCH_MOUSEID) {
        int x{}, y{};
        SDL_GetMouseState(&x, &y);
        if (contains(layout.panel, {static_cast<double>(x), static_cast<double>(y)})) {
            if (event.wheel.y) activate(event.wheel.y > 0 ? CrosshairButton::previousPage : CrosshairButton::nextPage,
                                         renderer, inspector);
            return true;
        }
    }
    return false;
}

void CrosshairPointer::reset() {
    mouse_ = false;
    fingers_.clear();
    pressed_ = CrosshairButton::none;
}

CrosshairPointerResult CrosshairPointer::handle(const SDL_Event& event, const CrosshairLayout& layout,
                                               bool detailsOpen, bool controlsReady) {
    if (!controlsReady) cancelActivation();
    if (event.type == SDL_MOUSEBUTTONDOWN && event.button.which != SDL_TOUCH_MOUSEID &&
        event.button.button == SDL_BUTTON_LEFT && fingers_.empty()) {
        const Point position{static_cast<double>(event.button.x), static_cast<double>(event.button.y)};
        if (!layout.blocks(position, detailsOpen)) return {};
        mouse_ = true;
        down_ = position;
        pressed_ = controlsReady ? layout.hit(position, detailsOpen) : CrosshairButton::none;
        return {true};
    }
    if (mouse_) {
        if (event.type == SDL_MOUSEMOTION) {
            if (std::hypot(event.motion.x - down_.x, event.motion.y - down_.y) >= 16) pressed_ = CrosshairButton::none;
            return {true};
        }
        if (event.type == SDL_MOUSEBUTTONUP && event.button.which != SDL_TOUCH_MOUSEID &&
            event.button.button == SDL_BUTTON_LEFT) {
            mouse_ = false;
            const Point position{static_cast<double>(event.button.x), static_cast<double>(event.button.y)};
            const auto button = std::exchange(pressed_, CrosshairButton::none);
            return {true, layout.hit(position, detailsOpen) == button &&
                std::hypot(position.x - down_.x, position.y - down_.y) < 16 ? button : CrosshairButton::none};
        }
    }
    if (event.type == SDL_FINGERDOWN || event.type == SDL_FINGERMOTION || event.type == SDL_FINGERUP) {
        const auto& finger = event.tfinger;
        if (finger.touchId == SDL_MOUSE_TOUCHID || !std::isfinite(finger.x) || !std::isfinite(finger.y)) return {};
        const auto id = std::pair<std::int64_t, std::int64_t>{finger.touchId, finger.fingerId};
        const Point position{finger.x * layout.size.x, finger.y * layout.size.y};
        if (!fingers_.empty()) {
            if (event.type == SDL_FINGERDOWN && std::ranges::find(fingers_, id) == fingers_.end()) {
                fingers_.push_back(id);
                pressed_ = CrosshairButton::none;
            } else if (event.type == SDL_FINGERMOTION &&
                       std::hypot(position.x - down_.x, position.y - down_.y) >= 16) {
                pressed_ = CrosshairButton::none;
            } else if (event.type == SDL_FINGERUP) {
                std::erase(fingers_, id);
                if (fingers_.empty()) {
                    const auto button = std::exchange(pressed_, CrosshairButton::none);
                    return {true, layout.hit(position, detailsOpen) == button &&
                        std::hypot(position.x - down_.x, position.y - down_.y) < 16 ? button : CrosshairButton::none};
                }
            }
            return {true};
        }
        if (event.type == SDL_FINGERDOWN && layout.blocks(position, detailsOpen)) {
            fingers_.push_back(id);
            down_ = position;
            pressed_ = controlsReady ? layout.hit(position, detailsOpen) : CrosshairButton::none;
            return {true};
        }
    }
    return {};
}

bool TouchCrosshair::presented(Renderer& renderer, SelectionInspector& inspector) {
    if (!visible()) return false;
    const auto unavailable = renderer.unavailableUi();
    const bool ready = !overlays_.empty() && std::ranges::none_of(overlays_, [&](OverlayId id) {
        return std::ranges::find(unavailable, id) != unavailable.end();
    });
    const bool readinessChanged = ready != controlsReady_;
    controlsReady_ = ready;
    if (!ready) {
        // Keep the scene's dirty masks and input captures for recovery. Only
        // cancel their actions; releases still belong to this UI, not the map.
        havePresented_ = false;
        pointer_.cancelActivation();
        deferred_ = CrosshairButton::none;
        return readinessChanged;
    }
    havePresented_ = true;
    if (deferred_ != CrosshairButton::none) {
        const auto action = std::exchange(deferred_, CrosshairButton::none);
        activate(action, renderer, inspector);
        return true;
    }
    if (!pending_ || std::chrono::steady_clock::now() < readyAt_) return readinessChanged;
    pending_ = false;
    if (inspector.track(renderer, CrosshairLayout(size_).center) && detailsOpen_) {
        detailsOpen_ = false;
        page_ = 0;
    }
    readyAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(120);
    redraw_ = true;
    return true;
}

void TouchCrosshair::draw(Renderer& renderer, const SelectionInspector& inspector) {
    if (!redraw_) return;
    redraw_ = false;
    // Changed controls are enabled only after all of this batch's overlays
    // have appeared in a successful presentation.
    controlsReady_ = false;
    OverlayBatch batch;
    auto previous = std::move(overlays_);
    overlays_.clear();
    if (!visible()) {
        batch.remove = std::move(previous);
        renderer.applyUiBatch(std::move(batch));
        return;
    }
    constexpr auto firstId = std::numeric_limits<OverlayId>::max() - 1000;
    const OverlayStyle light{color(235, 243, 247), 0, 2, 15};
    const OverlayStyle dark{color(10, 27, 38), color(10, 27, 38, 242), 1, 15};
    const OverlayStyle active{color(120, 198, 235), color(21, 65, 89, 250), 2, 15};
    const OverlayStyle disabled{color(100, 114, 125), color(26, 38, 47, 250), 1, 15};
    auto add = [&](OverlayGeometry geometry, OverlayStyle style, int z) {
        const auto id = firstId + overlays_.size();
        overlays_.push_back(id);
        batch.upsert.push_back({id, std::move(geometry), style, {.pickable = false, .zOrder = z}});
    };
    auto text = [&](Point anchor, std::string value, bool left = false, double size = 15, double width = 0) {
        auto style = light;
        style.sizePixels = size;
        add(OverlayAnnotation{anchor, std::move(value), left, width}, style, 102);
    };
    auto button = [&](Bounds area, std::string value, bool available = true) {
        add(rectangle(area), available ? active : disabled, 101);
        text(area.center(), std::move(value), false, 15, area.east - area.west - 12);
    };
    const CrosshairLayout layout(size_, bottomInset_);
    const auto center = layout.center;
    std::vector<Point> circle;
    for (int i = 0; i < 32; ++i) {
        const auto angle = 2 * std::numbers::pi * i / 32;
        circle.push_back({center.x + 13 * std::cos(angle), center.y + 13 * std::sin(angle)});
    }
    const std::array paths{OverlayScreenPath{circle, true},
        OverlayScreenPath{{{center.x - 24, center.y}, {center.x - 7, center.y}}, false},
        OverlayScreenPath{{{center.x + 7, center.y}, {center.x + 24, center.y}}, false},
        OverlayScreenPath{{{center.x, center.y - 24}, {center.x, center.y - 7}}, false},
        OverlayScreenPath{{{center.x, center.y + 7}, {center.x, center.y + 24}}, false}};
    for (const auto& path : paths) {
        add(path, {color(8, 18, 24), 0, 5, 15}, 90);
        add(path, {color(250, 248, 218), 0, 2, 15}, 91);
    }
    if (!detailsOpen_ || !layout.detailsCoverToolbar()) {
        add(rectangle({0, layout.bottom - 96, size_.x, layout.bottom}), dark, 100);
        button(layout.inspect, ui::tr("Inspect"));
        button(layout.next, ui::tr("Next object"), inspector.count() > 1 && !pending_);
    }
    if (!detailsOpen_ || layout.panel.north <= layout.bottom - 96) {
        auto status = inspector.label();
        if (status.empty() && pending_) status = ui::tr("Center cursor: moving...");
        if (status.empty()) status = ui::tr("Pan the chart to place an object under the center cursor");
        const auto statusPage = crosshairTextPage(status, static_cast<std::size_t>(std::max(12., (size_.x - 24) / 8.5)), 2, 0);
        for (std::size_t i = 0; i < statusPage.lines.size(); ++i) {
            text({12, layout.bottom - 86 + 17 * i}, statusPage.lines[i], true, 14, size_.x - 24);
        }
    }
    if (detailsOpen_) {
        add(rectangle(layout.panel), dark, 100);
        const auto content = inspector.details().empty() ? std::string_view{inspector.label()} : std::string_view{inspector.details()};
        const auto page = crosshairTextPage(content, layout.columns, layout.rows, page_);
        page_ = page.page;
        pages_ = page.pages;
        text({layout.panel.west + 12, layout.panel.south + 10},
             ui::tr("Details") + " " + std::to_string(page.page + 1) + '/' + std::to_string(page.pages), true, 14,
             layout.panel.east - layout.panel.west - 24);
        for (std::size_t i = 0; i < page.lines.size(); ++i) {
            text({layout.panel.west + 12, layout.panel.south + 28 + 20 * i}, page.lines[i], true, 15,
                 layout.panel.east - layout.panel.west - 24);
        }
        button(layout.previousPage, ui::tr("Back"), page.page > 0);
        button(layout.nextPage, ui::tr("More"), page.page + 1 < page.pages || inspector.hasMoreAssociations());
        button(layout.close, ui::tr("Close"));
    }
    for (const auto id : previous) {
        if (std::ranges::find(overlays_, id) == overlays_.end()) batch.remove.push_back(id);
    }
    if (!renderer.applyUiBatch(std::move(batch)).rejected.empty()) {
        // Never leave invisible touch actions active after partial admission.
        renderer.applyUiBatch({{}, std::move(overlays_)});
        overlays_.clear();
        cancelGesture();
        havePresented_ = false;
        enabled_ = pending_ = detailsOpen_ = false;
        std::cerr << "Center cursor UI unavailable under memory pressure; using direct pointer controls\n";
    }
}

} // namespace chart
