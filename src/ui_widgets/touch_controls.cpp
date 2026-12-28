/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "touch_controls.hpp"
#include "panel_colors.hpp"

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

void TouchControls::setMenu(bool open) {
    if (menu_ == open) return;
    menu_ = open;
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
    constexpr double gap = 4;
    const auto width = std::min(frame_.size.x - margin, 760.);
    // Smaller tiles lose their margins, but two rows of text still fit.
    const auto tileHeight = std::clamp(60 * frame_.buttonScale, 46., 90.);
    const auto available = frame_.sheetBottom - margin - headerHeight - margin;
    const auto most = static_cast<std::size_t>(std::clamp(std::floor(width / 108), 2., 6.));
    // Wider tiles hold longer words, so use only as many columns as the height needs.
    auto columns = static_cast<std::size_t>(std::clamp(std::ceil(width / 200), 2., 6.));
    const auto rowCount = [&] { return (frame_.tiles.size() + columns - 1) / columns; };
    while (columns < most && double(rowCount()) * std::max(52., tileHeight) > available) ++columns;
    const auto rows = rowCount();
    const auto stride = std::clamp(available / double(rows), 24., tileHeight);
    const auto west = std::floor((frame_.size.x - width) / 2);
    const auto top = frame_.sheetBottom - margin / 2 - stride * double(rows) - margin / 2 - headerHeight;
    sheet_ = {west, top, west + width, frame_.sheetBottom - margin / 2};
    controls_.push_back({.kind = Control::Kind::toggleMenu,
        .area = {sheet_.east - 60, top, sheet_.east - margin / 2, top + headerHeight}, .icon = Icon::close});
    const auto tileWidth = (width - margin + gap) / double(columns);
    for (std::size_t i = 0; i < frame_.tiles.size(); ++i) {
        const auto& tile = frame_.tiles[i];
        const auto x = west + margin / 2 + tileWidth * double(i % columns);
        const auto y = top + headerHeight + stride * double(i / columns);
        controls_.push_back({.kind = Control::Kind::key, .area = {x, y, x + tileWidth - gap, y + stride - gap},
            .label = tile.title, .value = tile.value, .key = tile.key, .modifiers = tile.modifiers,
            .enabled = tile.enabled, .stay = tile.stay, .symbol = tile.symbol});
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
    constexpr std::array digits{"7", "8", "9", "4", "5", "6", "1", "2", "3"};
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
            const auto target = std::exchange(press_, {})->control;
            redraw_ = true;
            // Copy the control, because activating it can replace the row.
            if (target && hit(position) == target) activate(Control(controls_[*target]));
        }
        return true;
    }
    const bool overSheet = sheet_.valid() && contains(sheet_, position);
    if (phase != Phase::down) return menuOpen();
    const auto target = hit(position);
    if (!menuOpen() && !overSheet && (!target || mapGesture)) return false;
    press_ = Press{ready_ ? target : std::nullopt, input->finger, position};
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
        text({sheet_.west + 14, sheet_.south + headerHeight / 2}, menu_ ? frame_.labels.menu : frame_.editor,
             sheet_.east - sheet_.west - (menu_ ? 84 : 28), menu_ ? 18 : 20, ink.ink, true);
    }
    const auto drawn = sheet_.valid() ? 1. : buttonSide(frame_.size, frame_.buttonScale) / buttonSize;
    for (std::size_t i = 0; i < controls_.size(); ++i) {
        const auto& control = controls_[i];
        const auto& area = control.area;
        const bool pressed = press_ && press_->control == i && control.enabled;
        const auto tint = control.enabled ? ink.ink : ink.disabled;
        const bool emergency = control.symbol == "alarm-pob";
        const auto alert = frame_.palette == ChartPalette::night ? color(100, 22, 12) : color(156, 28, 36);
        paint.box(area, {ink.edge, pressed ? ink.pressed : emergency ? alert : control.primary ? ink.primary :
                         control.enabled ? ink.control : ink.base, 1}, level + 1, 8);
        auto c = area.center();
        const auto stroke = [&](std::initializer_list<Point> points) {
            OverlayScreenPath path{points, false};
            for (auto& p : path.points) p = {p.x * drawn + c.x, p.y * drawn + c.y};
            paint.add(std::move(path), {tint, 0, 2.6 * drawn}, level + 2);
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
        auto width = area.east - area.west - 10;
        const auto height = area.north - area.south;
        if (!control.symbol.empty()) {
            // Stacking leaves the full width for translated labels. On wider
            // setting tiles the two lines fit alongside the symbol.
            const bool stacked = height >= 48 && (width < 144 || control.value.empty());
            const bool value = !control.value.empty();
            const auto icon = stacked ? Point{c.x, area.south + height * (value ? .21 : .31)}
                                      : Point{area.west + 18, c.y};
            paint.add(OverlayAnnotation{icon, control.symbol, false, 0, OverlayAnnotation::Style::openBridge},
                      {emergency ? tint : control.enabled ? ink.accent : ink.disabled, 0, 1,
                       stacked && value ? 18. : 22.}, level + 2);
            if (stacked) {
                text({c.x, area.south + height * (value ? .54 : .74)}, control.label, width, value ? 12 : 13, tint);
                if (value)
                    text({c.x, area.south + height * .81}, control.value, width, 12,
                         control.enabled ? ink.accent : ink.disabled);
                continue;
            }
            width -= 29;
            c.x += 14;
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
