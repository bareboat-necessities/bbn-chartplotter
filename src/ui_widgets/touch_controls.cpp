/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "touch_controls.hpp"
#include <chart_api/chart/widgets/panel_colors.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace chart::widgets {
namespace {

// A fingertip rolls while it presses.
constexpr double tapSlop = 16;
constexpr double margin = 8, buttonGap = 8;
constexpr double headerHeight = 48;
// Holding a symbol only shows its name, in milliseconds.
constexpr std::uint32_t holdTime = 700;

struct Colors {
    std::uint32_t base, edge, control, pressed, ink, accent, disabled, primary;
};

Colors colors(ChartPalette palette) {
    const auto [base, edge, control, ink] = panelColors(palette);
    const auto with = [&](std::uint32_t pressed, std::uint32_t accent, std::uint32_t disabled, std::uint32_t primary) {
        return Colors{withAlpha(base, 250), edge, withAlpha(control, 246), pressed, ink, accent, disabled, primary};
    };
    if (palette == ChartPalette::night)
        return with(color(110, 52, 40), color(236, 141, 64), color(104, 66, 56), color(84, 40, 31));
    if (palette == ChartPalette::dusk)
        return with(color(58, 98, 122), color(132, 203, 204), color(104, 118, 128), color(38, 84, 104));
    return with(color(58, 112, 145), color(140, 233, 208), color(118, 136, 147), color(27, 90, 126));
}

} // namespace

double TouchControls::buttonSide(Point size, double scale) {
    // Three of them have to fit in a small window.
    return std::min(buttonSize * scale, std::max(buttonSize, std::min(size.x, size.y) / 5));
}

Bounds TouchControls::tile(SDL_Keycode key, Uint16 modifiers) const {
    if (menuOpen())
        for (const auto& control : controls_)
            if (control.kind == Control::Kind::key && control.key == key && control.modifiers == modifiers)
                return control.area;
    return {};
}

void TouchControls::setMenu(bool open) {
    if (menu_ == open) return;
    menu_ = open;
    explained_.reset();
    if (press_) press_->control.reset();
    arrange();
}

void TouchControls::layout(Frame frame) {
    if (frame == frame_) return;
    const bool resized = frame.size != frame_.size;
    const bool magnified = frame.magnification != frame_.magnification;
    frame_ = std::move(frame);
    visible_ = frame_.allow && frame_.size.x >= 200 && frame_.size.y >= 200;
    if (!visible_ || (resized && !magnified) || !frame_.editor.empty()) menu_ = false;
    if ((!visible_ || resized) && press_) press_->control.reset();
    arrange();
}

void TouchControls::arrange() {
    const auto previous = std::exchange(controls_, {});
    sheet_ = buttons_ = {};
    if (visible_) {
        if (!frame_.editor.empty()) arrangeKeypad();
        else if (menu_) arrangeMenu();
        else if (frame_.zoom) arrangeButtons();
    }
    // A changed value keeps its button, but never move another under the finger.
    const bool moved = !std::ranges::equal(previous, controls_, {}, &Control::area, &Control::area);
    if (moved) {
        ready_ = false;
        explained_.reset();
        if (press_) press_->control.reset();
    }
    redraw_ = true;
}

Bounds TouchControls::buttonArea(Point size, double top, double bottom, double scale) {
    // The menu stays nearest to the thumb. Short windows use a row, moved beside
    // the ruler where the two would meet.
    const auto side = buttonSide(size, scale), length = 3 * side + 2 * buttonGap;
    const auto south = bottom - margin, room = south - top;
    if (south < side) return {};
    const auto shift = room < side && size.x >= 5 * (side + buttonGap) ? side + buttonGap : 0;
    const auto east = size.x - 10 - shift;
    if (room >= length) return {east - side, south - length, east, south};
    return {std::max(margin, east - length), south - side, east, south};
}

void TouchControls::arrangeButtons() {
    const auto side = buttonSide(frame_.size, frame_.buttonScale);
    const auto area = buttonArea(frame_.size, frame_.top, frame_.bottom, frame_.buttonScale);
    if (!area.valid()) return;
    const bool column = area.north - area.south > area.east - area.west;
    const std::array keys{std::pair{Icon::menu, SDL_Keycode{}}, std::pair{Icon::minus, SDL_Keycode{SDLK_MINUS}},
                          std::pair{Icon::plus, SDL_Keycode{SDLK_PLUS}}};
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const auto offset = (side + buttonGap) * double(i);
        const auto x = area.east - side - (column ? 0 : offset), y = area.north - side - (column ? offset : 0);
        const auto [icon, key] = keys[i];
        controls_.push_back({.kind = icon == Icon::menu ? Control::Kind::toggleMenu : Control::Kind::key,
                             .area = {x, y, x + side, y + side}, .icon = icon, .key = key});
    }
    buttons_ = area;
}

void TouchControls::arrangeMenu() {
    if (frame_.tiles.empty()) return;
    constexpr double gap = 4, groupGap = 6;
    // Symbols need little room. Named tiles take twice as much of a wide sheet.
    const auto growth = std::clamp(frame_.buttonScale, 1., 1.5);
    const bool wide = frame_.size.x >= 480;
    const auto width = std::min(frame_.size.x - margin, (wide ? 600. : 420.) * growth);
    const auto named = [](const Tile& tile) { return tile.named || tile.symbol.empty(); };
    struct Place { std::size_t row, column, span, group; };
    std::vector<Place> places;
    std::size_t columns = wide ? 8 : 4;
    const auto arrange = [&] {
        places.clear();
        std::size_t row = 0, column = 0, group = 0;
        for (std::size_t i = 0; i < frame_.tiles.size(); ++i) {
            const auto& tile = frame_.tiles[i];
            const auto span = named(tile) ? columns / 4 : 1;
            const bool next = i && tile.group != frame_.tiles[i - 1].group;
            if (next || column + span > columns) {
                ++row;
                column = 0;
                group += next;
            }
            places.push_back({row, column, span, group});
            column += span;
            // The last named tile of a group fills its row.
            const bool last = i + 1 == frame_.tiles.size() || frame_.tiles[i + 1].group != tile.group;
            if (last && named(tile) && !tile.symbol.empty()) places.back().span = columns - places.back().column;
        }
    };
    const auto room = frame_.sheetBottom - margin - headerHeight - margin;
    const auto rowHeight = [&](double between) {
        return (room - between * double(places.back().group)) / double(places.back().row + 1);
    };
    arrange();
    // A short window has more room for columns than for rows, and none to spare between groups.
    if (!wide && rowHeight(groupGap) < 44) {
        columns = 8;
        arrange();
    }
    const auto between = rowHeight(groupGap) < 40 ? 0 : groupGap;
    const auto rows = places.back().row + 1;
    const auto offset = between * double(places.back().group);
    const auto stride = std::min(rowHeight(between), std::clamp(60 * frame_.buttonScale, 46., 90.));
    // Beside the button that opened it, which leaves the chart in view on a wide screen.
    const auto west = wide ? frame_.size.x - margin / 2 - width : std::floor((frame_.size.x - width) / 2);
    const auto top = frame_.sheetBottom - margin / 2 - stride * double(rows) - offset - margin / 2 - headerHeight;
    sheet_ = {west, top, west + width, frame_.sheetBottom - margin / 2};
    controls_.push_back({.kind = Control::Kind::toggleMenu,
        .area = {sheet_.east - 60, top, sheet_.east - margin / 2, top + headerHeight}, .icon = Icon::close});
    const auto unit = (width - margin + gap) / double(columns);
    for (std::size_t i = 0; i < frame_.tiles.size(); ++i) {
        const auto& tile = frame_.tiles[i];
        const auto& place = places[i];
        const auto x = west + margin / 2 + unit * double(place.column);
        const auto y = top + headerHeight + stride * double(place.row) + between * double(place.group);
        controls_.push_back({.kind = Control::Kind::key,
            .area = {x, y, x + unit * double(place.span) - gap, y + stride - gap},
            .label = tile.title, .value = tile.value, .key = tile.key, .modifiers = tile.modifiers,
            .enabled = tile.enabled, .stay = tile.stay, .symbol = tile.symbol, .state = tile.state,
            .on = tile.on, .named = named(tile)});
    }
}

void TouchControls::arrangeKeypad() {
    constexpr double gap = 4;
    constexpr std::size_t rows = 4, columns = 4;
    const auto width = std::min(frame_.size.x - margin, 380.);
    const auto available = frame_.sheetBottom - margin - headerHeight - margin;
    const auto stride = std::clamp(available / double(rows), 24., std::clamp(58 * frame_.buttonScale, 46., 90.));
    const auto west = std::floor((frame_.size.x - width) / 2);
    const auto top = frame_.sheetBottom - margin - stride * double(rows) - headerHeight;
    sheet_ = {west, top, west + width, frame_.sheetBottom - margin / 2};
    const auto keyWidth = (width - margin + gap) / double(columns);
    const auto area = [&](std::size_t column, std::size_t row, std::size_t span = 1) -> Bounds {
        const auto x = west + margin / 2 + keyWidth * double(column);
        const auto y = top + headerHeight + stride * double(row);
        return {x, y, x + keyWidth * double(span) - gap, y + stride - gap};
    };
    constexpr std::array digits{"1", "2", "3", "4", "5", "6", "7", "8", "9"};
    for (std::size_t i = 0; i < digits.size(); ++i)
        controls_.push_back({.kind = Control::Kind::text, .area = area(i % 3, i / 3), .label = digits[i]});
    controls_.push_back({.kind = Control::Kind::text, .area = area(0, 3, 2), .label = "0"});
    controls_.push_back({.kind = Control::Kind::text, .area = area(2, 3), .label = "."});
    controls_.push_back({.area = area(3, 0), .icon = Icon::erase, .key = SDLK_BACKSPACE});
    controls_.push_back({.area = area(3, 1), .label = frame_.labels.cancel, .key = SDLK_ESCAPE});
    auto apply = area(3, 2);
    apply.north = area(3, 3).north;
    controls_.push_back({.area = apply, .label = frame_.labels.apply, .key = SDLK_RETURN, .primary = true});
}

std::optional<std::size_t> TouchControls::hit(Point position) const {
    for (std::size_t i = 0; i < controls_.size(); ++i)
        if (contains(controls_[i].area, position)) return i;
    return {};
}

void TouchControls::explain(std::optional<std::size_t> control) {
    if (control && controls_[*control].label.empty()) control.reset();
    if (std::exchange(explained_, control) != control) redraw_ = true;
}

void TouchControls::activate(const Control& control) {
    if (!control.enabled) return;
    if (control.kind == Control::Kind::toggleMenu) {
        setMenu(!menu_);
        return;
    }
    SDL_Event event{};
    if (control.kind == Control::Kind::text) {
        event.type = SDL_TEXTINPUT;
        event.text.text[0] = control.label.front();
    } else if (control.key == SDLK_UNKNOWN) {
        event.type = SDL_QUIT;
    } else {
        event.type = SDL_KEYDOWN;
        event.key.state = SDL_PRESSED;
        event.key.keysym.sym = control.key;
        event.key.keysym.mod = control.modifiers;
    }
    input_.push_back(event);
    if (!control.stay) setMenu(false);
}

std::optional<SDL_Event> TouchControls::takeInput() {
    if (input_.empty()) return {};
    const auto event = input_.front();
    input_.pop_front();
    return event;
}

bool TouchControls::handle(const SDL_Event& event, bool mapGesture) {
    if (event.type == SDL_WINDOWEVENT) {
        if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST && std::exchange(press_, {})) redraw_ = true;
        return false;
    }
    if (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_ESCAPE && menuOpen()) {
        setMenu(false);
        return true;
    }
    if (!visible_ && !press_) return false;
    const auto input = pointerEvent(event, frame_.size);
    if (!input) return false;
    using Phase = PointerEvent::Phase;
    const auto phase = input->phase;
    const auto position = input->position;
    if (phase == Phase::wheel || (phase != Phase::move && !input->primary())) return menuOpen();
    if (press_) {
        const bool owner = press_->finger == input->finger;
        if (phase == Phase::down || (owner && std::hypot(position.x - press_->start.x, position.y - press_->start.y) > tapSlop)) {
            if (std::exchange(press_->control, {})) redraw_ = true;
        }
        if (phase == Phase::up && owner) {
            const auto [target, finger, start, time] = *std::exchange(press_, {});
            redraw_ = true;
            // A symbol can be looked up without doing what it stands for.
            const bool held = target && menuOpen() && !controls_[*target].named && !controls_[*target].label.empty() &&
                event.common.timestamp - time >= holdTime;
            // Copy the control, because activating it can replace the row.
            if (target && !held && hit(position) == target) activate(Control(controls_[*target]));
        }
        return true;
    }
    const bool overSheet = sheet_.valid() && contains(sheet_, position);
    const auto target = hit(position);
    if (menuOpen() && (phase == Phase::down || !input->finger)) explain(target);
    if (phase != Phase::down) return menuOpen();
    if (!menuOpen() && !overSheet && (!target || mapGesture)) return false;
    press_ = Press{ready_ ? target : std::nullopt, input->finger, position, event.common.timestamp};
    redraw_ = true;
    // The chart beside the menu closes it, as the first tap there would be blind.
    if (menuOpen() && !overSheet) setMenu(false);
    return true;
}

std::optional<OverlayBatch> TouchControls::draw() {
    if (!std::exchange(redraw_, false)) return {};
    const auto ink = colors(frame_.palette);
    auto paint = overlays_.painter();
    // The status bar uses 109 and the Layers panel 200.
    const int level = sheet_.valid() ? 120 : 99;
    const auto text = [&](Point position, const std::string& value, double width, double size, std::uint32_t tint,
                          bool left = false) {
        if (!value.empty() && width > 4) paint.text(position, value, width, size, tint, level + 3, left);
    };
    if (sheet_.valid()) {
        paint.box(sheet_, {ink.edge, ink.base, 1}, level, 10);
        auto heading = menu_ ? frame_.labels.menu : frame_.editor;
        if (menu_ && explained_) {
            const auto& control = controls_[*explained_];
            heading = control.label;
            if (const auto& state = control.state.empty() ? control.value : control.state; !state.empty())
                heading += "  ·  " + state;
        } else if (menu_ && !frame_.labels.hint.empty()) {
            text({sheet_.west + 14, sheet_.south + 36}, frame_.labels.hint, sheet_.east - sheet_.west - 84, 12,
                 ink.accent, true);
        }
        const bool hinted = menu_ && !explained_ && !frame_.labels.hint.empty();
        text({sheet_.west + 14, sheet_.south + (hinted ? 17 : headerHeight / 2)}, heading,
             sheet_.east - sheet_.west - (menu_ ? 84 : 28), menu_ ? 17 : 20, explained_ ? ink.accent : ink.ink, true);
    }
    const auto drawn = sheet_.valid() ? 1. : buttonSide(frame_.size, frame_.buttonScale) / buttonSize;
    for (std::size_t i = 0; i < controls_.size(); ++i) {
        const auto& control = controls_[i];
        const auto& area = control.area;
        const bool pressed = press_ && press_->control == i && control.enabled;
        const auto tint = control.enabled ? ink.ink : ink.disabled;
        const bool emergency = control.symbol == "alarm-pob";
        const auto alert = frame_.palette == ChartPalette::night ? color(100, 22, 12) : color(156, 28, 36);
        const bool lit = control.on.value_or(false) && control.enabled;
        paint.box(area, {lit ? ink.accent : ink.edge, pressed ? ink.pressed : emergency ? alert :
                         control.primary || lit ? ink.primary : control.enabled ? ink.control : ink.base,
                         lit ? 2. : 1.}, level + 1, 8);
        if (control.on && control.enabled) {
            // A lamp, so that a switch does not depend on color alone.
            const Point lamp{area.east - 10, area.south + 10};
            paint.box({lamp.x - 4, lamp.y - 4, lamp.x + 4, lamp.y + 4}, {ink.accent, lit ? ink.accent : 0U, 1.5},
                      level + 2, 4);
        }
        auto c = area.center();
        const auto stroke = [&](std::initializer_list<Point> points) {
            OverlayScreenPath path{points, false};
            for (auto& p : path.points) p = {p.x * drawn + c.x, p.y * drawn + c.y};
            paint.add(std::move(path), {tint, 0, 2.6 * drawn}, level + 2);
        };
        const auto symbol = [&](const char* name) {
            paint.add(OverlayAnnotation{c, name, false, 0, OverlayAnnotation::Style::openBridge},
                      {tint, 0, 1, 30 * drawn}, level + 2);
        };
        switch (control.icon) {
        case Icon::none: break;
        case Icon::plus:
            stroke({{0, -9}, {0, 9}});
            [[fallthrough]];
        case Icon::minus:
            stroke({{-9, 0}, {9, 0}});
            break;
        case Icon::menu: symbol("menu-iec"); break;
        case Icon::close: symbol("close-google"); break;
        case Icon::erase: symbol("backspace-google"); break;
        }
        const auto width = area.east - area.west - 10;
        const auto height = area.north - area.south;
        if (!control.symbol.empty()) {
            const auto caption = control.named ? control.label : control.value;
            const auto side = std::min(caption.empty() ? 28. : 24., height * (caption.empty() ? .6 : .46));
            const Point icon{c.x, caption.empty() ? c.y : area.south + height * .34};
            paint.add(OverlayAnnotation{icon, control.symbol, false, 0, OverlayAnnotation::Style::openBridge},
                      {emergency ? tint : !control.enabled ? ink.disabled : control.on == false ? ink.ink : ink.accent,
                       0, 1, side}, level + 2);
            text({c.x, area.south + height * .78}, caption, width, std::min(13., height * .27),
                 control.named || !control.enabled ? tint : ink.accent);
            continue;
        }
        if (control.value.empty()) {
            text(c, control.label, width, control.kind == Control::Kind::text ? std::min(22., height * .6) : 14, tint);
        } else {
            const auto size = std::min(14., height * .33);
            text({c.x, area.south + height * .32}, control.label, width, size, tint);
            text({c.x, area.south + height * .72}, control.value, width, size, control.enabled ? ink.accent : ink.disabled);
        }
    }
    auto batch = overlays_.replace(std::move(paint));
    if (batch.upsert.empty() && batch.remove.empty()) return {};
    ready_ = false;
    return batch;
}

void TouchControls::presented(std::span<const OverlayId> unavailable) {
    ready_ = !overlays_.empty() && !overlays_.missing(unavailable);
    if (!ready_ && press_) press_->control.reset();
}

OverlayBatch TouchControls::reject() {
    ready_ = false;
    menu_ = false;
    press_.reset();
    // Retry with the next frame that changes anything.
    redraw_ = true;
    return overlays_.clear();
}

} // namespace chart::widgets
