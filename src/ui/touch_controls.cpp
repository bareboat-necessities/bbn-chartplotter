/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "ui/language.hpp"
#include "ui/touch_controls.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace chart::app {
namespace {

constexpr auto firstId = std::numeric_limits<OverlayId>::max() - 11'000;
// A fingertip rolls while it presses.
constexpr double tapSlop = 16;
constexpr double margin = 8;
constexpr double headerHeight = 48;

struct Colors {
    std::uint32_t base, edge, control, pressed, ink, accent, disabled, primary;
};

Colors colors(ChartPalette palette) {
    if (palette == ChartPalette::night) return {
        color(21, 12, 13, 250), color(104, 54, 45), color(48, 25, 23, 246), color(110, 52, 40), color(223, 148, 113),
        color(236, 141, 64), color(104, 66, 56), color(84, 40, 31)};
    if (palette == ChartPalette::dusk) return {
        color(12, 23, 34, 250), color(72, 94, 112), color(30, 52, 68, 246), color(58, 98, 122), color(222, 229, 233),
        color(132, 203, 204), color(104, 118, 128), color(38, 84, 104)};
    return {color(11, 27, 38, 250), color(98, 127, 144), color(32, 59, 76, 246), color(58, 112, 145), color(242, 247, 250),
            color(162, 227, 195), color(118, 136, 147), color(27, 90, 126)};
}

bool contains(Bounds area, Point point) {
    return point.x >= area.west && point.x < area.east && point.y >= area.south && point.y < area.north;
}

OverlayScreenPath box(Bounds b, double radius) {
    return {{{b.west, b.south}, {b.east, b.south}, {b.east, b.north}, {b.west, b.north}}, true, radius};
}

} // namespace

void TouchControls::setMenu(bool open) {
    if (menu_ == open) return;
    menu_ = open;
    if (press_) press_->control.reset();
    arrange();
}

void TouchControls::layout(Frame frame) {
    if (frame == frame_) return;
    const bool resized = frame.size != frame_.size;
    frame_ = std::move(frame);
    visible_ = frame_.allow && frame_.size.x >= 200 && frame_.size.y >= 200;
    if (!visible_ || resized || !frame_.editor.empty()) menu_ = false;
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
        if (press_) press_->control.reset();
    }
    redraw_ = true;
}

void TouchControls::arrangeButtons() {
    constexpr double gap = 8, side = buttonSize;
    const auto bottom = frame_.bottom - margin;
    const auto east = frame_.size.x - 10;
    const auto add = [&](Bounds area, Icon icon, SDL_Keycode key) {
        controls_.push_back({.kind = icon == Icon::menu ? Control::Kind::toggleMenu : Control::Kind::key,
                             .area = area, .icon = icon, .key = key});
        buttons_.merge(area);
    };
    // The menu stays nearest to the thumb. Short windows use a row, moved beside
    // the ruler where the two would meet.
    const auto room = bottom - frame_.top;
    const std::array keys{std::pair{Icon::menu, SDL_Keycode{}}, std::pair{Icon::minus, SDL_Keycode{SDLK_MINUS}},
                          std::pair{Icon::plus, SDL_Keycode{SDLK_PLUS}}};
    const bool column = room >= 3 * side + 2 * gap;
    const auto right = east - (room < side && frame_.size.x >= 5 * (side + gap) ? side + gap : 0);
    if (bottom < side) return;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const auto offset = (side + gap) * double(i);
        const auto x = right - side - (column ? 0 : offset), y = bottom - side - (column ? offset : 0);
        if (x >= margin) add({x, y, x + side, y + side}, keys[i].first, keys[i].second);
    }
}

void TouchControls::arrangeMenu() {
    if (frame_.tiles.empty()) return;
    constexpr double gap = 4;
    const auto width = std::min(frame_.size.x - margin, 760.);
    constexpr double tileHeight = 60;
    const auto available = frame_.sheetBottom - margin - headerHeight - margin;
    const auto most = static_cast<std::size_t>(std::clamp(std::floor(width / 118), 2., 6.));
    // Wider tiles hold longer words, so use only as many columns as the height needs.
    auto columns = static_cast<std::size_t>(std::clamp(std::ceil(width / 200), 2., 6.));
    const auto rowCount = [&] { return (frame_.tiles.size() + columns - 1) / columns; };
    while (columns < most && double(rowCount()) * tileHeight > available) ++columns;
    const auto rows = rowCount();
    const auto stride = std::clamp(available / double(rows), 24., tileHeight);
    const auto west = std::floor((frame_.size.x - width) / 2);
    const auto top = frame_.sheetBottom - margin / 2 - stride * double(rows) - margin / 2 - headerHeight;
    sheet_ = {west, top, west + width, frame_.sheetBottom - margin / 2};
    controls_.push_back({.kind = Control::Kind::toggleMenu,
        .area = {sheet_.east - 60, top + 2, sheet_.east - margin / 2, top + headerHeight - 2}, .icon = Icon::close});
    const auto tileWidth = (width - margin + gap) / double(columns);
    for (std::size_t i = 0; i < frame_.tiles.size(); ++i) {
        const auto& tile = frame_.tiles[i];
        const auto x = west + margin / 2 + tileWidth * double(i % columns);
        const auto y = top + headerHeight + stride * double(i / columns);
        controls_.push_back({.kind = Control::Kind::key, .area = {x, y, x + tileWidth - gap, y + stride - gap},
            .label = tile.title, .value = tile.value, .key = tile.key, .modifiers = tile.modifiers,
            .enabled = tile.enabled, .stay = tile.stay});
    }
}

void TouchControls::arrangeKeypad() {
    constexpr double gap = 4;
    constexpr std::size_t rows = 4, columns = 4;
    const auto width = std::min(frame_.size.x - margin, 380.);
    const auto available = frame_.sheetBottom - margin - headerHeight - margin;
    const auto stride = std::clamp(available / double(rows), 24., 58.);
    const auto west = std::floor((frame_.size.x - width) / 2);
    const auto top = frame_.sheetBottom - margin - stride * double(rows) - headerHeight;
    sheet_ = {west, top, west + width, frame_.sheetBottom - margin / 2};
    const auto keyWidth = (width - margin + gap) / double(columns);
    const auto area = [&](std::size_t column, std::size_t row, std::size_t span = 1) -> Bounds {
        const auto x = west + margin / 2 + keyWidth * double(column);
        const auto y = top + headerHeight + stride * double(row);
        return {x, y, x + keyWidth * double(span) - gap, y + stride - gap};
    };
    constexpr std::array digits{"7", "8", "9", "4", "5", "6", "1", "2", "3"};
    for (std::size_t i = 0; i < digits.size(); ++i)
        controls_.push_back({.kind = Control::Kind::text, .area = area(i % 3, i / 3), .label = digits[i]});
    controls_.push_back({.kind = Control::Kind::text, .area = area(0, 3, 2), .label = "0"});
    controls_.push_back({.kind = Control::Kind::text, .area = area(2, 3), .label = "."});
    controls_.push_back({.area = area(3, 0), .icon = Icon::erase, .key = SDLK_BACKSPACE});
    controls_.push_back({.area = area(3, 1), .label = ui::tr("Cancel"), .key = SDLK_ESCAPE});
    auto apply = area(3, 2);
    apply.north = area(3, 3).north;
    controls_.push_back({.area = apply, .label = ui::tr("Apply"), .key = SDLK_RETURN, .primary = true});
}

std::optional<std::size_t> TouchControls::hit(Point position) const {
    for (std::size_t i = 0; i < controls_.size(); ++i)
        if (contains(controls_[i].area, position)) return i;
    return {};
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
    enum { down, move, up } phase{};
    Point position;
    std::optional<Finger> finger;
    switch (event.type) {
    case SDL_FINGERDOWN:
    case SDL_FINGERMOTION:
    case SDL_FINGERUP:
        if (event.tfinger.touchId == SDL_MOUSE_TOUCHID || !std::isfinite(event.tfinger.x) ||
            !std::isfinite(event.tfinger.y)) return false;
        phase = event.type == SDL_FINGERDOWN ? down : event.type == SDL_FINGERUP ? up : move;
        position = {event.tfinger.x * frame_.size.x, event.tfinger.y * frame_.size.y};
        finger = Finger{event.tfinger.touchId, event.tfinger.fingerId};
        break;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
        if (event.button.which == SDL_TOUCH_MOUSEID) return false;
        if (event.button.button != SDL_BUTTON_LEFT) return menuOpen();
        phase = event.type == SDL_MOUSEBUTTONDOWN ? down : up;
        position = {double(event.button.x), double(event.button.y)};
        break;
    case SDL_MOUSEMOTION:
        if (event.motion.which == SDL_TOUCH_MOUSEID) return false;
        phase = move;
        position = {double(event.motion.x), double(event.motion.y)};
        break;
    case SDL_MOUSEWHEEL:
        return menuOpen();
    default:
        return false;
    }
    if (press_) {
        const bool owner = press_->finger == finger;
        if (phase == down || (owner && std::hypot(position.x - press_->start.x, position.y - press_->start.y) > tapSlop)) {
            if (std::exchange(press_->control, {})) redraw_ = true;
        }
        if (phase == up && owner) {
            const auto target = std::exchange(press_, {})->control;
            redraw_ = true;
            // Copy the control, because activating it can replace the row.
            if (target && hit(position) == target) activate(Control(controls_[*target]));
        }
        return true;
    }
    const bool overSheet = sheet_.valid() && contains(sheet_, position);
    if (phase != down) return menuOpen();
    const auto target = hit(position);
    if (!menuOpen() && !overSheet && (!target || mapGesture)) return false;
    press_ = Press{ready_ ? target : std::nullopt, finger, position};
    redraw_ = true;
    // The chart beside the menu closes it, as the first tap there would be blind.
    if (menuOpen() && !overSheet) setMenu(false);
    return true;
}

std::optional<OverlayBatch> TouchControls::draw() {
    if (!std::exchange(redraw_, false)) return {};
    const auto ink = colors(frame_.palette);
    OverlayBatch batch;
    // The status bar uses 109 and the Layers panel 200.
    const int level = sheet_.valid() ? 120 : 99;
    const auto add = [&](OverlayGeometry geometry, OverlayStyle style, int z) {
        batch.upsert.push_back({firstId + batch.upsert.size(), std::move(geometry), style,
                                {.pickable = false, .zOrder = level + z}});
    };
    const auto text = [&](Point position, const std::string& value, double width, double size, std::uint32_t tint,
                          bool left = false) {
        if (!value.empty() && width > 4) add(OverlayAnnotation{position, value, left, width}, {tint, 0, 1, size}, 3);
    };
    if (sheet_.valid()) {
        add(box(sheet_, 10), {ink.edge, ink.base, 1}, 0);
        text({sheet_.west + 14, sheet_.south + headerHeight / 2}, menu_ ? ui::tr("Menu") : frame_.editor,
             sheet_.east - sheet_.west - (menu_ ? 84 : 28), menu_ ? 18 : 20, ink.ink, true);
    }
    for (std::size_t i = 0; i < controls_.size(); ++i) {
        const auto& control = controls_[i];
        const auto& area = control.area;
        const bool pressed = press_ && press_->control == i && control.enabled;
        const auto tint = control.enabled ? ink.ink : ink.disabled;
        add(box(area, 8), {ink.edge, pressed ? ink.pressed : control.primary ? ink.primary :
                           control.enabled ? ink.control : ink.base, 1}, 1);
        const auto c = area.center();
        const auto stroke = [&](std::initializer_list<Point> points) {
            OverlayScreenPath path{points, false};
            for (auto& p : path.points) p = {p.x + c.x, p.y + c.y};
            add(std::move(path), {tint, 0, 2.6}, 2);
        };
        switch (control.icon) {
        case Icon::none: break;
        case Icon::plus:
            stroke({{0, -9}, {0, 9}});
            [[fallthrough]];
        case Icon::minus:
            stroke({{-9, 0}, {9, 0}});
            break;
        case Icon::menu:
            for (const double y : {-7., 0., 7.}) stroke({{-10, y}, {10, y}});
            break;
        case Icon::close:
            stroke({{-7, -7}, {7, 7}});
            stroke({{-7, 7}, {7, -7}});
            break;
        case Icon::erase:
            stroke({{-13, 0}, {-6, -8}, {12, -8}, {12, 8}, {-6, 8}, {-13, 0}});
            stroke({{-1, -4}, {7, 4}});
            stroke({{-1, 4}, {7, -4}});
            break;
        }
        const auto width = area.east - area.west - 10;
        const auto height = area.north - area.south;
        if (control.value.empty()) {
            text(c, control.label, width, control.kind == Control::Kind::text ? std::min(22., height * .6) : 14, tint);
        } else {
            const auto size = std::min(14., height * .33);
            text({c.x, area.south + height * .32}, control.label, width, size, tint);
            text({c.x, area.south + height * .72}, control.value, width, size, control.enabled ? ink.accent : ink.disabled);
        }
    }
    for (auto i = batch.upsert.size(); i < rendered_; ++i) batch.remove.push_back(firstId + i);
    rendered_ = batch.upsert.size();
    if (batch.upsert.empty() && batch.remove.empty()) return {};
    ready_ = false;
    return batch;
}

void TouchControls::presented(std::span<const OverlayId> unavailable) {
    ready_ = rendered_ && std::ranges::none_of(unavailable, [&](OverlayId id) {
        return id >= firstId && id < firstId + rendered_;
    });
    if (!ready_ && press_) press_->control.reset();
}

OverlayBatch TouchControls::reject() {
    OverlayBatch batch;
    for (std::size_t i = 0; i < rendered_; ++i) batch.remove.push_back(firstId + i);
    rendered_ = 0;
    ready_ = false;
    menu_ = false;
    press_.reset();
    // Retry with the next frame that changes anything.
    redraw_ = true;
    return batch;
}

} // namespace chart::app
