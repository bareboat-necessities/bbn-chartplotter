/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "ui/language.hpp"
#include "ui/measure_tool.hpp"
#include "render/window_scale.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <numeric>
#include <utility>

namespace chart {
namespace {

// Chart lines and screen controls use separate layers, but keep distinct ids in one block.
constexpr auto firstPath = std::numeric_limits<OverlayId>::max() - 9000;
constexpr auto firstControl = firstPath + 2 * MeasureTool::maximumPoints;
constexpr double tapSlop = 4;
constexpr double ringRadius = 8;
constexpr double metresPerNauticalMile = 1852;
constexpr double nearlyIdentical = 0.5; // Metres. A bearing means nothing below this.
constexpr double rowHeight = 20;
constexpr double headingHeight = 28;
constexpr std::size_t maximumRows = 4;
// Wide windows put the buttons beside the text to leave more of the chart free.
constexpr double sideBySideWidth = 640;

struct Colors {
    std::uint32_t line, casing, active, activeInk, base, edge, ink, control, pressed;
};

Colors colors(ChartPalette palette) {
    if (palette == ChartPalette::night) return {
        color(226, 112, 72), color(0, 0, 0), color(176, 84, 54), color(8, 4, 4), color(21, 12, 13, 246),
        color(104, 54, 45), color(223, 148, 113), color(48, 25, 23), color(96, 46, 36)};
    if (palette == ChartPalette::dusk) return {
        color(244, 196, 92), color(8, 14, 20), color(226, 180, 84), color(10, 18, 26), color(12, 23, 34, 246),
        color(72, 94, 112), color(222, 229, 233), color(30, 52, 68), color(48, 84, 106)};
    return {color(255, 222, 48), color(14, 22, 30), color(255, 222, 48), color(9, 24, 36), color(11, 27, 38, 246),
            color(98, 127, 144), color(242, 247, 250), color(32, 59, 76), color(48, 94, 122)};
}

OverlayScreenPath box(Bounds b, double radius = 0) {
    return {{{b.west, b.south}, {b.east, b.south}, {b.east, b.north}, {b.west, b.north}}, true, radius};
}

Bounds around(Point center, double reach) {
    return {center.x - reach, center.y - reach, center.x + reach, center.y + reach};
}

bool contains(Bounds area, Point point) {
    return point.x >= area.west && point.x < area.east && point.y >= area.south && point.y < area.north;
}

double distance(Point a, Point b) { return std::hypot(a.x - b.x, a.y - b.y); }

// Below the point first, where the hand comes from.
constexpr std::array directions{
    Point{0, 1}, Point{0, -1}, Point{1, 0}, Point{-1, 0},
    Point{0.7071, 0.7071}, Point{-0.7071, 0.7071}, Point{0.7071, -0.7071}, Point{-0.7071, -0.7071}};

// Keeps a number, its sign and its unit in reading order inside Arabic or Persian text.
std::string value(std::string text) {
    const auto language = ui::language();
    if (language != "ar" && language != "fa") return text;
    return "\u2066" + std::move(text) + "\u2069"; // Left-to-right isolate.
}

Point gripCenter(Point position, std::size_t direction) {
    return {position.x + directions[direction].x * MeasureTool::stemLength,
            position.y + directions[direction].y * MeasureTool::stemLength};
}

// An overlay path is drawn in the one world copy nearest the view, but each of
// its parts chooses that copy alone. Neighbours share a vertex, so a route that
// leaves one side of a world chart continues on the other.
std::vector<std::vector<GeoPoint>> worldPieces(const std::vector<GeoPoint>& path, double width) {
    std::vector<std::vector<GeoPoint>> pieces;
    std::vector<GeoPoint> piece;
    const auto finish = [&] {
        if (piece.size() > 1) pieces.push_back(std::move(piece));
        piece.clear();
    };
    const auto offChart = [](GeoPoint point) { return std::abs(point.latitude) >= maximumLatitude; };
    for (std::size_t i = 1; i < path.size(); ++i) {
        // Mercator has nowhere to draw a leg that passes close to a pole.
        if (offChart(path[i - 1]) && offChart(path[i])) {
            finish();
            continue;
        }
        if (!piece.empty() && std::abs(path[i].longitude - piece.front().longitude) * metersPerDegree > width) finish();
        if (piece.empty()) piece.push_back(path[i - 1]);
        piece.push_back(path[i]);
    }
    finish();
    return pieces;
}

} // namespace

std::string MeasureTool::distanceText(double metres) {
    const auto miles = metres / metresPerNauticalMile;
    if (miles < 0.1) return std::format("{:.0f} m", metres);
    return miles < 10 ? std::format("{:.2f} NM", miles) : std::format("{:.1f} NM", miles);
}

std::string MeasureTool::bearingText(double degrees) {
    return std::format("{:05.1f}°", std::fmod(std::round(degrees * 10), 3600) / 10);
}

std::string MeasureTool::pointName(std::size_t index) {
    const auto letter = [](std::size_t value) { return static_cast<char>('A' + value % 26); };
    return index < 26 ? std::string(1, letter(index)) : std::string{letter(index / 26 - 1), letter(index)};
}

double MeasureTool::totalMetres() const {
    return std::accumulate(legs_.begin(), legs_.end(), 0., [](double sum, const Leg& leg) {
        return sum + leg.route.distanceMetres;
    });
}

Bounds MeasureTool::control(Action action) const {
    const auto found = std::ranges::find(controls_, Target{action}, &Control::target);
    return found == controls_.end() ? Bounds{} : found->area;
}

void MeasureTool::setOpen(bool open) {
    if (open_ == open) return;
    open_ = open;
    arrange_ = open;
    neutralize();
}

// The sequence stays captured, but its release does nothing.
void MeasureTool::neutralize() {
    if (press_) press_->target = {};
}

Bounds MeasureTool::chartArea() const {
    return {0, 0, frame_.size.x, panel_.valid() ? panel_.south : frame_.bottom};
}

bool MeasureTool::gripFits(Point center, bool clear) const {
    const auto area = around(center, gripSize * 0.5);
    return chartArea().contains(area) && (!clear || (!(button_.valid() && button_.intersects(area)) &&
        std::ranges::none_of(frame_.obstacles, [&](const Bounds& obstacle) { return obstacle.intersects(area); })));
}

std::size_t MeasureTool::gripDirection(Point position, std::optional<std::size_t> current) const {
    for (const bool clear : {true, false}) {
        // Staying put avoids needless flips while the chart moves.
        if (current && gripFits(gripCenter(position, *current), clear)) return *current;
        for (std::size_t i = 0; i < directions.size(); ++i)
            if (gripFits(gripCenter(position, i), clear)) return i;
    }
    return current.value_or(0);
}

void MeasureTool::placeGrips() {
    const auto previous = std::exchange(grips_, {});
    if (!visible_) return;
    const ChartCoordinates camera(frame_.view, frame_.size, frame_.size);
    const auto area = chartArea();
    for (std::size_t i = 0; i < points_.size(); ++i) {
        const auto position = camera.screenAtGeo(points_[i]);
        if (!contains(area, position)) continue;
        const auto before = std::ranges::find(previous, i, &Grip::point);
        const auto current = before == previous.end() ? std::nullopt : std::optional{before->direction};
        // Never turn a grip under the finger that holds it.
        const bool held = current && press_ && press_->target == Target{Action::grip, i};
        const auto direction = held ? *current : gripDirection(position, current);
        grips_.push_back({i, position, gripCenter(position, direction), direction});
    }
}

std::optional<GeoPoint> MeasureTool::freeSpot(Point target) const {
    const auto area = chartArea();
    const ChartCoordinates camera(frame_.view, frame_.size, frame_.size);
    constexpr double step = 16, margin = 16;
    std::optional<GeoPoint> best;
    auto lowest = std::numeric_limits<double>::infinity();
    const auto consider = [&](Point position) {
        const auto projected = camera.projectedAtScreen(position);
        if (!std::isfinite(projected.x) || !(std::abs(projected.y) <= worldWidth * 0.5)) return;
        const auto center = gripCenter(position, gripDirection(position, {}));
        // Far apart from other marks first, then clear of panels, then near the target.
        auto cost = distance(position, target);
        if (!gripFits(center, false)) cost += 20'000;
        if (!gripFits(center, true)) cost += 5'000;
        const auto ring = around(position, ringRadius + 4);
        if ((button_.valid() && button_.intersects(ring)) ||
            std::ranges::any_of(frame_.obstacles, [&](const Bounds& b) { return b.intersects(ring); })) cost += 5'000;
        for (const auto& grip : grips_) {
            const auto gap = [&](Point a, Point b, double wanted) {
                cost += 1'000 * std::max(0., wanted - distance(a, b));
            };
            gap(position, grip.position, gripSize);
            gap(center, grip.center, gripSize + 4);
            gap(position, grip.center, gripSize * 0.5 + ringRadius + 4);
            gap(center, grip.position, gripSize * 0.5 + ringRadius + 4);
        }
        if (cost >= lowest) return;
        lowest = cost;
        best = toGeographic(projected);
    };
    consider(target);
    for (double y = area.south + margin; y <= area.north - margin; y += step)
        for (double x = area.west + margin; x <= area.east - margin; x += step) consider({x, y});
    return best;
}

void MeasureTool::append(GeoPoint point) {
    points_.push_back(point);
    active_ = points_.size() - 1;
    placeGrips();
}

void MeasureTool::updateLegs() {
    const auto count = points_.empty() ? 0 : points_.size() - 1;
    if (legs_.size() > count) legs_.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto& from = points_[i];
        const auto& to = points_[i + 1];
        if (i < legs_.size() && legs_[i].from == from && legs_[i].to == to) continue;
        Leg leg{from, to, geodesicInverse(from, to), rhumbDistance(from, to)};
        if (i < legs_.size()) legs_[i] = leg;
        else legs_.push_back(leg);
    }
}

void MeasureTool::updateRows() {
    rows_.clear();
    if (legs_.empty()) return;
    // The leg that ends at the active point. The first point only starts one.
    const auto end = std::clamp<std::size_t>(active_, 1, legs_.size());
    const auto& leg = legs_[end - 1];
    const auto length = leg.route.distanceMetres;
    if (legs_.size() == 1) rows_.push_back(distanceText(length));
    else {
        rows_.push_back(ui::tr("Total") + "  " + value(distanceText(totalMetres())));
        rows_.push_back(pointName(end - 1) + "–" + pointName(end) + "  " + distanceText(length));
    }
    if (length >= nearlyIdentical) {
        rows_.push_back(ui::tr("Initial") + " " + value(bearingText(leg.route.initialBearingDegrees) + "T") + "  ·  " +
                        ui::tr("Arriving") + " " + value(bearingText(leg.route.finalBearingDegrees) + "T"));
        const auto extra = leg.constantHeadingMetres - length;
        if (extra > length * 0.01) rows_.push_back(ui::tr("Constant heading") + "  " +
            value(std::format("+{}  (+{:.1f}%)", distanceText(extra), extra / length * 100)));
    }
}

void MeasureTool::placePanel(std::size_t rows) {
    panel_ = {};
    button_ = frame_.allow ? frame_.button : Bounds{};
    controls_.clear();
    if (visible_) {
        constexpr double margin = 4, padding = 8, gap = 4;
        const bool wide = frame_.size.x >= sideBySideWidth;
        const auto width = std::min(wide ? 620. : 400., frame_.size.x - 2 * margin);
        const auto textHeight = [&](std::size_t count) {
            return count ? headingHeight + rowHeight * double(count - 1) : 0;
        };
        const auto heightFor = [&](std::size_t count) {
            const auto text = textHeight(count);
            return 2 * padding + (wide ? std::max(buttonSize, text) : text + (count ? gap : 0) + buttonSize);
        };
        // Give up the least important rows before most of the chart.
        while (rows && heightFor(rows) > frame_.bottom * 0.6) --rows;
        const auto west = std::floor((frame_.size.x - width) * 0.5);
        const auto bottom = frame_.bottom - margin;
        panel_ = {west, std::max(0., bottom - heightFor(rows)), west + width, bottom};
        rows_.resize(std::min(rows_.size(), rows));
        const auto buttonsWest = wide ? panel_.east - padding - 300 : panel_.west + padding;
        const auto buttonsWidth = panel_.east - padding - buttonsWest;
        const auto buttonsTop = bottom - padding - buttonSize;
        rowsWidth_ = (wide ? buttonsWest - padding : panel_.east - padding) - panel_.west - padding - gap;
        rowsTop_ = wide ? (panel_.south + panel_.north - textHeight(rows)) * 0.5 : panel_.south + padding;
        constexpr std::array actions{Action::add, Action::undo, Action::clear, Action::close};
        for (std::size_t i = 0; i < actions.size(); ++i) {
            const auto stride = (buttonsWidth + gap) / actions.size();
            const auto x = buttonsWest + stride * double(i);
            controls_.push_back({{x, buttonsTop, x + stride - gap, buttonsTop + buttonSize}, {actions[i]}});
        }
        if (button_.valid() && button_.intersects(panel_)) button_ = {};
    }
    if (button_.valid()) controls_.push_back({button_, {Action::toggle}});
}

void MeasureTool::layout(Frame frame) {
    if (frame.size != frame_.size) neutralize();
    frame_ = std::move(frame);
    visible_ = open_ && frame_.allow && frame_.size.x >= 200 && frame_.bottom >= 120;
    // The ruler button also works while the tool is closed.
    if (!frame_.allow || (!visible_ && press_ && press_->target.action != Action::toggle)) neutralize();
    updateLegs();
    updateRows();
    placePanel(arrange_ && points_.empty() ? maximumRows - 1 : rows_.size());
    if (visible_ && press_ && press_->target.action == Action::grip && press_->moved) drag(frame_.view);
    placeGrips();
    // Points under the panel were in view until it opened, so they stay.
    const auto inView = [&] {
        const ChartCoordinates camera(frame_.view, frame_.size, frame_.size);
        return std::ranges::any_of(points_, [&](GeoPoint point) {
            return contains({0, 0, frame_.size.x, frame_.bottom}, camera.screenAtGeo(point));
        });
    };
    if (visible_ && std::exchange(arrange_, false) && !inView()) {
        points_.clear();
        const auto area = chartArea();
        for (const auto across : {1. / 3, 2. / 3}) {
            const auto spot = freeSpot({area.west + (area.east - area.west) * across, (area.south + area.north) * 0.5});
            append(spot.value_or(toGeographic(frame_.view.center)));
        }
    }
    updateLegs();
    updateRows();
    placePanel(rows_.size());
    placeGrips();
}

std::optional<MeasureTool::Pointer> MeasureTool::pointer(const SDL_Event& event) const {
    using Phase = Pointer::Phase;
    switch (event.type) {
    case SDL_FINGERDOWN:
    case SDL_FINGERMOTION:
    case SDL_FINGERUP: {
        const auto& touch = event.tfinger;
        if (touch.touchId == SDL_MOUSE_TOUCHID || !std::isfinite(touch.x) || !std::isfinite(touch.y)) return {};
        return Pointer{event.type == SDL_FINGERDOWN ? Phase::down : event.type == SDL_FINGERUP ? Phase::up : Phase::move,
                       {touch.x * frame_.size.x, touch.y * frame_.size.y}, Finger{touch.touchId, touch.fingerId}};
    }
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
        if (event.button.which == SDL_TOUCH_MOUSEID) return {};
        return Pointer{event.type == SDL_MOUSEBUTTONDOWN ? Phase::down : Phase::up,
                       {double(event.button.x), double(event.button.y)}, {}, event.button.button};
    case SDL_MOUSEMOTION:
        if (event.motion.which == SDL_TOUCH_MOUSEID) return {};
        return Pointer{Phase::move, {double(event.motion.x), double(event.motion.y)}, {}, 0,
                       press_ && press_->button && (event.motion.state & SDL_BUTTON(press_->button)) != 0};
    case SDL_MOUSEWHEEL: {
        if (event.wheel.which == SDL_TOUCH_MOUSEID) return {};
#if SDL_VERSION_ATLEAST(2, 26, 0)
        const auto x = double(event.wheel.mouseX), y = double(event.wheel.mouseY);
#else
        const auto [x, y] = mousePosition();
#endif
        return Pointer{Phase::wheel, {x, y}, {}};
    }
    default:
        return {};
    }
}

MeasureTool::Target MeasureTool::hit(Point position) const {
    const auto over = std::ranges::find_if(controls_, [&](const Control& control) {
        return contains(control.area, position);
    });
    const auto control = over == controls_.end() ? Target{} : over->target;
    if (control.action != Action::none && control.action != Action::toggle) return control;
    // Grips are drawn over the ruler button, the active one on top. In a small
    // window a point in the corner may have no other place for its grip.
    Target nearest;
    auto reach = std::numeric_limits<double>::infinity();
    if (undrawn_) return control; // A press must not move a point whose grip cannot be seen.
    for (const auto& grip : grips_) {
        const auto away = distance(position, grip.center);
        if (away > gripSize * 0.5) continue;
        if (grip.point == active_) return {Action::grip, grip.point};
        if (away >= reach) continue;
        reach = away;
        nearest = {Action::grip, grip.point};
    }
    return nearest.action == Action::none ? control : nearest;
}

void MeasureTool::drag(const View& view) {
    const auto& press = *press_;
    const auto point = press.target.point;
    if (point >= points_.size() || frame_.size.x < 1 || frame_.size.y < 1) return;
    // Stay inside the edge, or the point and the grip under the finger would vanish.
    const auto chart = chartArea();
    Bounds area{chart.west + 1, chart.south + 1, chart.east - 1, chart.north - 1};
    area.include(press.gripped);
    const Point position{
        std::clamp(press.gripped.x + press.position.x - press.start.x, area.west, area.east),
        std::clamp(press.gripped.y + press.position.y - press.start.y, area.south, area.north)};
    const auto projected = ChartCoordinates(view, frame_.size, frame_.size).projectedAtScreen(position);
    // A tilted or fully zoomed out view also shows space beyond the chart.
    // Keep the last position on the chart until the finger returns.
    if (!std::isfinite(projected.x) || !(std::abs(projected.y) <= worldWidth * 0.5)) return;
    points_[point] = toGeographic(projected);
}

void MeasureTool::activate(Action action) {
    switch (action) {
    case Action::toggle:
        setOpen(!open_);
        break;
    case Action::close:
        setOpen(false);
        break;
    case Action::add:
        if (points_.size() < maximumPoints) {
            // The total takes another row. Search what the taller panel leaves free.
            placePanel(maximumRows);
            placeGrips();
            const auto area = chartArea();
            if (const auto spot = freeSpot({(area.west + area.east) * 0.5, (area.south + area.north) * 0.5})) append(*spot);
        }
        break;
    case Action::undo:
        if (points_.size() > 2) points_.pop_back();
        active_ = std::min(active_, points_.empty() ? 0 : points_.size() - 1);
        break;
    case Action::clear:
        points_.clear();
        active_ = 0;
        arrange_ = true;
        break;
    case Action::grip:
    case Action::none:
        break;
    }
    // The buttons keep working on what a rapid second press would see.
    placeGrips();
}

bool MeasureTool::handle(const SDL_Event& event, const View& view) {
    if (event.type == SDL_KEYDOWN) {
        const auto key = event.key.keysym;
        if (!frame_.allow || (key.mod & (KMOD_CTRL | KMOD_ALT | KMOD_GUI | KMOD_SHIFT))) return false;
        if (key.sym == SDLK_m) {
            if (!event.key.repeat) setOpen(!open_);
            return true;
        }
        if (key.sym != SDLK_ESCAPE || !open_) return false;
        if (!event.key.repeat) setOpen(false);
        return true;
    }
    if (event.type == SDL_WINDOWEVENT) {
        // SDL can lose the release along with the focus. A new size moves everything under the pointer.
        if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) cancel();
        else if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) neutralize();
        return false;
    }
    using Phase = Pointer::Phase;
    const auto input = pointer(event);
    if (!input) return false;
    if (press_) {
        const bool owner = press_->finger == input->finger && input->phase != Phase::wheel &&
            (input->finger || input->phase == Phase::move || press_->button == input->button);
        if (!owner) return true;
        const bool lost = input->phase == Phase::down ||
            (input->phase == Phase::move && !input->finger && !input->held);
        if (!lost) {
            press_->position = input->position;
            if (distance(press_->start, press_->position) > tapSlop) press_->moved = true;
            if (input->phase == Phase::move) return true;
            if (press_->target.action == Action::grip) {
                if (press_->moved) drag(view);
            } else if (ready_ && press_->target.action != Action::none && hit(input->position) == press_->target) {
                activate(press_->target.action);
            }
            press_.reset();
            return true;
        }
        // The release never arrived. Start over with this event.
        press_.reset();
        if (input->phase == Phase::move) return false;
    }
    const auto over = hit(input->position);
    const bool panel = panel_.valid() && contains(panel_, input->position);
    if (input->phase == Phase::wheel) return panel;
    if (input->phase != Phase::down || (over.action == Action::none && !panel)) return false;
    const bool primary = input->finger || input->button == SDL_BUTTON_LEFT;
    // The other buttons still turn the chart from a grip.
    if (!primary && over.action == Action::grip) return false;
    press_ = Press{primary ? over : Target{}, input->finger, input->button, input->position, input->position, {}};
    if (press_->target.action == Action::grip) {
        active_ = over.point;
        press_->gripped = std::ranges::find(grips_, over.point, &Grip::point)->position;
    }
    return true;
}

OverlayBatch MeasureTool::drawChart() {
    OverlayBatch batch;
    if (visible_) {
        const auto viewport = displayedSize(frame_.view, frame_.size);
        const auto scale = frame_.view.metersPerPixel;
        if (refinedPalette_ != frame_.palette || !refined_.valid() || scale < refinedScale_ * 0.7 ||
            scale > refinedScale_ * 2 || !refined_.contains(viewportBounds(frame_.view, viewport))) {
            refined_ = viewportBounds(frame_.view, viewport, std::max(viewport.x, viewport.y) * 0.75);
            refinedScale_ = scale;
            refinedPalette_ = frame_.palette;
            for (auto& path : paths_) path.ends.reset();
        }
    }
    const auto count = visible_ ? legs_.size() : 0;
    const auto remove = [&](std::size_t leg) {
        if (!std::exchange(paths_[leg].shown, false)) return;
        batch.remove.push_back(firstPath + 2 * leg);
        batch.remove.push_back(firstPath + 2 * leg + 1);
    };
    for (auto leg = count; leg < paths_.size(); ++leg) remove(leg);
    paths_.resize(count);
    const auto ink = colors(frame_.palette);
    for (std::size_t i = 0; i < count; ++i) {
        const auto& leg = legs_[i];
        const std::pair ends{leg.from, leg.to};
        if (paths_[i].ends == ends) continue;
        paths_[i].ends = ends;
        // 0.35 px at this scale stays below half a pixel until the next refinement.
        const GeodesicPathOptions options{.tolerance = 0.35 * refinedScale_, .focus = refined_};
        const auto pieces = worldPieces(geodesicPath(leg.from, leg.to, options), options.maximumStep);
        if (pieces.empty()) {
            remove(i);
            continue;
        }
        const auto add = [&](OverlayId id, std::uint32_t stroke, double width, int z) {
            auto& item = batch.upsert.emplace_back();
            item.id = id;
            item.geometry = OverlayPaths{pieces};
            item.style = {stroke, 0, width};
            item.policy = {.pickable = false, .zOrder = z};
        };
        add(firstPath + 2 * i, ink.casing, 7, 86);
        add(firstPath + 2 * i + 1, ink.line, 3, 87);
        paths_[i].shown = true;
    }
    return batch;
}

OverlayBatch MeasureTool::drawControls() {
    OverlayBatch batch;
    auto previous = std::exchange(controlOverlays_, {});
    const auto ink = colors(frame_.palette);
    const auto add = [&](OverlayGeometry geometry, OverlayStyle style, int z) {
        const auto id = firstControl + controlOverlays_.size();
        controlOverlays_.push_back(id);
        batch.upsert.push_back({id, std::move(geometry), style, {.pickable = false, .zOrder = z}});
    };
    const auto text = [&](Point at, std::string value, double width, double size, std::uint32_t tint, int z, bool left) {
        add(OverlayAnnotation{at, std::move(value), left, width}, {tint, 0, 1, size}, z);
    };
    const auto held = [&](Action action) { return press_ && press_->target.action == action; };
    // Constant elements first. Their ids then stay the same while points come and go.
    if (button_.valid()) {
        const auto center = button_.center();
        add(box(button_, 8), {open_ ? ink.line : ink.edge, held(Action::toggle) ? ink.pressed : ink.base,
                              open_ ? 2. : 1.}, 96);
        const auto tint = open_ ? ink.line : ink.ink;
        add(box({center.x - 17, center.y - 8, center.x + 17, center.y + 8}, 2), {tint, 0, 2}, 97);
        for (int i = -2; i <= 2; ++i) {
            const auto x = center.x + i * 6;
            add(box({x - 1, center.y - 7, x + 1, center.y + (i % 2 ? -2. : 1.)}), {tint, tint, 0}, 97);
        }
    }
    if (panel_.valid()) {
        add(box(panel_, 8), {ink.edge, ink.base, 1}, 104);
        constexpr std::array names{std::pair{Action::add, "Add"}, std::pair{Action::undo, "Undo"},
                                   std::pair{Action::clear, "Clear"}, std::pair{Action::close, "Close"}};
        for (const auto& [action, name] : names) {
            const auto area = control(action);
            const bool enabled = action == Action::add ? points_.size() < maximumPoints :
                action != Action::undo || points_.size() > 2;
            add(box(area, 6), {ink.edge, held(action) ? ink.pressed : enabled ? ink.control : ink.base, 1}, 105);
            text(area.center(), ui::tr(name), area.east - area.west - 8, 15, enabled ? ink.ink : ink.edge, 106, false);
        }
        auto y = rowsTop_;
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            const auto height = i ? rowHeight : headingHeight;
            text({panel_.west + 12, y + height * 0.5}, rows_[i], rowsWidth_, i ? 14 : 21, i ? ink.ink : ink.line, 106, true);
            y += height;
        }
    }
    for (const auto& grip : grips_) {
        const bool active = grip.point == active_;
        const int z = active ? 101 : 98;
        const auto& toward = directions[grip.direction];
        const auto along = [&](double from) {
            return Point{grip.position.x + toward.x * from, grip.position.y + toward.y * from};
        };
        const auto begin = along(ringRadius), end = along(stemLength - gripSize * 0.5);
        for (const auto& [tint, half] : {std::pair{ink.casing, 2.5}, std::pair{ink.line, 1.}}) {
            const auto layer = z + (tint == ink.casing ? 0 : 1);
            if (toward.x != 0 && toward.y != 0) add(OverlayScreenPath{{begin, end}, false}, {tint, 0, half * 2}, layer);
            else {
                const auto x = toward.x == 0 ? half : 0, y = toward.y == 0 ? half : 0;
                add(box({std::min(begin.x, end.x) - x, std::min(begin.y, end.y) - y,
                         std::max(begin.x, end.x) + x, std::max(begin.y, end.y) + y}), {tint, tint, 0}, layer);
            }
        }
        add(box(around(grip.position, ringRadius + 1.5), ringRadius + 1.5), {ink.casing, 0, 5}, z);
        add(box(around(grip.position, ringRadius), ringRadius), {ink.line, 0, 2}, z + 1);
        add(box(around(grip.center, gripSize * 0.5), gripSize * 0.5),
            {active ? ink.casing : ink.line, active ? ink.active : ink.base, 2}, z + 1);
        text(grip.center, pointName(grip.point), gripSize - 10, 18, active ? ink.activeInk : ink.ink, z + 2, false);
    }
    for (const auto id : previous) {
        if (id >= firstControl + controlOverlays_.size()) batch.remove.push_back(id);
    }
    return batch;
}

std::optional<MeasureTool::Drawing> MeasureTool::draw() {
    Painted next{frame_, visible_ ? points_ : std::vector<GeoPoint>{}, active_, open_,
                 press_ ? std::optional{press_->target} : std::nullopt};
    // Nothing follows the camera while the points are hidden.
    if (!visible_) next.frame.view = {};
    if (painted_ == next) return {};
    painted_ = std::move(next);
    ready_ = false;
    retrying_ = std::exchange(rejected_, false);
    return Drawing{drawControls(), drawChart()};
}

OverlayBatch MeasureTool::reject(std::span<const OverlayId> lines) {
    OverlayBatch batch;
    for (std::size_t i = 0; i < paths_.size(); ++i) {
        const auto casing = firstPath + 2 * i;
        if (std::ranges::none_of(lines, [&](OverlayId id) { return id == casing || id == casing + 1; })) continue;
        paths_[i] = {};
        batch.remove.insert(batch.remove.end(), {casing, casing + 1});
    }
    if (!batch.remove.empty()) {
        painted_.reset();
        rejected_ = true;
        retry_ = !retrying_;
    }
    return batch;
}

bool MeasureTool::presented(std::span<const OverlayId> unavailable) {
    // Do not act on a button that could not be drawn.
    undrawn_ = std::ranges::any_of(unavailable, [&](OverlayId id) {
        return std::ranges::find(controlOverlays_, id) != controlOverlays_.end();
    });
    ready_ = !undrawn_;
    return std::exchange(retry_, false);
}

} // namespace chart
