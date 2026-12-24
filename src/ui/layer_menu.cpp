/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "ui/language.hpp"
#include "ui/layer_menu.hpp"
#include "render/renderer.hpp"

#include <SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>

namespace chart {
namespace {

struct Controls {
    explicit Controls(std::size_t layerCount)
        : showAll(layerCount), cancel(showAll + 1), apply(cancel + 1), focusCount(apply + 1),
          previousPage(focusCount), nextPage(previousPage + 1), status(nextPage + 1), packs(status + 1) {}

    std::size_t showAll, cancel, apply, focusCount, previousPage, nextPage, status, packs;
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

struct NumberControls {
    Bounds decrease, increase, value;
};

struct Layout {
    Layout(Point size, std::size_t page, std::size_t layerCount, bool touch) {
        const auto inset = std::min({8., size.x / 24, size.y / 24});
        const auto available = size.y - 2 * inset;
        const auto scale = std::clamp(available / 150, 0.1, 1.0);
        const auto header = (touch ? 50 : 46) * scale;
        rowHeight = (touch ? 48 : 36) * scale;
        const auto footer = (touch ? 54 : 40) * scale;
        const auto slots = std::max<std::size_t>(1, layerCount);
        const bool paged = slots > maximumPageRows || available < header + slots * rowHeight + footer;
        // A phone on its side has width to spare: one row holds every button, and
        // the layers use two columns where both stay readable.
        const bool wide = touch && paged && available < 420 && size.x >= 500;
        const std::size_t columns = wide && size.x >= 630 ? 2 : 1;
        const auto pager = paged && !wide ? (touch ? 50 : 28) * scale : 0.;
        lines = static_cast<std::size_t>(std::clamp(std::floor((available - header - footer - pager) /
            rowHeight), 1., static_cast<double>(std::min(slots, maximumPageRows))));
        rows = lines * columns;
        pageCount = (slots - 1) / rows + 1;
        const auto width = std::min(wide ? 760. : touch ? 420. : 340., size.x - 2 * inset);
        panel = {size.x - inset - width, inset, size.x - inset, inset + header + lines * rowHeight + pager + footer};
        first = std::min(page, pageCount - 1) * rows;
        rowTop = panel.south + header;
        body = {panel.west + inset, rowTop, panel.east - inset, rowTop + lines * rowHeight};
        columnWidth = (body.east - body.west) / double(columns);
        const auto buttonWidth = (body.east - body.west) / (wide ? 6 : 3);
        const auto controlsTop = body.north + pager + 2 * scale;
        for (std::size_t index = 0; index < controls.size(); ++index) {
            const auto x = body.west + (index + (wide ? 3 : 0)) * buttonWidth;
            controls[index] = {x + scale, controlsTop, x + buttonWidth - scale, panel.north - 5 * scale};
        }
        if (pageCount > 1) {
            const auto top = wide ? controlsTop : body.north + scale;
            const auto bottom = wide ? controls.front().north : body.north + pager - scale;
            const auto cell = [&](double index) -> Bounds {
                const auto x = body.west + index * buttonWidth;
                return {x + scale, top, x + buttonWidth - scale, bottom};
            };
            back = cell(0);
            pageNumber = cell(1);
            more = cell(2);
        }
        badge = {panel.east - std::min(186., width), panel.south, panel.east, panel.south + (touch ? 44 : 28) * scale};
        textScale = scale;
        numberButton = touch ? 48 : 34;
    }

    [[nodiscard]] Bounds row(std::size_t index) const {
        const auto slot = index - first;
        const auto top = rowTop + (slot % lines) * rowHeight;
        const auto west = body.west + (slot / lines) * columnWidth;
        return {west, top, west + columnWidth - (columnWidth < body.east - body.west ? textScale : 0),
                top + rowHeight - textScale};
    }

    [[nodiscard]] NumberControls numeric(Bounds area) const {
        const auto width = area.east - area.west;
        const auto padding = std::min(5 * textScale, width / 20);
        const auto button = std::min(numberButton * textScale, width / 6);
        const auto value = std::min(64 * textScale, width / 3);
        const auto right = area.east - padding;
        const auto top = area.south + padding;
        const auto bottom = area.north - padding;
        return {{right - 2 * button - value, top, right - button - value, bottom},
                {right - button, top, right, bottom},
                {right - button - value, top, right - button, bottom}};
    }

    Bounds packs() const {
        return {std::max(panel.west, panel.east - 86), panel.south + 2,
                panel.east - 4, rowTop - 3};
    }

    Bounds panel, body, back, pageNumber, more, badge;
    std::array<Bounds, 3> controls;
    double rowTop{}, rowHeight{}, columnWidth{}, textScale{}, numberButton{34};
    // A page holds rows of layers, stacked in columns of so many lines.
    std::size_t first{}, rows{}, lines{}, pageCount{};
};

} // namespace

bool LayerMenuModel::setEntries(std::span<const LayerMenuEntry> entries) {
    if (std::ranges::equal(entries_, entries)) return false;
    std::vector<LayerMenuEntry> replacement(entries.begin(), entries.end());
    for (const auto& entry : replacement) {
        if (!entry.number) continue;
        const auto& n = *entry.number;
        if (!std::isfinite(n.minimum) || !std::isfinite(n.maximum) || !std::isfinite(n.value) ||
            !std::isfinite(n.step) || n.step <= 0 || n.minimum > n.value || n.value > n.maximum ||
            n.precision > 6 || entry.exclusiveGroup) {
            throw std::invalid_argument("Invalid Layers panel numeric control");
        }
    }
    for (auto edit = edits_.begin(); edit != edits_.end();) {
        const auto entry = std::ranges::find(replacement, edit->first, &LayerMenuEntry::id);
        bool retain{};
        if (entry != replacement.end()) {
            if (const auto value = std::get_if<float>(&edit->second); value && entry->number) {
                const auto& number = *entry->number;
                *value = std::clamp(*value, number.minimum, number.maximum);
                retain = *value != number.value;
            } else if (const auto value = std::get_if<bool>(&edit->second); value && !entry->number) {
                retain = *value != entry->visible;
            }
        }
        if (retain) ++edit;
        else edit = edits_.erase(edit);
    }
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
    return edit != edits_.end() && !entry.number ? std::get<bool>(edit->second) : entry.visible;
}

std::optional<float> LayerMenuModel::number(std::size_t index) const {
    if (index >= entries_.size() || !entries_[index].number) return {};
    const auto& entry = entries_[index];
    const auto edit = edits_.find(entry.id);
    return edit != edits_.end() ? std::get<float>(edit->second) : entry.number->value;
}

void LayerMenuModel::stage(const LayerMenuEntry& entry, bool value) {
    if (entry.visible == value) edits_.erase(entry.id);
    else edits_.insert_or_assign(entry.id, value);
}

void LayerMenuModel::toggle(std::size_t index) {
    if (!open_ || index >= entries_.size() || entries_[index].number) return;
    const auto& selected = entries_[index];
    if (!selected.exclusiveGroup) {
        stage(selected, !visible(index));
        return;
    }
    for (const auto& entry : entries_) {
        if (entry.exclusiveGroup == selected.exclusiveGroup) stage(entry, entry.id == selected.id);
    }
}

bool LayerMenuModel::adjust(std::size_t index, int steps) {
    if (!open_ || steps == 0) return false;
    const auto old = number(index);
    if (!old) return false;
    const auto& entry = entries_[index];
    const auto& config = *entry.number;
    const auto scale = std::pow(10.0, config.precision);
    const auto candidate = std::round((*old + steps * static_cast<double>(config.step)) * scale) / scale;
    const auto bounded = static_cast<float>(std::clamp(candidate, static_cast<double>(config.minimum),
                                                       static_cast<double>(config.maximum)));
    if (bounded == *old) return false;
    if (bounded == config.value) edits_.erase(entry.id);
    else edits_.insert_or_assign(entry.id, bounded);
    return true;
}

void LayerMenuModel::showAll() {
    if (open_) {
        for (const auto& entry : entries_) {
            if (!entry.exclusiveGroup && !entry.number && !entry.tool) stage(entry, true);
        }
    }
}

std::vector<LayerVisibilityChange> LayerMenuModel::apply() {
    std::vector<LayerVisibilityChange> changes;
    changes.reserve(edits_.size());
    for (const auto& [id, edit] : edits_) {
        if (const auto value = std::get_if<float>(&edit)) changes.push_back({id, true, *value});
        else changes.push_back({id, std::get<bool>(edit)});
    }
    cancel();
    return changes;
}

void LayerMenu::setEntries(std::span<const LayerMenuEntry> entries) {
    const auto previous = model_.entries();
    const auto focusedId = focus_ < previous.size() ? std::optional{previous[focus_].id} : std::nullopt;
    const auto control = focusedId ? 0 : focus_ - previous.size();
    if (!model_.setEntries(entries)) return;
    const auto current = model_.entries();
    hidden_ = std::ranges::any_of(current, [](const LayerMenuEntry& entry) {
        return entry.notifyWhenHidden && !entry.exclusiveGroup && !entry.number && !entry.visible;
    });
    if (focusedId) {
        const auto found = std::ranges::find(current, *focusedId, &LayerMenuEntry::id);
        focus_ = found == current.end() ? 0 : static_cast<std::size_t>(found - current.begin());
    } else {
        focus_ = current.size() + control;
    }
    const Layout layout(size_, page_, current.size(), touch_);
    page_ = focus_ < current.size() ? focus_ / layout.rows : std::min(page_, layout.pageCount - 1);
    changeControls();
}

void LayerMenu::setViewport(Point size, double bottomInset) {
    // SDL touch coordinates are normalized to the entire window.
    windowHeight_ = size.y;
    size = {std::max(24., size.x), std::max(24., size.y - bottomInset)};
    if (size == size_) return;
    size_ = size;
    const auto count = model_.entries().size();
    const Layout layout(size_, page_, count, touch_);
    page_ = focus_ < count ? focus_ / layout.rows : std::min(page_, layout.pageCount - 1);
    changeControls();
}

void LayerMenu::setTouch(bool touch) {
    if (touch_ == touch) return;
    touch_ = touch;
    const auto count = model_.entries().size();
    const Layout layout(size_, page_, count, touch_);
    page_ = focus_ < count ? focus_ / layout.rows : std::min(page_, layout.pageCount - 1);
    changeControls();
}

std::vector<LayerVisibilityChange> LayerMenu::takeChanges() {
    return std::exchange(changes_, {});
}

void LayerMenu::changeControls() {
    redraw_ = true;
    ready_ = false;
    if (press_) press_->target.reset();
}

void LayerMenu::close() {
    model_.cancel();
    changeControls();
}

void LayerMenu::select(std::size_t control) {
    focus_ = control;
    const auto count = model_.entries().size();
    if (control < count) {
        const auto page = control / Layout(size_, page_, count, touch_).rows;
        if (page != page_) changeControls();
        page_ = page;
    }
    redraw_ = true;
}

void LayerMenu::turnPage(int direction) {
    const Layout layout(size_, page_, model_.entries().size(), touch_);
    if (direction < 0 && page_ > 0) select((page_ - 1) * layout.rows);
    if (direction > 0 && page_ + 1 < layout.pageCount) select((page_ + 1) * layout.rows);
}

void LayerMenu::activate(Target target) {
    const Controls actions(model_.entries().size());
    const auto control = target.control;
    if (target.adjustment) {
        if (model_.adjust(control, target.adjustment)) changeControls();
        return;
    }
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
    } else if (control == actions.packs) {
        packRequest_ = true;
    } else if (control == actions.status) {
        model_.open();
        focus_ = page_ = 0;
        changeControls();
    } else {
        turnPage(control == actions.previousPage ? -1 : 1);
    }
}

std::optional<LayerMenu::Target> LayerMenu::hit(Point position) const {
    if (!ready_) return {};
    const auto count = model_.entries().size();
    const Layout layout(size_, page_, count, touch_);
    const Controls actions(count);
    if (!open()) return statusVisible_ && contains(layout.badge, position) ? std::optional{Target{actions.status}} : std::nullopt;
    if (contains(layout.packs(), position)) return Target{actions.packs};
    for (auto index = layout.first; index < std::min(layout.first + layout.rows, count); ++index) {
        const auto area = layout.row(index);
        if (!contains(area, position)) continue;
        if (model_.entries()[index].number) {
            const auto numeric = layout.numeric(area);
            if (contains(numeric.decrease, position)) return Target{index, -1};
            if (contains(numeric.increase, position)) return Target{index, 1};
        }
        return Target{index};
    }
    for (std::size_t index = 0; index < layout.controls.size(); ++index) {
        if (contains(layout.controls[index], position)) return Target{actions.showAll + index};
    }
    if (page_ > 0 && contains(layout.back, position)) return Target{actions.previousPage};
    if (page_ + 1 < layout.pageCount && contains(layout.more, position)) return Target{actions.nextPage};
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
        position = {event.tfinger.x * size_.x, event.tfinger.y * windowHeight_};
        break;
    default: return false;
    }

    const bool down = event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_FINGERDOWN;
    const bool released = event.type == SDL_MOUSEBUTTONUP || event.type == SDL_FINGERUP;
    if (press_) {
        if (press_->finger != finger || std::hypot(position.x - press_->start.x, position.y - press_->start.y) >= tapSlop) {
            press_->target.reset();
        }
        if (released && press_->finger == finger) {
            const auto target = press_->target;
            const Point moved{position.x - press_->start.x, position.y - press_->start.y};
            press_.reset();
            // A finger has no wheel. A swipe turns the page like a book or a list.
            if (open() && finger && std::max(std::abs(moved.x), std::abs(moved.y)) > 40) {
                turnPage((std::abs(moved.x) > std::abs(moved.y) ? moved.x : moved.y) < 0 ? 1 : -1);
                return true;
            }
            if (target && hit(position) == target) {
                if (target->control < Controls(model_.entries().size()).focusCount) select(target->control);
                activate(*target);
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
            else activate({actions.status});
            return true;
        }
        if (!open()) return false;
        if (!modified && (key == SDLK_LEFT || key == SDLK_RIGHT)) {
            activate({focus_, key == SDLK_LEFT ? -1 : 1});
            return true;
        }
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
            activate({focus_});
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
    const Layout layout(size_, page_, count, touch_);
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
        label({headingX, layout.panel.south + (touch_ ? 17 : 14) * scaling}, ui::tr("Layers"), headingWidth - 86, 18, true);
        button(layout.packs(), "Packs", primary);
        const bool suppressesComposites = std::ranges::any_of(entries, [&](const LayerMenuEntry& entry) {
            return entry.suppressesCompositesWhenHidden && !model_.visible(&entry - entries.data());
        });
        const auto message = suppressesComposites ? ui::tr("Filtering disables composite chart images") :
            ui::tr("Changes take effect with Apply");
        label({headingX, layout.panel.south + (touch_ ? 37 : 34) * scaling}, message, headingWidth - 86, 13, true);
        for (auto index = layout.first; index < std::min(layout.first + layout.rows, count); ++index) {
            const auto area = layout.row(index);
            const auto padding = 6 * scaling;
            box(area, index == focus_ ? focus : row, 201);
            if (const auto value = model_.number(index)) {
                const auto numeric = layout.numeric(area);
                const auto& config = *entries[index].number;
                std::ostringstream text;
                text.imbue(std::locale::classic());
                text << std::fixed << std::setprecision(static_cast<int>(config.precision)) << *value << config.suffix;
                label({area.west + padding, area.center().y}, entries[index].label,
                      numeric.decrease.west - area.west - 2 * padding, 15, true);
                button(numeric.decrease, "−", *value > config.minimum ? primary : panel);
                label(numeric.value.center(), text.str(), numeric.value.east - numeric.value.west, 13);
                button(numeric.increase, "+", *value < config.maximum ? primary : panel);
                continue;
            }
            const bool enabled = model_.visible(index);
            const auto checkSize = 16 * scaling;
            const auto centerY = area.center().y;
            const Bounds check{area.west + padding, centerY - checkSize / 2,
                               area.west + padding + checkSize, centerY + checkSize / 2};
            const auto stateWidth = std::min((ui::language() == "en" ? 54 : 82) * scaling, (area.east - area.west) / 3);
            box(check, enabled ? primary : panel, 202);
            if (enabled) {
                add(OverlayScreenPath{{{check.west + 3 * scaling, centerY},
                                       {check.west + 7 * scaling, centerY + 4 * scaling},
                                       {check.east - 3 * scaling, centerY - 4 * scaling}}, false},
                    {shownColour, 0, 2 * scaling}, 203);
            }
            label({check.east + padding, centerY}, entries[index].label,
                  area.east - check.east - stateWidth - 2 * padding, 15, true);
            const auto state = entries[index].exclusiveGroup ? (enabled ? ui::tr("Active") : "") :
                (enabled ? ui::tr("Shown") : ui::tr("Hidden"));
            label({area.east - stateWidth / 2 - padding, centerY}, state,
                  stateWidth, 13, false, enabled ? shownColour : hiddenColour);
        }
        if (entries.empty()) {
            label(layout.body.center(), ui::tr("No chart layers registered"), headingWidth, 14);
        }
        if (layout.pageCount > 1) {
            if (page_ > 0) button(layout.back, ui::tr("Back"), row);
            if (page_ + 1 < layout.pageCount) button(layout.more, ui::tr("More"), row);
            label(layout.pageNumber.center(),
                  std::to_string(page_ + 1) + " / " + std::to_string(layout.pageCount),
                  layout.pageNumber.east - layout.pageNumber.west, 13);
        }
        button(layout.controls[0], ui::tr("Show all"), focus_ == actions.showAll ? focus : row);
        button(layout.controls[1], ui::tr("Cancel"), focus_ == actions.cancel ? focus : row);
        button(layout.controls[2], ui::tr("Apply"), focus_ == actions.apply ? focus : primary);
    } else if (showBadge) {
        button(layout.badge, ui::tr("Layers hidden") + (touch_ ? "" : " · Shift+L"), panel);
    }
    for (const auto id : previous) {
        if (id >= firstId + overlays_.size()) batch.remove.push_back(id);
    }
    if (!renderer.applyUiBatch(std::move(batch)).rejected.empty()) {
        renderer.applyUiBatch({{}, std::move(overlays_)});
        overlays_.clear();
        if (open()) {
            close();
            std::clog << "Chart layers menu unavailable under memory pressure\n";
        }
    }
}

void LayerMenu::presented(Renderer& renderer) {
    if (overlays_.empty()) return;
    const auto unavailable = renderer.unavailableUi();
    ready_ = std::ranges::none_of(overlays_, [&](OverlayId id) {
        return std::ranges::find(unavailable, id) != unavailable.end();
    });
    if (!ready_ && press_) press_->target.reset();
}

} // namespace chart
