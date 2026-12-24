/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "ui/language.hpp"
#include "ui/chart_piano.hpp"
#include "downloader/chart_provider.hpp"
#include "render/window_scale.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>

namespace chart {
namespace {

constexpr double tapSlop = 10;
constexpr Uint32 holdMs = 450;
constexpr auto firstOverlay = std::numeric_limits<OverlayId>::max() - 3000;

std::string chartName(const ChartStackEntry& key) {
    if (!key.name.empty()) return key.name;
    if (key.id.starts_with("openseamap:b") && key.band >= 1 && key.band <= 6)
        return "OSEA B" + std::to_string(key.band);
    if (isCommunityChart(key.id)) return "OSEA " + key.id.substr(key.id.find(':') + 1);
    return key.id;
}

std::string scaleText(const ChartStackEntry& key) {
    if (key.scale) return "1:" + std::to_string(key.scale);
    return key.band ? ui::tr("Band") + " " + std::to_string(key.band) : ui::tr("Scale unknown");
}

// Names the standard only where the cell has a chart in both.
std::string standardText(const ChartStackEntry& key, std::string text) {
    return key.sharedCell.empty() ? text : (key.s101 ? "S-101 · " : "S-57 · ") + text;
}

OverlayScreenPath box(Bounds b, double r = 0, double mark = 0) {
    return {{{b.west, b.south}, {b.east, b.south}, {b.east, b.north}, {b.west, b.north}}, true, r, mark};
}

} // namespace

const ChartStackEntry* ChartPiano::find(const std::string& id) const {
    const auto key = std::ranges::find(keys_, id, &ChartStackEntry::id);
    return key == keys_.end() ? nullptr : &*key;
}

bool ChartPiano::releaseReference() {
    if (quilt_->reference.empty()) return false;
    auto next = std::make_shared<ChartQuilt>(*quilt_);
    next->reference.clear();
    next->single = false;
    quilt_ = std::move(next);
    redraw_ = true;
    return true;
}

void ChartPiano::setStack(std::vector<ChartStackEntry> stack, const ActivePlan& plan, Point center) {
    if (!current(center)) cancel();
    center_ = center;
    // Fine to coarse like the OpenCPN chart bar. Keep equal-scale cells
    // individually accessible and independent of download order.
    std::ranges::sort(stack, {}, [](const ChartStackEntry& key) {
        return std::tuple{key.scale == 0, key.scale, -static_cast<int>(key.band), std::string_view(key.id)};
    });
    std::string top;
    for (const auto& item : plan.charts) {
        const auto& id = item.chart->id();
        if (item.chart->rasterPage && !top.empty() && !rasterIdentity(top)) continue;
        if (std::ranges::find(stack, id, &ChartStackEntry::id) != stack.end()) top = id;
    }
    // A page replacement can briefly have no active chart. Keep the current
    // indication only while that same chart is still being loaded.
    if (top.empty() && !top_.empty() && std::ranges::find(plan.pending, top_) != plan.pending.end() &&
        std::ranges::find(stack, top_, &ChartStackEntry::id) != stack.end()) top = top_;
    // Clipped coverage changes on every pan. Retain fresh preview geometry
    // without invalidating unchanged buttons, text or touch targets.
    const bool sameKeys = std::ranges::equal(keys_, stack, [](const auto& a, const auto& b) {
        return a.id == b.id && a.scale == b.scale && a.band == b.band &&
               a.name == b.name && a.available == b.available && a.replaced == b.replaced;
    });
    if (sameKeys && top == top_ && hover_.empty() && menu_.empty()) {
        keys_ = std::move(stack);
        return;
    }
    if (keys_ == stack && top == top_) return;
    keys_ = std::move(stack);
    top_ = std::move(top);
    if (const auto* key = find(menu_); !key || !key->available) menu_.clear();
    if (!find(hover_)) hover_.clear();
    if (first_ >= keys_.size()) first_ = 0;
    redraw_ = true;
}

void ChartPiano::layout(Point size, double bottomInset, ChartPalette palette, bool allow) {
    const double bottom = size.y - bottomInset;
    const bool visible = enabled_ && allow && bottom >= 116 && size.x >= 160 &&
        (!keys_.empty() || !quilt_->hidden.empty() || !quilt_->reference.empty());
    if (size_ != size || bottom_ != bottom || visible_ != visible) {
        cancel();
        size_ = size;
        bottom_ = bottom;
        visible_ = visible;
        ready_ = false;
        redraw_ = true;
    }
    if (palette_ != palette) {
        palette_ = palette;
        redraw_ = true;
    }
}

void ChartPiano::setTouch(bool touch) {
    if (touch_ == touch) return;
    touch_ = touch;
    redraw_ = true;
}

void ChartPiano::cancel() {
    if (press_ || !menu_.empty() || !hover_.empty()) redraw_ = true;
    press_.reset();
    menu_.clear();
    hover_.clear();
}

ChartPiano::Target ChartPiano::hit(Point p) const {
    for (const auto& button : buttons_) {
        if (button.area.contains({p.x, p.y, p.x, p.y})) return button.target;
    }
    return {};
}

void ChartPiano::page(bool forward) {
    if (forward && first_ + capacity_ < keys_.size()) first_ += capacity_;
    if (!forward) first_ = first_ < capacity_ ? 0 : first_ - capacity_;
    menu_.clear();
    hover_.clear();
    ready_ = false;
    redraw_ = true;
}

ChartPiano::Input ChartPiano::activate(const Target& target, bool details) {
    hover_.clear();
    menu_.clear();
    if (target.action == Action::previous || target.action == Action::next) {
        page(target.action == Action::next);
    } else if (target.action == Action::reset) {
        quilt_ = std::make_shared<ChartQuilt>();
        first_ = 0;
    } else if (const auto* key = find(target.id)) {
        if (!key->available) return {true};
        if (details && target.action == Action::key) {
            menu_ = target.id;
            ready_ = false;
            return {true};
        }
        auto next = std::make_shared<ChartQuilt>(*quilt_);
        const bool hidden = next->hidden.erase(key->id) != 0;
        const bool select = target.action != Action::visibility && !(target.action == Action::key && hidden);
        if (select) {
            next->reference = key->id;
            next->single = target.action == Action::single;
            if (key->replaced) {
                for (const auto& other : keys_) if (other.sharedCell == key->sharedCell) next->editions.erase(other.id);
                next->editions.insert(key->id);
            }
        } else if (!hidden) {
            next->hidden.insert(key->id);
            if (key->id == next->reference) {
                next->reference.clear();
                next->single = false;
            }
        }
        quilt_ = std::move(next);
        return {true, select ? key->scale : 0};
    }
    return {true};
}

ChartPiano::Input ChartPiano::handle(const SDL_Event& event, Point center) {
    if (event.type == SDL_KEYDOWN) {
        const auto mod = event.key.keysym.mod;
        if (event.key.keysym.sym == SDLK_b && (mod & KMOD_CTRL) && !(mod & (KMOD_ALT | KMOD_GUI | KMOD_SHIFT))) {
            if (!event.key.repeat) {
                enabled_ = !enabled_;
                cancel();
                ready_ = false;
            }
            return {true};
        }
        if (event.key.keysym.sym == SDLK_ESCAPE && !menu_.empty()) {
            cancel();
            return {true};
        }
    }
    if (!visible_ || !enabled_) return {};
    if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_LEAVE) {
        if (hover_.empty()) return {};
        hover_.clear();
        redraw_ = true;
        return {true};
    }
    if (event.type == SDL_WINDOWEVENT && (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST ||
        event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)) {
        cancel();
        return {};
    }
    const bool down = event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_FINGERDOWN;
    const bool up = event.type == SDL_MOUSEBUTTONUP || event.type == SDL_FINGERUP;
    const bool motion = event.type == SDL_MOUSEMOTION || event.type == SDL_FINGERMOTION;
    Point p;
    std::optional<std::pair<SDL_TouchID, SDL_FingerID>> finger;
    Uint8 button{};
    if (event.type == SDL_FINGERDOWN || event.type == SDL_FINGERUP || event.type == SDL_FINGERMOTION) {
        const auto& touch = event.tfinger;
        if (touch.touchId == SDL_MOUSE_TOUCHID || !std::isfinite(touch.x) || !std::isfinite(touch.y)) return {};
        p = {touch.x * size_.x, touch.y * size_.y};
        finger.emplace(touch.touchId, touch.fingerId);
    } else if (event.type == SDL_MOUSEMOTION) {
        if (event.motion.which == SDL_TOUCH_MOUSEID || (!press_ && event.motion.state)) return {};
        p = {double(event.motion.x), double(event.motion.y)};
    } else if (event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEBUTTONUP) {
        if (event.button.which == SDL_TOUCH_MOUSEID) return {};
        button = event.button.button;
        if (button != SDL_BUTTON_LEFT && button != SDL_BUTTON_RIGHT) return {};
        p = {double(event.button.x), double(event.button.y)};
    } else if (event.type == SDL_MOUSEWHEEL && event.wheel.which != SDL_TOUCH_MOUSEID) {
#if SDL_VERSION_ATLEAST(2, 26, 0)
        const auto x = double(event.wheel.mouseX), y = double(event.wheel.mouseY);
#else
        const auto [x, y] = mousePosition();
#endif
        if (hit({x, y}).action == Action::none && menu_.empty()) return {};
        if (current(center) && event.wheel.y) page((event.wheel.y < 0) != (event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED));
        return {true};
    } else return {};

    if (!current(center)) {
        const bool captured = press_.has_value();
        cancel();
        return {captured || (down && strip_.contains({p.x, p.y, p.x, p.y}))};
    }
    const auto target = hit(p);
    if (press_) {
        if (down) {
            press_->target = {};
            return {true};
        }
        if (press_->finger != finger || (up && press_->mouseButton != button)) return {true};
        const double dx = p.x - press_->start.x, dy = p.y - press_->start.y;
        if (std::hypot(dx, dy) > tapSlop) {
            press_->moved = true;
            hover_.clear();
            redraw_ = true;
        }
        if (!up) return {true};
        const auto press = *press_;
        press_.reset();
        hover_.clear();
        redraw_ = true;
        if (press.moved && press.target.action == Action::key && std::abs(dx) > 36 && std::abs(dx) > std::abs(dy)) {
            page(dx < 0);
        } else if (ready_ && !press.moved && press.target == target) {
            return activate(target, button == SDL_BUTTON_RIGHT || event.common.timestamp - press.time >= holdMs);
        }
        return {true};
    }
    if (motion && !finger && menu_.empty()) {
        const auto hover = target.action == Action::key ? target.id : std::string{};
        if (hover == hover_) return {};
        hover_ = hover;
        redraw_ = true;
        return {true};
    }
    if (!down) return {};
    if (target.action == Action::none && menu_.empty() && !strip_.contains({p.x, p.y, p.x, p.y})) return {};
    if (!ready_) return {true};
    press_ = Press{target, p, event.common.timestamp, finger, button};
    hover_ = target.action == Action::key ? target.id : std::string{};
    if (target.action == Action::none) menu_.clear();
    redraw_ = true;
    return {true};
}

std::optional<ChartPiano::Drawing> ChartPiano::draw() {
    if (!std::exchange(redraw_, false)) return {};
    ready_ = false;
    buttons_.clear();
    Drawing drawing;
    auto& batch = drawing.ui;
    // The footprint follows the map, independent of button admission and
    // layout. Its stable ID lives in the geographic overlay namespace.
    const auto* previewKey = visible_ ? find(menu_.empty() ? hover_ : menu_) : nullptr;
    if (previewKey) {
        const bool night = palette_ == ChartPalette::night;
        const OverlayStyle style{night ? color(184, 89, 64) : color(255, 204, 86),
                                 color(255, 178, 52, night ? 12 : 32), 2};
        const auto add = [&](OverlayGeometry geometry) {
            drawing.coverage.upsert.push_back({firstOverlay, std::move(geometry), style,
                                               {.pickable = false, .zOrder = 88}});
        };
        const auto& b = previewKey->bounds;
        if (!previewKey->polygon.empty()) add(OverlayHighlight{previewKey->polygon});
        else if (b.valid() && b.east - b.west < 180 && b.east > b.west && b.north > b.south) {
            add(OverlayPolygon{{{{b.west, b.south}, {b.east, b.south}, {b.east, b.north}, {b.west, b.north}}}});
        }
    }
    if (previewVisible_ && drawing.coverage.upsert.empty()) drawing.coverage.remove.push_back(firstOverlay);
    previewVisible_ = !drawing.coverage.upsert.empty();
    auto previous = std::move(overlays_);
    overlays_.clear();
    if (!visible_) {
        batch.remove = std::move(previous);
        return drawing;
    }

    const bool day = palette_ == ChartPalette::day;
    const bool night = palette_ == ChartPalette::night;
    const auto ink = night ? color(223, 148, 113) : color(240, 248, 252);
    const auto rim = night ? color(184, 89, 64) : color(255, 204, 86);
    const auto base = color(11, 26, 37, 245);
    const auto edge = color(70, 96, 111);
    const auto add = [&](OverlayGeometry geometry, OverlayStyle style, int z) {
        const auto id = firstOverlay + overlays_.size();
        overlays_.push_back(id);
        batch.upsert.push_back({id, std::move(geometry), style, {.pickable = false, .zOrder = z}});
    };
    const auto text = [&](Point p, std::string value, double width, double size, std::uint32_t color) {
        add(OverlayAnnotation{p, std::move(value), false, width}, {color, 0, 1, size}, 98);
    };
    const auto control = [&](Bounds b, Target target, std::string label, bool available = true) {
        buttons_.push_back({b, std::move(target)});
        add(box(b, 6), {edge, available ? color(32, 59, 76) : base, 1}, 96);
        text(b.center(), std::move(label), b.east - b.west - 10, 15, available ? ink : edge);
    };

    const double y = bottom_ - 52;
    const double reset = size_.x >= 320 ? 72 : 52;
    const auto keySlots = [&](double reserve) {
        return std::clamp<std::size_t>(static_cast<std::size_t>(std::max(0., size_.x - reset - reserve) / 104), 1, 32);
    };
    const bool paged = keys_.size() > keySlots(0);
    // On the narrowest screens swipe between keys, without shrinking them.
    const double arrow = paged && size_.x >= 244 ? 48 : 0;
    capacity_ = keySlots(arrow * 2);
    first_ = paged ? first_ / capacity_ * capacity_ : 0;
    const auto count = std::min(capacity_, keys_.size() - first_);
    const double stride = std::min(148., (size_.x - reset - 2 * arrow) / std::max<std::size_t>(1, count));
    const double left = std::floor((size_.x - reset - 2 * arrow - stride * count) * .5);
    strip_ = {left, y - 4, size_.x - left, bottom_};
    add(box(strip_, 6), {base, base, 1}, 95);
    const bool automatic = quilt_->hidden.empty() && quilt_->reference.empty() && quilt_->editions.empty();
    control({left + 2, y, left + reset - 2, y + 48}, {Action::reset}, automatic ? ui::tr("Auto") : ui::tr("Reset"));
    double x = left + reset;
    if (arrow) {
        control({x + 2, y, x + arrow - 2, y + 48}, {Action::previous}, "◀", first_ != 0);
        x += arrow;
    }
    const auto& preview = menu_.empty() ? hover_ : menu_;
    double anchor = size_.x * .5;
    for (std::size_t i = 0; i < count; ++i, x += stride) {
        const auto& key = keys_[first_ + i];
        const bool top = key.id == top_;
        const bool hidden = quilt_->hidden.contains(key.id);
        const bool selected = key.id == quilt_->reference;
        const bool focused = key.id == preview;
        const auto bright = rasterIdentity(key.id) ? color(114, 200, 252) :
            isCommunityChart(key.id) ? color(203, 173, 255) : color(117, 226, 165);
        const auto dark = rasterIdentity(key.id) ? color(22, 77, 120) :
            isCommunityChart(key.id) ? color(84, 55, 125) : color(20, 92, 67);
        const bool dim = hidden || !key.available || key.replaced;
        const auto fill = dim ? base : top && day ? bright : dark;
        const auto foreground = top && !dim && day ? color(9, 32, 43) : ink;
        const auto border = selected || focused ? rim : top ? ink : bright;
        const Bounds b{x + 2, y, x + stride - 2, y + 48};
        buttons_.push_back({b, {Action::key, key.id}});
        const double cx = b.center().x;
        if (focused) anchor = cx;
        const double radius = quilt_->single ? 0 : 6;
        add(box(b, radius), {border, fill, selected || focused ? 3. : 1.}, 96);
        text({cx, y + 15}, chartName(key), stride - 16, 14, foreground);
        text({cx, y + 34}, !key.available ? ui::tr("Unavailable") : hidden ? ui::tr("Hidden") :
             standardText(key, key.replaced ? ui::tr("Replaced") : scaleText(key)), stride - 16, 13, foreground);
        if (hidden) {
            const auto red = color(235, 79, 74);
            add(box(b, radius, 16), {red, red, 0}, 97);
        }
        if (top) add(box({cx - 15, y + 43, cx + 15, y + 46}), {foreground, foreground, 1}, 97);
    }
    if (arrow) control({x + 2, y, x + arrow - 2, y + 48}, {Action::next}, "▶", first_ + count < keys_.size());

    if (const auto* key = previewKey) {
        const double width = std::min(400., size_.x - 8);
        const double start = std::clamp(anchor - width * .5, 4., size_.x - width - 4);
        // The key already carries its name. Drop the duplicate menu heading
        // before giving up the piano or reducing the touch targets.
        const bool compactMenu = !menu_.empty() && bottom_ < 152;
        const double top = y - (menu_.empty() || compactMenu ? 60 : 96);
        const double mid = start + width * .5;
        const bool hidden = quilt_->hidden.contains(key->id);
        const auto type = rasterIdentity(key->id) ? ui::tr("Raster") : isCommunityChart(key->id) ? "OSEA" : ui::tr("Vector");
        add(box({start, top, start + width, y - 7}, 6), {edge, base, 1}, 95);
        if (!compactMenu) text({mid, top + 16}, chartName(*key) + "  ·  " + type + "  ·  " + standardText(*key, scaleText(*key)), width - 16, 15, ink);
        if (!key->available) {
            text({mid, top + 36}, ui::tr("Unavailable") + "  ·  " + ui::tr("Pick another chart or Reset"), width - 14, 13, ink);
        } else if (menu_.empty()) {
            const auto state = hidden ? ui::tr("Hidden") : key->replaced ? ui::tr("Replaced") :
                key->id == top_ ? ui::tr("In view") : ui::tr("Available");
            text({mid, top + 36}, std::string(state) + "  ·  " +
                (touch_ ? ui::tr("Hold for options") : ui::tr("Hold or right-click for options")), width - 14, 13, ink);
        } else {
            const auto option = [&](int index, Action action, std::string label) {
                const auto x = start + width * index / 3;
                const auto buttonTop = top + (compactMenu ? 2 : 35);
                control({x + 2, buttonTop, x + width / 3 - 2, buttonTop + 48}, {action, key->id}, std::move(label));
            };
            option(0, Action::use, ui::tr("Quilt"));
            option(1, Action::single, ui::tr("Only"));
            option(2, Action::visibility, hidden ? ui::tr("Show") : ui::tr("Hide"));
        }
    }
    for (auto id : previous) if (id >= firstOverlay + overlays_.size()) batch.remove.push_back(id);
    return drawing;
}

void ChartPiano::presented(std::span<const OverlayId> unavailable) {
    ready_ = visible_ && !overlays_.empty() && std::ranges::none_of(unavailable, [&](OverlayId id) {
        return id >= firstOverlay && id < firstOverlay + overlays_.size();
    });
    if (!ready_) cancel();
}

} // namespace chart
