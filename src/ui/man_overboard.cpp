/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "cache/cache_file.hpp"
#include "core/graticule.hpp"
#include "platform/files.hpp"
#include "ui/language.hpp"
#include "ui/man_overboard.hpp"
#include "ui/measure_tool.hpp"
#include "ui_widgets/panel_colors.hpp"
#include "ui_widgets/shapes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <fstream>
#include <locale>
#include <system_error>

namespace chart {
namespace {
using widgets::contains;
using namespace std::chrono_literals;

constexpr double margin = 4, padding = 8, gap = 4;
constexpr double titleHeight = 30;
// Wide windows put the buttons beside the text to leave more of the chart free.
constexpr double sideBySideWidth = 560;
// A wet finger slides. Farther away than this from the button it takes the press back.
constexpr double slip = 14;
constexpr double markRadius = 13;
// Both sides of a turn look alike when the mark is this close or this straight ahead.
constexpr double alongsideMetres = 10, straightDegrees = 3;
// A slower boat turns on the spot, so its course says nothing about its bow.
constexpr double steadySpeed = 0.5;
// Ground across the shorter side of the free chart when the mark is alongside.
constexpr double closestMetres = 300;

struct Colors {
    std::uint32_t base, edge, control, ink, red, redInk, pressed, warning, casing;
};

Colors colors(ChartPalette palette) {
    const auto [base, edge, control, ink] = widgets::panelColors(palette);
    const auto with = [&](std::uint32_t red, std::uint32_t redInk, std::uint32_t pressed, std::uint32_t warning,
                          std::uint32_t casing) {
        return Colors{widgets::withAlpha(base, 250), edge, control, ink, red, redInk, pressed, warning, casing};
    };
    if (palette == ChartPalette::night)
        return with(color(142, 24, 18), color(255, 190, 168), color(196, 52, 36), color(236, 141, 64), color(24, 4, 4));
    if (palette == ChartPalette::dusk)
        return with(color(190, 30, 36), color(255, 240, 234), color(236, 84, 76), color(246, 196, 92), color(250, 236, 230));
    return with(color(208, 24, 34), color(255, 255, 255), color(244, 92, 88), color(255, 206, 84), color(255, 255, 255));
}

Bounds around(Point center, double reach) {
    return {center.x - reach, center.y - reach, center.x + reach, center.y + reach};
}

std::string positionText(GeoPoint point) {
    return graticuleLabel(point.latitude * graticuleDegree, GraticuleAxis::latitude, 1) + "  " +
           graticuleLabel(point.longitude * graticuleDegree, GraticuleAxis::longitude, 1);
}

std::string utcText(UtcTime time, bool date) {
    const auto seconds = std::chrono::floor<std::chrono::seconds>(time);
    return date ? std::format("{:%F %T} UTC", seconds) : std::format("{:%T} UTC", seconds);
}

} // namespace

bool ManOverboard::shortcut(const SDL_Event& event) {
    if (event.type != SDL_KEYDOWN) return false;
    const auto key = event.key.keysym;
    if (key.mod & (KMOD_ALT | KMOD_GUI | KMOD_SHIFT)) return false;
    return key.sym == SDLK_PAUSE || (key.sym == SDLK_SPACE && (key.mod & KMOD_CTRL));
}

ManOverboardMark ManOverboard::capture(Clock::time_point now, UtcTime utc) const {
    using navigation::Fix;
    ManOverboardMark mark{.pressed = utc};
    const auto& position = vessel_.state.position;
    if (!position) return mark;
    const auto fix = vessel_.fix(now);
    const bool old = fix == Fix::lost || fix == Fix::stale;
    const auto age = std::chrono::ceil<std::chrono::seconds>(*vessel_.age(now));
    if (old && age > maximumFixAge) return mark;
    mark.position = GeoPoint{position->longitude, position->latitude};
    if (old) mark.fixAge = std::max(1s, age);
    return mark;
}

void ManOverboard::start(ManOverboardMark mark, Clock::time_point since) {
    // Somebody in a hurry presses again. The first position is the one that counts.
    if (!mark_) {
        mark_ = mark;
        since_ = since;
        seconds_ = 0;
        setStage(mark.position ? Stage::shown : Stage::placing);
    } else if (stage_ == Stage::ending) activate(Action::back);
    show_ = true;
}

void ManOverboard::restore(ManOverboardMark mark, Clock::time_point now, UtcTime utc) {
    mark_ = mark;
    // The clock of the system may have been wrong before it had a GPS or a network.
    since_ = now - std::max(UtcTime::duration{}, utc - mark.pressed);
    show_ = mark.position.has_value();
    setStage(mark.position ? Stage::shown : Stage::placing);
}

void ManOverboard::setStage(Stage stage) {
    if (stage_ == stage) return;
    stage_ = stage;
    // The buttons change places. Until the next layout a press must not find the old ones.
    controls_.clear();
}

void ManOverboard::activate(Action action) {
    if (!mark_) return;
    switch (action) {
    case Action::show:
        show_ = true;
        break;
    case Action::move:
        setStage(Stage::placing);
        break;
    case Action::back:
        setStage(mark_->position ? Stage::shown : Stage::placing);
        break;
    case Action::end:
        setStage(Stage::ending);
        break;
    case Action::remove:
        mark_.reset();
        way_.reset();
        show_ = false;
        setStage(Stage::idle);
        break;
    case Action::mark:
    case Action::none:
        break;
    }
}

ManOverboard::Action ManOverboard::hit(Point position) const {
    // Never act on a control that cannot be seen.
    if (undrawn_) return Action::none;
    const auto found = std::ranges::find_if(controls_, [&](const Control& control) {
        return contains(control.area, position);
    });
    return found == controls_.end() ? Action::none : found->action;
}

Bounds ManOverboard::control(Action action) const {
    const auto found = std::ranges::find(controls_, action, &Control::action);
    return found == controls_.end() ? Bounds{} : found->area;
}

bool ManOverboard::over(const Press& press) const {
    const auto area = control(press.action);
    return press.action != Action::none && area.valid() &&
        contains({area.west - slip, area.south - slip, area.east + slip, area.north + slip}, press.position);
}

bool ManOverboard::handle(const SDL_Event& event, Clock::time_point now, UtcTime utc) {
    if (shortcut(event)) {
        if (!event.key.repeat) {
            if (press_) press_->action = Action::none;
            start(capture(now, utc), now);
        }
        return true;
    }
    if (event.type == SDL_KEYDOWN) {
        const auto key = event.key.keysym;
        if (stage_ != Stage::ending || !frame_.allow ||
            (key.mod & (KMOD_CTRL | KMOD_ALT | KMOD_GUI | KMOD_SHIFT))) return false;
        const bool confirm = key.sym == SDLK_RETURN || key.sym == SDLK_KP_ENTER;
        if (!confirm && key.sym != SDLK_ESCAPE) return false;
        if (!event.key.repeat) activate(confirm ? Action::remove : Action::back);
        return true;
    }
    if (event.type == SDL_WINDOWEVENT) {
        // SDL can lose the release along with the focus. A new size moves everything under the pointer.
        if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) press_.reset();
        else if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED && press_) press_->action = Action::none;
        return false;
    }
    using Phase = widgets::PointerEvent::Phase;
    using Step = widgets::PointerOwner::Step;
    const auto input = widgets::pointerEvent(event, frame_.size);
    if (!input) return false;
    if (press_) {
        const auto step = press_->owner.follow(*input);
        if (step == Step::other) return true;
        if (step != Step::lost) {
            press_->position = input->position;
            if (step == Step::move) return true;
            const auto press = *std::exchange(press_, std::nullopt);
            if (!over(press)) return true;
            if (press.action == Action::mark) start(press.mark, press.since);
            else activate(press.action);
            return true;
        }
        // The release never arrived. Start over with this event.
        press_.reset();
        if (input->phase == Phase::move) return false;
    }
    const auto action = hit(input->position);
    const bool panel = panel_.valid() && contains(panel_, input->position);
    if (input->phase == Phase::wheel) return panel;
    if (input->phase != Phase::down || (action == Action::none && !panel)) return false;
    press_ = Press{input->primary() ? action : Action::none, widgets::PointerOwner(*input), input->position, now,
                   capture(now, utc)};
    return true;
}

bool ManOverboard::escape(const SDL_Event& event) {
    if (!mark_ || event.type != SDL_KEYDOWN || event.key.keysym.sym != SDLK_ESCAPE) return false;
    if (!event.key.repeat) activate(stage_ == Stage::placing && mark_->position ? Action::back : Action::end);
    return true;
}

bool ManOverboard::place(Point tap) {
    if (!placing() || !frame_.allow) return false;
    const auto projected = ChartCoordinates(frame_.view, frame_.size, frame_.size).projectedAtScreen(tap);
    // A tilted or fully zoomed out view also shows space beyond the chart.
    if (!std::isfinite(projected.x) || !(std::abs(projected.y) <= worldWidth * 0.5)) return true;
    mark_->position = toGeographic(projected);
    mark_->fixAge = {};
    setStage(Stage::shown);
    return true;
}

void ManOverboard::updateWay(Clock::time_point now) {
    using navigation::Fix;
    way_.reset();
    const auto& state = vessel_.state;
    const auto fix = vessel_.fix(now);
    // A distance from an old position would be wrong without looking wrong.
    if (!mark_ || !mark_->position || !state.position || fix == Fix::lost || fix == Fix::stale) return;
    const GeoPoint boat{state.position->longitude, state.position->latitude};
    way_ = Way{boat, geodesicInverse(boat, *mark_->position), {}};
    auto bow = state.heading();
    if (!bow && state.courseTrue && state.speedMetresPerSecond.value_or(0) >= steadySpeed) bow = *state.courseTrue;
    if (bow && way_->route.distanceMetres >= alongsideMetres)
        way_->turn = std::remainder(way_->route.initialBearingDegrees - *bow, 360.);
}

bool ManOverboard::tick(const navigation::Snapshot& vessel, Clock::time_point now) {
    vessel_ = vessel;
    bool changed = false;
    if (press_ && press_->action == Action::mark && now - press_->since >= holdTime) {
        if (over(*press_)) {
            start(press_->mark, press_->since);
            changed = true;
        }
        press_->action = Action::none;
    }
    updateWay(now);
    if (!mark_) return changed;
    const auto seconds = std::chrono::floor<std::chrono::seconds>(now - since_).count();
    changed |= frame_.allow && seconds != seconds_;
    seconds_ = seconds;
    return changed;
}

std::optional<std::chrono::milliseconds> ManOverboard::wait(Clock::time_point now) const {
    using std::chrono::milliseconds;
    // One more millisecond, because a timer that is early would only wait again.
    const auto until = [](Clock::duration left) {
        return std::max(0ms, std::chrono::ceil<milliseconds>(left)) + 1ms;
    };
    if (press_ && press_->action == Action::mark) return until(press_->since + holdTime - now);
    if (!mark_ || !frame_.allow) return {};
    return until(1s - (now - since_) % 1s);
}

View ManOverboard::framed(View view, Point size, const Bounds& area, bool force) const {
    if (!mark_ || !mark_->position || !area.valid()) return view;
    const double width = area.east - area.west, height = area.north - area.south;
    const auto mark = nearestWorldCopy(toProjected(*mark_->position), view.center.x);
    // Beside the mark, even where the 180 degree meridian runs between them.
    const auto boat = way_ ? nearestWorldCopy(toProjected(way_->boat), mark.x) : mark;
    const auto camera = [&] { return ChartCoordinates(view, size, size); };
    const auto a = camera().screenAtProjected(mark), b = camera().screenAtProjected(boat);
    const Point middle{(mark.x + boat.x) * 0.5, (mark.y + boat.y) * 0.5};
    // Leave room to move, so that the chart does not have to follow every fix.
    const auto closest = closestMetres / std::min(width, height) / projectedToGroundScale(middle.y);
    const auto wanted = std::max(closest, view.metersPerPixel *
        std::max(std::abs(a.x - b.x) / width, std::abs(a.y - b.y) / height) / 0.65);
    const Bounds inner{area.west + width * 0.06, area.south + height * 0.06,
                       area.east - width * 0.06, area.north - height * 0.06};
    // Only a boat that comes back calls for a closer look.
    const bool close = !way_ || view.metersPerPixel <= wanted * 3;
    if (!force && close && contains(inner, a) && contains(inner, b)) return view;
    view.metersPerPixel = wanted;
    view.center = middle;
    const auto center = camera().projectedAtScreen({size.x * 0.5, size.y * 0.5});
    const auto free = camera().projectedAtScreen(area.center());
    view.center = {middle.x + center.x - free.x, middle.y + center.y - free.y};
    return view;
}

std::string ManOverboard::elapsedText() const {
    const auto hours = seconds_ / 3600, minutes = seconds_ / 60 % 60, seconds = seconds_ % 60;
    return hours ? std::format("{}:{:02}:{:02}", hours, minutes, seconds) : std::format("{:02}:{:02}", minutes, seconds);
}

std::vector<ManOverboard::Row> ManOverboard::panelRows() const {
    std::vector<Row> rows;
    if (!mark_) return rows;
    if (stage_ == Stage::ending) rows.push_back({Role::prompt, ui::tr("End and delete the mark?")});
    else if (stage_ == Stage::placing) rows.push_back({Role::prompt, ui::tr("Tap the chart to set the mark")});
    else if (way_) {
        const auto bearing = std::lround(way_->route.initialBearingDegrees) % 360;
        rows.push_back({Role::heading, MeasureTool::distanceText(way_->route.distanceMetres) + "  " +
                                           std::format("{:03}°T", bearing)});
    }
    if (!mark_->position) rows.push_back({Role::warning, ui::tr("Position unavailable")});
    else if (mark_->fixAge > 0s) rows.push_back({Role::warning, ui::tr("Last GPS position") + "  " +
        ui::isolate(std::format("{} s", mark_->fixAge.count()))});
    if (mark_->position) rows.push_back({rows.empty() ? Role::heading : Role::position, positionText(*mark_->position)});
    rows.push_back({Role::detail, utcText(mark_->pressed, seconds_ >= 12 * 3600)});
    return rows;
}

std::vector<std::string> ManOverboard::rows() const {
    std::vector<std::string> result;
    for (const auto& [area, row] : rows_) result.push_back(row.text);
    return result;
}

void ManOverboard::placePanel() {
    panel_ = {};
    rows_.clear();
    controls_.clear();
    if (mark_ || !frame_.allow) button_ = {};
    if (button_.valid()) controls_.push_back({button_, Action::mark, "MOB"});
    if (!mark_ || !frame_.allow || frame_.size.x < 200 || frame_.bottom < 120) return;

    const bool wide = frame_.size.x >= sideBySideWidth;
    const auto width = std::min(wide ? 620. : 400., frame_.size.x - 2 * margin);
    const auto buttonHeight = std::clamp(buttonSize * frame_.buttonScale, buttonSize, buttonSize * 1.5);
    auto rows = panelRows();
    const auto heightOf = [](const Row& row) { return row.role == Role::heading || row.role == Role::prompt ? 32. : 20.; };
    const auto heightFor = [&] {
        double text = 0;
        for (const auto& row : rows) text += heightOf(row);
        return titleHeight + margin + padding + (wide ? std::max(buttonHeight, text) : text + gap + buttonHeight);
    };
    // Give up the time and then the position before most of the chart.
    while (rows.size() > 1 && heightFor() > frame_.bottom * 0.6) rows.pop_back();
    const auto west = std::floor((frame_.size.x - width) * 0.5), bottom = frame_.bottom - margin;
    panel_ = {west, std::max(0., bottom - heightFor()), west + width, bottom};

    const auto buttonsWest = wide ? panel_.east - padding - 276 : panel_.west + padding;
    const auto textEast = wide ? buttonsWest - padding : panel_.east - padding;
    auto y = panel_.south + margin + titleHeight;
    for (auto& row : rows) {
        const auto height = heightOf(row);
        rows_.push_back({{panel_.west + padding + gap, y, textEast, y + height}, std::move(row)});
        y += height;
    }
    // Another tap of a hasty finger where the button was finds Show. The two
    // buttons that end it are apart, so a double tap cannot remove the mark.
    struct Slot {
        Action action;
        const char* label;
    };
    const auto slots = [&]() -> std::array<Slot, 3> {
        if (stage_ == Stage::ending) return {{{Action::remove, "End"}, {}, {Action::back, "Back"}}};
        if (!mark_->position) return {{{}, {}, {Action::end, "End"}}};
        return {{{Action::show, "Show"},
                 stage_ == Stage::placing ? Slot{Action::back, "Back"} : Slot{Action::move, "Move mark"},
                 {Action::end, "End"}}};
    }();
    const auto stride = (panel_.east - padding - buttonsWest + gap) / double(slots.size());
    const auto buttonsBottom = bottom - margin;
    for (std::size_t i = 0; i < slots.size(); ++i) {
        if (slots[i].action == Action::none) continue;
        const auto x = buttonsWest + stride * double(i);
        controls_.push_back({{x, buttonsBottom - buttonHeight, x + stride - gap, buttonsBottom},
                             slots[i].action, slots[i].label});
    }
}

void ManOverboard::layout(Frame frame) {
    if (press_ && (frame.size != frame_.size || !frame.allow)) press_->action = Action::none;
    frame_ = std::move(frame);
    placePanel();
}

void ManOverboard::placeButton(const Bounds& area) {
    if (mark_ || !frame_.allow) return;
    button_ = area;
    controls_.clear();
    if (button_.valid()) controls_.push_back({button_, Action::mark, "MOB"});
}

OverlayBatch ManOverboard::drawLine() {
    if (!way_ || !frame_.allow) {
        line_.reset();
        return lineOverlays_.clear();
    }
    const auto& mark = *mark_->position;
    // The path keeps its shape between two powers of two of the scale.
    const auto scale = std::exp2(std::floor(std::log2(frame_.view.metersPerPixel)));
    const auto key = std::tuple{way_->boat, mark, scale, frame_.palette};
    if (line_ == key) return {};
    line_ = key;
    auto paint = lineOverlays_.painter();
    const auto pieces = geodesicPieces(way_->boat, mark, {.tolerance = 0.35 * scale, .maximumPoints = 256});
    if (!pieces.empty()) {
        const auto ink = colors(frame_.palette);
        paint.add(OverlayPaths{pieces}, {ink.casing, 0, 7}, 88);
        paint.add(OverlayPaths{pieces}, {ink.red, 0, 3.5}, 89);
    }
    return lineOverlays_.replace(std::move(paint));
}

OverlayBatch ManOverboard::drawControls() {
    auto paint = controlOverlays_.painter();
    const auto ink = colors(frame_.palette);
    const auto held = [&](Action action) { return press_ && press_->action == action; };
    if (button_.valid()) {
        const auto side = button_.east - button_.west;
        paint.box(button_, {ink.redInk, held(Action::mark) ? ink.pressed : ink.red, 2}, 107, side * 0.5);
        paint.text(button_.center(), "MOB", side - 8, side * 0.31, ink.redInk, 108);
    }
    if (panel_.valid()) {
        paint.box(panel_, {ink.red, ink.base, 2}, 107, 8);
        const Bounds title{panel_.west + margin, panel_.south + margin, panel_.east - margin, panel_.south + titleHeight};
        paint.box(title, {ink.red, ink.red, 0}, 108, 5);
        const auto y = title.center().y;
        constexpr double clock = 96;
        paint.text({title.west + padding, y}, ui::tr("Man overboard"), title.east - title.west - clock - padding, 17,
                   ink.redInk, 109, true);
        paint.text({title.east - clock * 0.5, y}, elapsedText(), clock, 21, ink.redInk, 109);
        for (const auto& [area, row] : rows_) {
            const auto middle = area.center().y;
            const auto width = area.east - area.west;
            if (row.role == Role::heading && way_) {
                // The three numbers to steer by, in fixed columns so that they stay readable while they change.
                const auto split = row.text.find("  ");
                paint.text({area.west, middle}, row.text.substr(0, split), width * 0.42, 25, ink.ink, 109, true);
                paint.text({area.west + width * 0.43, middle}, row.text.substr(split + 2), width * 0.3, 25, ink.ink, 109, true);
                if (!way_->turn) continue;
                // A triangle to the side that the bow has to turn to, or ahead.
                const auto degrees = std::lround(std::abs(*way_->turn));
                const bool ahead = degrees <= straightDegrees, port = *way_->turn < 0;
                const auto number = area.east - 48;
                const Point tip{ahead || port ? number - 12 : area.east - 9, middle};
                const auto facing = ahead ? 0. : port ? 270. : 90.;
                paint.add(OverlayScreenPath{{widgets::polar(tip, facing, 9), widgets::polar(tip, facing + 130, 10),
                                             widgets::polar(tip, facing - 130, 10)}, true}, {ink.warning, ink.warning, 1}, 109);
                if (!ahead) paint.text({port ? number + 22 : number, middle}, std::format("{}°", degrees), 48, 20, ink.warning, 109);
                continue;
            }
            const auto size = row.role == Role::heading ? 20. : row.role == Role::prompt ? 17. :
                row.role == Role::position ? 16. : 14.;
            paint.text({area.west, middle}, row.text, width, size, row.role == Role::warning ? ink.warning : ink.ink, 109, true);
        }
        for (const auto& control : controls_) {
            const bool ends = control.action == Action::remove;
            paint.box(control.area, {ends ? ink.redInk : ink.edge, held(control.action) ? ink.pressed : ends ? ink.red : ink.control, 1}, 108, 6);
            paint.text(control.area.center(), ui::tr(control.label), control.area.east - control.area.west - 8, 15,
                       ends ? ink.redInk : ink.ink, 109);
        }
    }
    if (frame_.allow && mark_ && mark_->position) {
        const auto at = ChartCoordinates(frame_.view, frame_.size, frame_.size).screenAtGeo(*mark_->position);
        if (contains({-60, -20, frame_.size.x + 20, frame_.size.y + 20}, at)) {
            const Bounds label{at.x + markRadius + 3, at.y - 10, at.x + markRadius + 43, at.y + 10};
            paint.box(label, {ink.casing, ink.red, 1}, 93, 4);
            paint.text(label.center(), "MOB", 36, 13, ink.redInk, 94);
            paint.box(around(at, markRadius), {ink.casing, ink.red, 2.5}, 93, markRadius);
            for (const double angle : {45., 135.})
                paint.add(OverlayScreenPath{{widgets::polar(at, angle, 7), widgets::polar(at, angle + 180, 7)}, false},
                          {ink.redInk, 0, 2.5}, 94);
        }
    }
    return controlOverlays_.replace(std::move(paint));
}

std::optional<ManOverboard::Drawing> ManOverboard::draw() {
    auto frame = frame_;
    // Nothing follows the camera without a mark on the chart.
    if (!mark_ || !mark_->position || !frame.allow) frame.view = {};
    const auto known = way_ ? std::optional{way_->boat} : std::nullopt;
    Painted next{std::move(frame), mark_, stage_, frame_.allow && mark_ ? seconds_ : 0, known, turn(), button_,
                 press_ ? press_->action : Action::none};
    if (painted_ == next) return {};
    painted_ = std::move(next);
    return Drawing{drawControls(), drawLine()};
}

void ManOverboard::presented(std::span<const OverlayId> unavailable) {
    undrawn_ = controlOverlays_.missing(unavailable);
}

namespace {
constexpr auto fileName = "man-overboard";
constexpr auto format = "MAN-OVERBOARD-1";
} // namespace

std::optional<ManOverboardMark> readManOverboard(const std::filesystem::path& cacheDirectory) {
    namespace fs = std::filesystem;
    const auto path = cacheDirectory / fileName;
    std::error_code error;
    if (!fs::is_regular_file(fs::symlink_status(path, error)) || fs::file_size(path, error) > 256 || error) return {};
    std::ifstream input(path);
    input.imbue(std::locale::classic());
    std::string magic, rest;
    long long pressed{}, age{};
    int positions{};
    if (!(input >> magic >> pressed >> age >> positions) || magic != format || positions < 0 || positions > 1) return {};
    GeoPoint point;
    if (positions && !(input >> point.latitude >> point.longitude)) return {};
    // Dates from 1970 to 2100, which also rules out an overflow.
    if (input >> rest || pressed < 0 || pressed > 4'102'444'800'000 || age < 0 || age > ManOverboard::maximumFixAge.count() ||
        !(std::abs(point.latitude) <= 90) || !(std::abs(point.longitude) <= 180)) return {};
    return ManOverboardMark{UtcTime{std::chrono::milliseconds{pressed}},
                            positions ? std::optional{point} : std::nullopt, std::chrono::seconds{age}};
}

void writeManOverboard(const std::filesystem::path& cacheDirectory, const ManOverboardMark& mark) {
    auto text = std::format("{}\n{} {} {}", format, mark.pressed.time_since_epoch().count(), mark.fixAge.count(),
                            mark.position ? 1 : 0);
    if (mark.position) text += std::format(" {:.9f} {:.9f}", mark.position->latitude, mark.position->longitude);
    text += '\n';
    publishFile(cacheDirectory / fileName, {{reinterpret_cast<const std::uint8_t*>(text.data()), text.size()}}, true);
    platform::syncDirectory(cacheDirectory);
}

void removeManOverboard(const std::filesystem::path& cacheDirectory, const ManOverboardMark& ended) {
    if (const auto stored = readManOverboard(cacheDirectory); stored && stored->pressed != ended.pressed) return;
    std::filesystem::remove(cacheDirectory / fileName);
    // Even if the file was gone already, because an earlier try may have failed after that.
    platform::syncDirectory(cacheDirectory);
}

std::string describe(const ManOverboardMark& mark) {
    auto text = utcText(mark.pressed, true);
    if (!mark.position) return text + " | no position";
    text += " | " + positionText(*mark.position);
    if (mark.fixAge > 0s) text += std::format(" | GPS position {} s old", mark.fixAge.count());
    return text;
}

} // namespace chart
