/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/layer_menu.hpp"
#include "render/renderer.hpp"

#include <SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <string>

namespace chart {
namespace {

struct Controls {
    explicit Controls(std::size_t layerCount)
        : showAll(layerCount), cancel(showAll + 1), apply(cancel + 1), focusCount(apply + 1),
          previousPage(focusCount), nextPage(previousPage + 1), status(nextPage + 1) {}

    std::size_t showAll, cancel, apply, focusCount, previousPage, nextPage, status;
};

constexpr double tapSlop = 12;
constexpr std::size_t maximumPageRows = 12;

bool contains(Bounds bounds, Point point) {
    return bounds.west <= point.x && point.x < bounds.east &&
           bounds.south <= point.y && point.y < bounds.north;
}

OverlayScreenPath rectangle(Bounds bounds) {
    return {{{bounds.west, bounds.south}, {bounds.east, bounds.south},
             {bounds.east, bounds.north}, {bounds.west, bounds.north}}, true};
}

struct Layout {
    Layout(Point size, std::size_t page, std::size_t layerCount) {
        const auto inset = std::min({8., size.x / 24, size.y / 24});
        const auto available = size.y - 2 * inset;
        const auto scale = std::clamp(available / 150, 0.1, 1.0);
        const auto header = 46 * scale;
        rowHeight = 36 * scale;
        const auto footer = 40 * scale;
        const auto slots = std::max<std::size_t>(1, layerCount);
        const bool paged = slots > maximumPageRows || available < header + slots * rowHeight + footer;
        const auto pager = paged ? 28 * scale : 0.;
        rows = static_cast<std::size_t>(std::clamp(std::floor((available - header - footer - pager) /
            rowHeight), 1., static_cast<double>(std::min(slots, maximumPageRows))));
        pageCount = (slots - 1) / rows + 1;
        const auto width = std::min(340., size.x - 2 * inset);
        panel = {size.x - inset - width, inset, size.x - inset, inset + header + rows * rowHeight + pager + footer};
        first = std::min(page, pageCount - 1) * rows;
        rowTop = panel.south + header;
        body = {panel.west + inset, rowTop, panel.east - inset, rowTop + rows * rowHeight};
        const auto buttonWidth = (body.east - body.west) / 3;
        const auto controlsTop = body.north + pager + 2 * scale;
        for (std::size_t index = 0; index < controls.size(); ++index) {
            const auto x = body.west + index * buttonWidth;
            controls[index] = {x + scale, controlsTop, x + buttonWidth - scale, panel.north - 5 * scale};
        }
        if (pageCount > 1) {
            back = {body.west + scale, body.north + scale, body.west + buttonWidth - scale,
                    body.north + pager - scale};
            more = {body.east - buttonWidth + scale, back.south, body.east - scale, back.north};
        }
        badge = {panel.east - std::min(186., width), panel.south, panel.east, panel.south + 28 * scale};
        textScale = scale;
    }

    [[nodiscard]] Bounds row(std::size_t index) const {
        const auto top = rowTop + (index - first) * rowHeight;
        return {body.west, top, body.east, top + rowHeight - textScale};
    }

    Bounds panel, body, back, more, badge;
    std::array<Bounds, 3> controls;
    double rowTop{}, rowHeight{}, textScale{};
    std::size_t first{}, rows{}, pageCount{};
};

} // namespace

bool LayerMenuModel::setEntries(std::span<const LayerMenuEntry> entries) {
    if (std::ranges::equal(entries_, entries)) return false;
    std::vector<LayerMenuEntry> replacement(entries.begin(), entries.end());
    std::erase_if(edits_, [&](const auto& edit) {
        const auto entry = std::ranges::find(replacement, edit.first, &LayerMenuEntry::id);
        return entry == replacement.end() || entry->visible == edit.second;
    });
    entries_ = std::move(replacement);
    return true;
}

void LayerMenuModel::open() {
    edits_.clear();
    open_ = true;
}

void LayerMenuModel::cancel() {
    edits_.clear();
    open_ = false;
}

bool LayerMenuModel::visible(std::size_t index) const {
    const auto& entry = entries_[index];
    const auto edit = edits_.find(entry.id);
    return edit != edits_.end() ? edit->second : entry.visible;
}

void LayerMenuModel::stage(const LayerMenuEntry& entry, bool value) {
    if (entry.visible == value) edits_.erase(entry.id);
    else edits_.insert_or_assign(entry.id, value);
}

void LayerMenuModel::toggle(std::size_t index) {
    if (open_ && index < entries_.size()) stage(entries_[index], !visible(index));
}

void LayerMenuModel::showAll() {
    if (open_) {
        for (const auto& entry : entries_) stage(entry, true);
    }
}

std::vector<LayerVisibilityChange> LayerMenuModel::apply() {
    std::vector<LayerVisibilityChange> changes;
    changes.reserve(edits_.size());
    for (const auto& [id, visible] : edits_) changes.push_back({id, visible});
    cancel();
    return changes;
}

void LayerMenu::setEntries(std::span<const LayerMenuEntry> entries) {
    const auto previous = model_.entries();
    const auto focusedId = focus_ < previous.size() ? std::optional{previous[focus_].id} : std::nullopt;
    const auto control = focusedId ? 0 : focus_ - previous.size();
    if (!model_.setEntries(entries)) return;
    const auto current = model_.entries();
    hidden_ = !std::ranges::all_of(current, &LayerMenuEntry::visible);
    if (focusedId) {
        const auto found = std::ranges::find(current, *focusedId, &LayerMenuEntry::id);
        focus_ = found == current.end() ? 0 : static_cast<std::size_t>(found - current.begin());
    } else {
        focus_ = current.size() + control;
    }
    const Layout layout(size_, page_, current.size());
    page_ = focus_ < current.size() ? focus_ / layout.rows : std::min(page_, layout.pageCount - 1);
    changeControls();
}

void LayerMenu::setViewport(Point size) {
    size = {std::max(24., size.x), std::max(24., size.y)};
    if (size == size_) return;
    size_ = size;
    const auto count = model_.entries().size();
    const Layout layout(size_, page_, count);
    page_ = focus_ < count ? focus_ / layout.rows : std::min(page_, layout.pageCount - 1);
    changeControls();
}

std::vector<LayerVisibilityChange> LayerMenu::takeChanges() {
    return std::exchange(changes_, {});
}

void LayerMenu::changeControls() {
    redraw_ = true;
    ready_ = false;
    if (press_) press_->control.reset();
}

void LayerMenu::close() {
    model_.cancel();
    changeControls();
}

void LayerMenu::select(std::size_t control) {
    focus_ = control;
    const auto count = model_.entries().size();
    if (control < count) {
        const auto page = control / Layout(size_, page_, count).rows;
        if (page != page_) changeControls();
        page_ = page;
    }
    redraw_ = true;
}

void LayerMenu::turnPage(int direction) {
    const Layout layout(size_, page_, model_.entries().size());
    if (direction < 0 && page_ > 0) select((page_ - 1) * layout.rows);
    if (direction > 0 && page_ + 1 < layout.pageCount) select((page_ + 1) * layout.rows);
}

void LayerMenu::activate(std::size_t control) {
    const Controls actions(model_.entries().size());
    if (control < actions.showAll) {
        model_.toggle(control);
        changeControls();
    } else if (control == actions.showAll) {
        model_.showAll();
        changeControls();
    } else if (control == actions.apply) {
        changes_ = model_.apply();
        changeControls();
    } else if (control == actions.cancel) {
        close();
    } else if (control == actions.status) {
        model_.open();
        focus_ = page_ = 0;
        changeControls();
    } else {
        turnPage(control == actions.previousPage ? -1 : 1);
    }
}

std::optional<std::size_t> LayerMenu::hit(Point position) const {
    if (!ready_) return {};
    const auto count = model_.entries().size();
    const Layout layout(size_, page_, count);
    const Controls actions(count);
    if (!open()) return statusVisible_ && contains(layout.badge, position) ? std::optional{actions.status} : std::nullopt;
    for (auto index = layout.first; index < std::min(layout.first + layout.rows, count); ++index) {
        if (contains(layout.row(index), position)) return index;
    }
    for (std::size_t index = 0; index < layout.controls.size(); ++index) {
        if (contains(layout.controls[index], position)) return actions.showAll + index;
    }
    if (page_ > 0 && contains(layout.back, position)) return actions.previousPage;
    if (page_ + 1 < layout.pageCount && contains(layout.more, position)) return actions.nextPage;
    return {};
}

bool LayerMenu::pointer(const SDL_Event& event) {
    Point position;
    std::optional<Finger> finger;
    switch (event.type) {
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
        if (event.button.which == SDL_TOUCH_MOUSEID || event.button.button != SDL_BUTTON_LEFT) return open();
        position = {static_cast<double>(event.button.x), static_cast<double>(event.button.y)};
        break;
    case SDL_MOUSEMOTION:
        if (event.motion.which == SDL_TOUCH_MOUSEID) return open();
        position = {static_cast<double>(event.motion.x), static_cast<double>(event.motion.y)};
        break;
    case SDL_FINGERDOWN:
    case SDL_FINGERUP:
    case SDL_FINGERMOTION:
        if (event.tfinger.touchId == SDL_MOUSE_TOUCHID ||
            !std::isfinite(event.tfinger.x) || !std::isfinite(event.tfinger.y)) return open();
        finger = Finger{event.tfinger.touchId, event.tfinger.fingerId};
        position = {event.tfinger.x * size_.x, event.tfinger.y * size_.y};
        break;
    default: return false;
    }

    const bool down = event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_FINGERDOWN;
    const bool released = event.type == SDL_MOUSEBUTTONUP || event.type == SDL_FINGERUP;
    if (press_) {
        if (press_->finger != finger || std::hypot(position.x - press_->start.x, position.y - press_->start.y) >= tapSlop) {
            press_->control.reset();
        }
        if (released && press_->finger == finger) {
            const auto control = press_->control;
            press_.reset();
            if (control && hit(position) == control) {
                if (*control < Controls(model_.entries().size()).focusCount) select(*control);
                activate(*control);
            }
        }
        return true;
    }
    if (down) {
        const auto control = hit(position);
        if (open() || control) {
            press_ = Press{position, finger, control};
            return true;
        }
    }
    return open();
}

bool LayerMenu::handle(const SDL_Event& event) {
    if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
        press_.reset();
        return false;
    }
    if (event.type == SDL_KEYDOWN) {
        const Controls actions(model_.entries().size());
        const auto key = event.key.keysym.sym;
        const auto modifiers = event.key.keysym.mod;
        const bool modified = modifiers & (KMOD_CTRL | KMOD_GUI | KMOD_ALT);
        const bool toggle = key == SDLK_l && (modifiers & KMOD_SHIFT) && !modified;
        if (toggle && !event.key.repeat) {
            if (open()) close();
            else activate(actions.status);
            return true;
        }
        if (!open()) return false;
        if (event.key.repeat || modified) return true;
        if (key == SDLK_ESCAPE) close();
        else if (key == SDLK_HOME) select(0);
        else if (key == SDLK_END) select(actions.apply);
        else if (key == SDLK_UP || (key == SDLK_TAB && (modifiers & KMOD_SHIFT))) {
            select((focus_ + actions.focusCount - 1) % actions.focusCount);
        } else if (key == SDLK_DOWN || key == SDLK_TAB) {
            select((focus_ + 1) % actions.focusCount);
        } else if (key == SDLK_PAGEUP || key == SDLK_PAGEDOWN) {
            turnPage(key == SDLK_PAGEUP ? -1 : 1);
        } else if (ready_ && (key == SDLK_SPACE || key == SDLK_RETURN || key == SDLK_KP_ENTER)) {
            activate(focus_);
        }
        return true;
    }
    if (open() && event.type == SDL_MOUSEWHEEL) {
        if (event.wheel.y != 0 && event.wheel.which != SDL_TOUCH_MOUSEID) {
            const bool upwards = (event.wheel.y > 0) != (event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED);
            turnPage(upwards ? -1 : 1);
        }
        return true;
    }
    return pointer(event);
}

void LayerMenu::draw(Renderer& renderer, bool showStatus) {
    const auto entries = model_.entries();
    const bool showBadge = showStatus && !open() && hidden_;
    if (!redraw_ && statusVisible_ == showBadge) return;
    redraw_ = false;
    ready_ = false;
    statusVisible_ = showBadge;
    OverlayBatch batch;
    auto previous = std::move(overlays_);
    overlays_.clear();
    constexpr auto firstId = std::numeric_limits<OverlayId>::max() - 2000;
    const OverlayStyle panel{color(98, 127, 144), color(11, 27, 38, 250), 1};
    const OverlayStyle row{color(42, 70, 85), color(21, 42, 55), 1};
    const OverlayStyle focus{color(151, 215, 250), color(25, 62, 81), 2};
    const OverlayStyle primary{color(114, 187, 230), color(27, 80, 111), 1};
    const auto textColour = color(242, 247, 250);
    const auto shownColour = color(162, 227, 195);
    const auto hiddenColour = color(251, 203, 136);
    const auto count = entries.size();
    const Layout layout(size_, page_, count);
    const Controls actions(count);
    const auto scaling = layout.textScale;
    auto add = [&](OverlayGeometry geometry, OverlayStyle style, int z) {
        const auto id = firstId + overlays_.size();
        overlays_.push_back(id);
        batch.upsert.push_back({id, std::move(geometry), style, {.pickable = false, .zOrder = z}});
    };
    auto box = [&](Bounds area, OverlayStyle style, int z) { add(rectangle(area), style, z); };
    auto label = [&](Point at, std::string value, double width, double fontSize, bool left = false,
                     std::uint32_t ink = 0) {
        if (width > 2) add(OverlayAnnotation{at, std::move(value), left, width},
                           {ink ? ink : textColour, 0, 1, fontSize * scaling}, 202);
    };
    auto button = [&](Bounds area, std::string value, OverlayStyle style) {
        box(area, style, 201);
        label(area.center(), std::move(value), area.east - area.west - 6 * scaling, 14);
    };
    if (open()) {
        box(layout.panel, panel, 200);
        const auto headingX = layout.body.west + 4 * scaling;
        const auto headingWidth = layout.body.east - headingX - 4 * scaling;
        label({headingX, layout.panel.south + 14 * scaling}, "Chart layers", headingWidth, 18, true);
        const bool suppressesComposites = std::ranges::any_of(entries, [&](const LayerMenuEntry& entry) {
            return entry.suppressesCompositesWhenHidden && !model_.visible(&entry - entries.data());
        });
        const auto message = suppressesComposites ? "Filtering disables raster charts and 3D relief" :
            "Changes take effect with Apply";
        label({headingX, layout.panel.south + 34 * scaling}, message, headingWidth, 13, true);
        for (auto index = layout.first; index < std::min(layout.first + layout.rows, count); ++index) {
            const auto area = layout.row(index);
            const bool enabled = model_.visible(index);
            const auto padding = 6 * scaling;
            const auto checkSize = 16 * scaling;
            const auto centerY = area.center().y;
            const Bounds check{area.west + padding, centerY - checkSize / 2,
                               area.west + padding + checkSize, centerY + checkSize / 2};
            const auto stateWidth = std::min(54 * scaling, (area.east - area.west) / 3);
            box(area, index == focus_ ? focus : row, 201);
            box(check, enabled ? primary : panel, 202);
            if (enabled) {
                add(OverlayScreenPath{{{check.west + 3 * scaling, centerY},
                                       {check.west + 7 * scaling, centerY + 4 * scaling},
                                       {check.east - 3 * scaling, centerY - 4 * scaling}}, false},
                    {shownColour, 0, 2 * scaling}, 203);
            }
            label({check.east + padding, centerY}, entries[index].label,
                  area.east - check.east - stateWidth - 2 * padding, 15, true);
            label({area.east - stateWidth / 2 - padding, centerY}, enabled ? "Shown" : "Hidden",
                  stateWidth, 13, false, enabled ? shownColour : hiddenColour);
        }
        if (entries.empty()) {
            label(layout.body.center(), "No chart layers registered", headingWidth, 14);
        }
        if (layout.pageCount > 1) {
            if (page_ > 0) button(layout.back, "Back", row);
            if (page_ + 1 < layout.pageCount) button(layout.more, "More", row);
            label({layout.panel.center().x, layout.more.center().y},
                  std::to_string(page_ + 1) + " / " + std::to_string(layout.pageCount),
                  layout.controls.front().east - layout.controls.front().west, 13);
        }
        button(layout.controls[0], "Show all", focus_ == actions.showAll ? focus : row);
        button(layout.controls[1], "Cancel", focus_ == actions.cancel ? focus : row);
        button(layout.controls[2], "Apply", focus_ == actions.apply ? focus : primary);
    } else if (showBadge) {
        button(layout.badge, "Layers hidden · Shift+L", panel);
    }
    for (const auto id : previous) {
        if (id >= firstId + overlays_.size()) batch.remove.push_back(id);
    }
    if (!renderer.applyOverlayBatch(std::move(batch)).rejected.empty()) {
        renderer.applyOverlayBatch({{}, std::move(overlays_)});
        overlays_.clear();
        if (open()) {
            close();
            std::clog << "Chart layers menu unavailable under memory pressure\n";
        }
    }
}

void LayerMenu::presented(Renderer& renderer) {
    if (overlays_.empty()) return;
    const auto unavailable = renderer.unavailableOverlays();
    ready_ = std::ranges::none_of(overlays_, [&](OverlayId id) {
        return std::ranges::find(unavailable, id) != unavailable.end();
    });
    if (!ready_ && press_) press_->control.reset();
}

} // namespace chart
