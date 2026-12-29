/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "object_search.hpp"
#include "categories.hpp"
#include "../measure_tool.hpp"
#include "../setup/pack_controls.hpp"
#include "../../ui_widgets/key_pad.hpp"
#include "../../ui_widgets/pointer.hpp"

#include <chart_api/chart/language.hpp>

#include <SDL.h>

#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <format>
#include <mutex>
#include <numbers>
#include <thread>
#include <utility>

namespace chart::app {
namespace {

namespace api = chart_api::chart;
using Answer = api::Result<api::FoundObjects>;
using Clock = std::chrono::steady_clock;
using ui::tr;
using widgets::Click;
using widgets::contains;
using widgets::fitText;
using widgets::textWidth;

constexpr std::size_t listed = 60;
constexpr double metresPerNm = 1852;
constexpr std::array<int, 4> reaches{0, 2, 10, 50}; // Nautical miles, without a limit at first.

// Keeps only the latest question. An older one stops where it is.
class Worker {
public:
    ~Worker() {
        {
            const std::lock_guard lock(mutex_);
            current_.request_stop();
        }
        thread_.request_stop();
    }
    void connect(ObjectSearch::Find find) { find_ = std::move(find); }

    void ask(api::ObjectRequest request) {
        {
            const std::lock_guard lock(mutex_);
            current_.request_stop();
            next_ = std::move(request);
            answer_.reset();
            waiting_ = true;
        }
        if (!thread_.joinable()) thread_ = std::jthread([this](std::stop_token stop) { run(stop); });
        ready_.notify_one();
    }
    void cancel() {
        const std::lock_guard lock(mutex_);
        current_.request_stop();
        next_.reset();
        answer_.reset();
        waiting_ = false;
    }
    [[nodiscard]] bool waiting() const {
        const std::lock_guard lock(mutex_);
        return waiting_;
    }
    [[nodiscard]] std::optional<Answer> take() {
        const std::lock_guard lock(mutex_);
        if (answer_) waiting_ = false;
        return std::exchange(answer_, std::nullopt);
    }

private:
    void run(std::stop_token stop) {
        for (;;) {
            std::unique_lock lock(mutex_);
            if (!ready_.wait(lock, stop, [&] { return next_.has_value(); })) return;
            const auto request = *std::exchange(next_, std::nullopt);
            current_ = std::stop_source();
            if (stop.stop_requested()) return;
            const auto mine = current_.get_token();
            lock.unlock();
            auto answer = find_ ? find_(request, mine) : Answer(api::Error{api::ErrorCode::unavailable, "No charts"});
            lock.lock();
            if (!mine.stop_requested()) answer_ = std::move(answer);
        }
    }

    ObjectSearch::Find find_;
    mutable std::mutex mutex_;
    std::condition_variable_any ready_;
    std::stop_source current_;
    std::optional<api::ObjectRequest> next_;
    std::optional<Answer> answer_;
    bool waiting_{};
    std::jthread thread_;
};

std::string_view trimmed(std::string_view text) {
    const auto first = text.find_first_not_of(' ');
    return first == text.npos ? std::string_view{} : text.substr(first, text.find_last_not_of(' ') - first + 1);
}

GeoPoint geo(const api::GeoPosition& position) { return {position.longitude, position.latitude}; }

bool isPoint(const api::FoundObject& object) {
    const auto& bounds = object.feature.bounds;
    return !bounds || (bounds->west == bounds->east && bounds->south == bounds->north);
}

} // namespace

struct ObjectSearch::Panel : setup::PackControls {
    enum class Page { home, results };

    struct Press {
        widgets::PointerOwner owner;
        Point start, at;
        Bounds area;
    };

    Frame frame;
    bool visible{}, dirty{true}, packs{};
    Page view{Page::home};

    // The question.
    const search::Category* category{};
    widgets::TextField field;
    bool typing{}; // The name has the page's attention.
    bool keys{};   // The keys are on the screen.
    std::size_t reach{};
    bool fromBoat{};
    std::optional<GeoPoint> center, boat; // As the page opened.

    // The answer.
    api::FoundObjects found;
    std::vector<search::Look> looks;
    bool answered{}; // To the question as it stands.
    std::optional<api::Error> failure;
    Clock::time_point asked{};
    int firstRow{-1};

    // The object on the chart.
    std::optional<std::size_t> chosen;
    std::optional<Target> target;
    widgets::OverlayBlock cardBlock{(1ULL << 47) + 5000};
    std::vector<widgets::Control> cardControls;
    Bounds card_{};

    std::optional<Press> pressed;
    Worker worker; // Last, so that it ends first.

    Panel() { block = widgets::OverlayBlock{1ULL << 47}; }

    // --- The question ---

    [[nodiscard]] GeoPoint origin() const { return fromBoat && boat ? *boat : center.value_or(GeoPoint{}); }

    void show() {
        if (!visible) SDL_StartTextInput();
        visible = dirty = true;
        const auto at = toGeographic(frame.view.center);
        center = GeoPoint{std::remainder(at.longitude, 360.), std::clamp(at.latitude, -90., 90.)};
        boat = frame.boat;
        // Far from the boat people plan ahead. The part of the chart in front of them counts.
        fromBoat = false;
        if (boat && frame.size.x > 0) {
            const auto p = ChartCoordinates(frame.view, frame.size, frame.size).screenAtGeo(*boat);
            fromBoat = p.x >= 0 && p.x <= frame.size.x && p.y >= 0 && p.y <= frame.size.y;
        }
        home();
    }
    void home() {
        view = Page::home;
        category = {};
        field = {};
        typing = keys = false;
        reach = 0;
        page = 0;
        focus = -1;
        chosen.reset();
        forget();
    }
    void forget() {
        worker.cancel();
        found = {};
        looks.clear();
        failure.reset();
        answered = false;
    }
    void close() {
        if (std::exchange(visible, false)) SDL_StopTextInput();
        pressed.reset();
        worker.cancel();
        dirty = true;
    }
    void back() {
        if (keys) keys = false;
        else if (view == Page::results) home();
        else close();
    }
    void choose(const search::Category& wanted) {
        home();
        category = &wanted;
        view = Page::results;
        ask();
    }
    void write() {
        view = Page::results;
        typing = true;
        keys = frame.touch;
        focus = -1;
    }
    void edited() {
        view = Page::results;
        typing = true;
        page = 0;
        focus = -1;
        ask();
    }
    void ask() {
        api::ObjectRequest request;
        request.name = std::string(trimmed(field.text));
        if (category) request.kinds = category->kinds;
        // One letter fits half of the chart. Other scripts say more with one.
        if (request.name.size() < 2) request.name.clear();
        failure.reset();
        if (request.name.empty() && !category) {
            forget();
            return;
        }
        const auto from = origin();
        request.near = {from.latitude, from.longitude};
        if (reach) request.radiusMeters = reaches[reach] * metresPerNm;
        request.limit = listed;
        answered = false;
        asked = Clock::now();
        worker.ask(std::move(request));
    }
    void again() {
        page = 0;
        focus = -1;
        ask();
    }

    bool tick() {
        if (auto answer = worker.take()) {
            answered = true;
            if (*answer) {
                found = std::move(*answer).value();
                failure.reset();
            } else {
                found = {};
                failure = answer->error();
            }
            looks.clear();
            for (const auto& object : found.objects) looks.push_back(search::look(object));
            page = 0;
            // The rows under the finger have changed.
            pressed.reset();
            dirty = true;
        } else if (visible && worker.waiting()) dirty = true; // The sign of life moves.
        return dirty && (visible || chosen);
    }

    // --- Texts ---

    [[nodiscard]] unsigned hue(search::Tint tint) const {
        switch (tint) {
        case search::Tint::sky: return sky;
        case search::Tint::amber: return amber;
        case search::Tint::coral: return coral;
        case search::Tint::violet: return violet;
        case search::Tint::accent: break;
        }
        return accent;
    }
    [[nodiscard]] std::string title(std::size_t i) const {
        const auto& name = found.objects[i].feature.name;
        return name.empty() ? looks[i].type : name;
    }
    [[nodiscard]] std::string subtitle(std::size_t i) const {
        const auto& object = found.objects[i];
        std::string text;
        const auto add = [&](const std::string& part) {
            if (!part.empty()) text += (text.empty() ? "" : "  ·  ") + part;
        };
        add(object.otherName);
        if (!object.feature.name.empty()) add(looks[i].type);
        add(search::facts(object, frame.feet));
        return text;
    }
    // Distances of areas are to their nearest part, so only a point can follow the boat.
    [[nodiscard]] std::pair<double, std::optional<double>> way(const api::FoundObject& object) const {
        if (fromBoat && frame.boat && isPoint(object)) {
            const auto line = geodesicInverse(*frame.boat, geo(object.position));
            return {line.distanceMetres, line.distanceMetres > 1 ? std::optional(line.initialBearingDegrees) : std::nullopt};
        }
        return {object.distanceMeters, object.bearingTrue};
    }

    // Distance above bearing. The arrow points there on a chart with north up.
    void distance(widgets::OverlayPainter& out, Bounds b, const api::FoundObject& object, bool live) {
        const auto [metres, bearing] = live ? way(object) : std::pair{object.distanceMeters, object.bearingTrue};
        std::swap(paint, out);
        if (!bearing) {
            label(b, metres < 1 ? tr("Here") : ui::isolate(MeasureTool::distanceText(metres)), 17, accent, true);
        } else {
            const double y = b.center().y;
            label({b.west, y - 23, b.east, y + 1}, ui::isolate(MeasureTool::distanceText(metres)), 17, accent, true);
            const Point c{b.center().x - 22, y + 13};
            const auto at = [&](double turn, double length) { return widgets::polar(c, *bearing + turn, length); };
            shape({at(0, 8), at(145, 7.5), at(180, 3), at(215, 7.5)}, muted(), 6);
            label({c.x + 8, y + 1, c.x + 60, y + 25}, ui::isolate(std::format("{:03.0f}°", std::fmod(std::round(*bearing), 360.))),
                  14, muted());
        }
        std::swap(paint, out);
    }

    // --- The page ---

    void inputBox(Bounds b, bool active) {
        paint.box(b, {active ? accent : edge(), card, active ? 2. : 1.}, 1, 14);
        const bool clear = !field.text.empty();
        const double side = 44, y = b.center().y;
        const auto at = [&](double x) { return Point{rtl ? b.west + b.east - x : x, y}; };
        const std::string symbol(category ? category->icon : "search");
        icon(at(b.west + 26), symbol, 26, category ? hue(category->tint) : active ? accent : muted());
        const Bounds text = mirrorIn(b, {b.west + 46, b.south, b.east - (clear ? side : 8), b.north});
        const bool empty = field.text.empty();
        auto shown = empty ? tr("Name of a place, light or buoy") : field.text;
        const double size = empty ? 17 : 20;
        if (empty) label(text, shown, size, muted(), false, true);
        else {
            // The end of a long name matters while it grows.
            const double room = wide(text) - 14;
            while (textWidth(shown, size, true) > room && shown.size() > 1) {
                std::size_t n = 1;
                while (n < shown.size() && (shown[n] & 0xc0) == 0x80) ++n;
                shown.erase(0, n);
            }
            label(text, shown, size, field.selected ? accent : ink, true, true);
        }
        if (active) {
            const double length = empty ? 0 : textWidth(shown, size, true);
            const double x = rtl ? text.east - 6 - length : text.west + 6 + length;
            stroke({{x, y - 13}, {x, y + 13}}, accent, 2, 7);
        }
        press(b, [this] { write(); });
        if (clear) {
            const auto cross = at(b.east - side / 2);
            icon(cross, "close-google", 22, muted());
            // The first control under a finger acts, so this one has to go first.
            controls.insert(controls.end() - 1, {{cross.x - side / 2, b.south, cross.x + side / 2, b.north}, [this] {
                field.open({});
                edited();
                keys = frame.touch;
            }});
        }
    }
    [[nodiscard]] Bounds mirrorIn(const Bounds& outer, Bounds b) const {
        return rtl ? Bounds{outer.west + outer.east - b.east, b.south, outer.west + outer.east - b.west, b.north} : b;
    }

    void segments(Bounds b, std::size_t count, auto draw) {
        const double width = (wide(b) + 6) / double(count);
        for (std::size_t i = 0; i < count; ++i)
            draw(mirrorIn(b, {b.west + double(i) * width, b.south, b.west + double(i + 1) * width - 6, b.north}), i);
    }
    // Distances count from the boat or from the middle of the chart.
    void originSwitch(Bounds b) {
        segments(b, 2, [&](Bounds part, std::size_t i) {
            const bool own = i == 0, on = fromBoat == own, possible = !own || boat;
            paint.box(part, {on ? accent : edge(), on ? blend(card, accent, 18) : card, on ? 2. : 1.}, 1, 12);
            const unsigned tint = on ? accent : possible ? ink : edge();
            const auto text = tr(own ? "Near the boat" : "Near the chart center");
            const auto symbol = mirrorIn(part, {part.west, part.south, part.west + 38, part.north}).center();
            icon({symbol.x, symbol.y}, own ? "ship" : "center-iec", 22, tint);
            label(mirrorIn(part, {part.west + 34, part.south, part.east - 4, part.north}), text, 15, tint, on, true);
            if (possible && !on) press(part, [this, own] {
                fromBoat = own;
                if (view == Page::results) again();
            });
        });
    }

    void drawHome() {
        header(tr("Search"), [this] { close(); }, true);
        const double height = shallow() ? 48 : 56;
        Bounds line{left, top, right, top + height};
        if (split()) {
            const auto start = left + (right - left) * .5;
            inputBox(mirror({left, top, start - 10, top + height}), false);
            originSwitch(mirror({start, top, right, top + height}));
            top += height + 12;
        } else {
            inputBox(line, false);
            originSwitch({left, line.north + 8, right, line.north + 52});
            top = line.north + 62;
        }
        const auto list = search::categories();
        const int columns = !split() ? 3 : tall({left, top, right, bottom}) < 300 ? 6 : 4;
        grid({left, top, right, bottom}, int(list.size()), columns, shallow() ? 76 : 84, 150, [&](Bounds b, int i) {
            const auto& entry = list[std::size_t(i)];
            const auto tint = hue(entry.tint);
            panel(b);
            const double height = tall(b), side = std::clamp(height * .46, 34., 68.);
            const double text = 24, gap = std::min(10., (height - side - text) / 3), y = b.center().y - (side + gap + text) / 2;
            badge({b.center().x, y + side / 2}, side, std::string(entry.icon), tint);
            label({b.west + 2, y + side + gap - 2, b.east - 2, y + side + gap + text + 2}, tr(entry.title), 16, ink);
            press(b, [this, &entry] { choose(entry); });
        });
    }

    void drawHeader() {
        const double y = shallow() ? 27 : 32, side = 44;
        const bool writing = typing || !category || !field.text.empty();
        const auto backButton = mirror({left, y - side / 2, left + side, y + side / 2});
        paint.box(backButton, {edge(), card, 1}, 1, side / 2);
        icon(backButton.center(), rtl ? "arrow-right-google" : "arrow-left-google", 24, ink);
        press(backButton, [this] {
            keys = false;
            home();
        });
        const double from = left + side + 10;
        if (writing) inputBox(mirror({from, y - 24, right, y + 24}), typing);
        else {
            badge(mirror({from, y - 20, from + 40, y + 20}).center(), 40, std::string(category->icon), hue(category->tint));
            label(mirror({from + 48, y - 24, right - side - 8, y + 24}), tr(category->title), 22, ink, true, true);
            iconButton(mirror({right - side, y - side / 2, right, y + side / 2}), "search", ink, [this] { write(); });
        }
        top = y + 24 + 10;
    }

    void drawReach() {
        const double height = 44, side = boat ? 52 : 0;
        const Bounds line{left, top, right, top + height};
        if (boat) {
            // One button turns the way of counting around. The home page explains it.
            const auto b = mirror({left, top, left + side, top + height});
            iconButton(b, fromBoat ? "ship" : "center-iec", accent, [this] {
                fromBoat = !fromBoat;
                again();
            }, true);
        }
        segments(mirror({left + (side ? side + 8 : 0), line.south, right, line.north}), reaches.size(), [&](Bounds b, std::size_t i) {
            const bool on = reach == i;
            paint.box(b, {on ? accent : edge(), on ? blend(card, accent, 18) : card, on ? 2. : 1.}, 1, height / 2);
            label(b, i ? ui::isolate(std::format("{} NM", reaches[i])) : tr("Any distance"), 15, on ? accent : ink, on);
            if (!on) press(b, [this, i] {
                reach = i;
                again();
            });
        });
        top += height + 8;
    }

    void drawKeys() {
        const double rows = shallow() ? 4 : 5, room = bottom - top;
        const double height = std::min(rows * (shallow() ? 40 : 52), std::max(160., room * (narrow() ? .56 : .6)));
        const double half = std::min(right - left, 860.) / 2, middle = (left + right) / 2;
        const Bounds area{middle - half, bottom - height, middle + half, bottom};
        for (auto& key : widgets::letterPad(area, field)) {
            using Action = widgets::PadKey::Action;
            const bool apply = key.action == Action::apply, letter = key.action == Action::text;
            const bool shifted = key.action == Action::shift && field.shift != widgets::TextField::Shift::off;
            paint.box(key.area, {edge(), apply ? accent : shifted ? blend(card, accent, 30) : letter ? card : blend(card, bg, 45), 1}, 2, 8);
            const auto c = key.area.center();
            if (apply) icon(c, "search", 26, bg);
            else if (key.text == " ") stroke({{c.x - 26, c.y + 1}, {c.x - 26, c.y + 6}, {c.x + 26, c.y + 6}, {c.x + 26, c.y + 1}}, muted(), 2, 6);
            else if (const std::string symbol = widgets::keySymbol(key, field); !symbol.empty()) icon(c, symbol, 24, ink);
            else label(key.area, key.text, letter ? 21 : 16, ink, letter);
            press(key.area, [this, key] {
                if (key.action == Action::apply) {
                    keys = false;
                    return;
                }
                const auto before = field.text;
                field.press(key);
                if (field.text != before) edited();
            });
        }
        bottom = area.south - 8;
    }

    void nothing(const std::string& symbol, const std::string& text, const std::string& hint, const std::string& action = {},
                 Click click = {}) {
        const double room = bottom - top, x = (left + right) / 2, half = std::min(right - left, 560.) / 2;
        const bool picture = room >= 170;
        const double height = (picture ? 76 : 0) + 34 + (hint.empty() ? 0 : 44) + (click ? 60 : 0);
        double y = top + std::max(0., (room - height) / 2.4);
        if (picture) {
            icon({x, y + 32}, symbol, 56, muted());
            y += 76;
        }
        label({x - half, y, x + half, y + 32}, text, 21, ink, true);
        y += 34;
        if (!hint.empty()) {
            label({x - half, y, x + half, y + 42}, hint, 16, muted());
            y += 48;
        }
        if (click) button({x - 150, y, x + 150, y + 48}, action, std::move(click), accent);
    }

    void drawResults() {
        const bool cramped = keys && h < 560;
        drawHeader();
        if (!cramped) drawReach();
        if (keys) drawKeys();
        firstRow = -1;
        const bool question = category || trimmed(field.text).size() >= 2;
        if (!question) {
            if (!cramped) nothing("chart-search", tr("Search all charts"), tr("Type at least two letters."));
            return;
        }
        if (failure) {
            if (failure->code == api::ErrorCode::unavailable) {
                nothing("chart", tr("No detailed nautical charts installed."), {}, tr("Find available chart packs"), [this] {
                    packs = true;
                    close();
                });
            } else {
                nothing("warning-google", tr("Search failed"), failure->message, tr("Retry"), [this] { again(); });
            }
            return;
        }
        const auto since = Clock::now() - asked;
        const bool slow = !answered && since > std::chrono::milliseconds(300);
        if (slow && found.objects.empty()) {
            const Point c{(left + right) / 2, (top + bottom) / 2 - 20};
            const double turn = std::fmod(std::chrono::duration<double>(since).count() * 260, 360.);
            if (bottom - top > 150) ring(c, 30, {}, accent, turn);
            label({left, c.y + 40, right, c.y + 72}, tr("Searching…"), 18, muted());
            return;
        }
        if (found.objects.empty()) {
            if (!answered) return;
            if (reach) {
                nothing("search", tr("Nothing found"), tr("Try a larger distance."), tr("Any distance"), [this] {
                    reach = 0;
                    again();
                });
            } else if (!field.text.empty()) {
                nothing("search", tr("Nothing found"), tr("Check the spelling or type fewer letters."));
            } else {
                nothing("search", tr("Nothing found"), tr("The charts on this device do not show any."),
                        tr("Find available chart packs"), [this] {
                            packs = true;
                            close();
                        });
            }
            return;
        }
        if (found.incomplete && !keys) banner(tr("Some charts could not be loaded"));
        firstRow = int(controls.size());
        const Bounds body{left, top, right, bottom};
        const int columns = wide(body) >= 860 ? 2 : 1;
        grid(body, int(found.objects.size()), columns, shallow() || keys ? 52 : 60, 72, [&](Bounds b, int i) { row(b, std::size_t(i)); });
        // The arrows of the list come first in the order of controls.
        if (pages > 1) firstRow = std::min(int(controls.size()) - 1, firstRow + (page > 0) + (page + 1 < pages));
    }

    void row(Bounds b, std::size_t i) {
        const auto& object = found.objects[i];
        panel(b);
        const double side = std::clamp(tall(b) - 16, 36., 48.), column = narrow() ? 92 : 104;
        badge(mirrorIn(b, {b.west + 8, b.south, b.west + 8 + side, b.north}).center(), side, std::string(looks[i].icon),
              hue(looks[i].tint));
        auto text = mirrorIn(b, {b.west + side + 14, b.south, b.east - column, b.north});
        const auto name = title(i), more = subtitle(i);
        words(text, name, more, 17);
        distance(paint, mirrorIn(b, {b.east - column, b.south, b.east - 4, b.north}), object, false);
        press(b, [this, i] { mark(i); });
    }
    // One line each. A long name may take both if there is nothing else to say.
    void words(Bounds b, const std::string& name, const std::string& more, double size) {
        if (more.empty()) {
            label(b, name, size, ink, true, true);
            return;
        }
        const double y = b.center().y;
        const auto line = [&](Bounds area, std::string text, double letters, unsigned tint, bool bold) {
            const double room = wide(area) - 8;
            if (textWidth(text, letters, bold) > room) {
                const auto fitted = fitText(text, room, letters * 1.3, letters, letters * .88, bold);
                paint.add(OverlayAnnotation{{rtl ? area.east - 4 - textWidth(fitted.lines[0], fitted.size, bold) : area.west + 4, area.center().y},
                                            fitted.lines[0], true, room + 8,
                                            bold ? OverlayAnnotation::Style::bold : OverlayAnnotation::Style::plain},
                          {tint, 0, 1, fitted.size}, 6);
            } else label(area, text, letters, tint, bold, true);
        };
        line({b.west, y - 23, b.east, y + 1}, name, size, ink, true);
        line({b.west, y + 1, b.east, y + 23}, more, 14, muted(), false);
    }

    // --- The object on the chart ---

    void mark(std::size_t i) {
        chosen = i;
        close();
        const auto& object = found.objects[i];
        const auto position = geo(object.position);
        auto next = frame.view;
        next.center = toProjected(position);
        const double now = displayedScale(next), charted = std::clamp(object.scale ? double(object.scale) : 20000., 4000., 80000.);
        // Stay at a scale that already shows the object well.
        if (now > charted * 1.6 || now < charted / 8) next.metersPerPixel *= charted / now;
        if (!isPoint(object) && frame.size.x > 0) {
            const auto& b = *object.feature.bounds;
            const auto low = toProjected({b.west, b.south}), high = toProjected({b.east, b.north});
            const double fit = std::max(std::abs(high.x - low.x) / (frame.size.x * .7), (high.y - low.y) / (frame.size.y * .5));
            // Seas and countries are larger than any window needs to show.
            if (fit < 2000) next.metersPerPixel = std::max(next.metersPerPixel, fit);
        }
        target = Target{position, next.metersPerPixel};
    }
    void step(int by) {
        const auto count = int(found.objects.size());
        const int next = int(*chosen) + by;
        if (next >= 0 && next < count) mark(std::size_t(next));
    }
    void list() {
        chosen.reset();
        if (!visible) SDL_StartTextInput();
        visible = dirty = true;
        view = Page::results;
        typing = keys = false;
        focus = -1;
    }

    [[nodiscard]] double cardHeight() const { return frame.size.x < 560 ? 116 : 68; }

    void drawCard(chart_api::chart::ScreenCanvas& canvas) {
        cardControls.clear();
        card_ = {};
        if (!chosen || visible || !frame.allow || *chosen >= found.objects.size()) {
            if (!cardBlock.empty()) canvas.applyUiBatch(cardBlock.clear());
            return;
        }
        const auto& object = found.objects[*chosen];
        // The card is laid out with the same tools as the page.
        const auto kept = std::exchange(controls, {});
        auto pagePaint = std::exchange(paint, cardBlock.painter());
        const auto size = frame.size;
        w = size.x;
        h = size.y;
        const auto spot = ChartCoordinates(frame.view, size, size).screenAtGeo(geo(object.position));
        if (spot.x > -40 && spot.x < size.x + 40 && spot.y > -40 && spot.y < frame.bottom + 40) pin(spot);

        const double width = std::min(size.x - 12, 720.), height = cardHeight();
        const Bounds b{(size.x - width) / 2, frame.bottom - height - 6, (size.x + width) / 2, frame.bottom - 6};
        card_ = b;
        paint.box(b, {edge(), widgets::withAlpha(bg, 246), 1}, 20, 14);
        const bool low = height > 100;
        const double line = low ? 60 : height, side = 40, column = 98;
        const double tools = low ? 0 : 4 * 52 + 4;
        const Bounds facts{b.west, b.south, b.east - tools, b.south + line};
        const auto place = [&](Bounds part) { return mirrorIn(b, part); };
        badge(place({b.west + 10, facts.south, b.west + 10 + side, facts.north}).center(), side,
              std::string(looks[*chosen].icon), hue(looks[*chosen].tint));
        words(place({b.west + side + 14, facts.south, facts.east - column, facts.north}), title(*chosen), subtitle(*chosen), 17);
        distance(paint, place({facts.east - column, facts.south, facts.east - 4, facts.north}), object, true);
        press(place(facts), [this] { mark(*chosen); }); // Back to it after a look around.

        const double count = 4, y = low ? b.south + line : b.south + (height - 48) / 2;
        const double from = low ? b.west + 8 : b.east - tools, pitch = low ? (width - 10) / count : 52;
        const struct {
            const char* icon;
            Click click;
        } actions[]{
            {"menu-iec", [this] { list(); }},
            {rtl ? "chevron-right-google" : "chevron-left-google", *chosen > 0 ? Click([this] { step(-1); }) : Click{}},
            {rtl ? "chevron-left-google" : "chevron-right-google",
             *chosen + 1 < found.objects.size() ? Click([this] { step(1); }) : Click{}},
            {"close-google", [this] { chosen.reset(); }},
        };
        for (int i = 0; i < 4; ++i) {
            const auto cell = place({from + i * pitch, y, from + (i + 1) * pitch - 6, y + 48});
            paint.box(cell, {edge(), card, 1}, 1, 10);
            icon(cell.center(), actions[i].icon, 24, actions[i].click ? ink : edge());
            press(cell, actions[i].click);
        }
        if (pressed && pressed->area.valid() && contains(pressed->area, pressed->at))
            paint.box(pressed->area, {accent, widgets::withAlpha(ink, 46), 2}, 9, 10);
        cardControls = std::exchange(controls, kept);
        auto batch = cardBlock.replace(std::exchange(paint, std::move(pagePaint)));
        // Above the chart and its lights, below every menu.
        for (auto& item : batch.upsert) item.policy.zOrder += item.policy.zOrder >= 20 ? 100 : 121;
        if (!canvas.applyUiBatch(std::move(batch)).rejected.empty()) {
            canvas.applyUiBatch(cardBlock.clear());
            chosen.reset();
            card_ = {};
        }
    }
    // The tip is on the object. The ring keeps the symbol of the chart in sight.
    void pin(Point at) {
        const auto ringAt = [&](double radius, unsigned tint, double width, int z) {
            paint.add(OverlayScreenPath{widgets::circle(at, radius, 40), true}, {tint, 0, width}, z);
        };
        ringAt(22, bg, 7, -40);
        ringAt(22, coral, 3.5, -39);
        icon({at.x, at.y - 42}, "location-generic", 44, bg);
        icon({at.x, at.y - 43}, "location-generic", 38, coral);
    }

    // --- Input ---

    [[nodiscard]] Bounds hit(const std::vector<widgets::Control>& list, Point p) const {
        const auto found = std::ranges::find_if(list, [&](const auto& control) { return contains(control.area, p); });
        return found == list.end() ? Bounds{} : found->area;
    }
    void activateCard(Point p) {
        for (const auto& control : cardControls) {
            if (!contains(control.area, p)) continue;
            const auto call = control.click;
            call();
            return;
        }
    }
    // Returns whether the event belongs to this press.
    bool pointer(const widgets::PointerEvent& event, bool page) {
        using Step = widgets::PointerOwner::Step;
        using Phase = widgets::PointerEvent::Phase;
        const auto& list = page ? controls : cardControls;
        if (pressed) {
            const auto next = pressed->owner.follow(event);
            if (next == Step::other) return true;
            pressed->at = event.position;
            if (next == Step::move) return true;
            const auto press = *std::exchange(pressed, std::nullopt);
            if (next == Step::up) {
                const double dx = event.position.x - press.start.x, dy = event.position.y - press.start.y;
                if (page && pages > 1 && std::abs(dy) > 40 && std::abs(dy) > std::abs(dx)) turn(dy < 0 ? 1 : -1);
                else if (press.area.valid() && contains(press.area, event.position) && press.area == hit(list, event.position)) {
                    if (page) activate(event.position);
                    else activateCard(event.position);
                }
                return true;
            }
        }
        const bool here = page || (card_.valid() && contains(card_, event.position));
        if (event.phase != Phase::down) return here;
        if (!here) return false;
        pressed = Press{widgets::PointerOwner(event), event.position, event.position,
                        event.primary() ? hit(list, event.position) : Bounds{}};
        focus = -1;
        return true;
    }
    void key(const SDL_Keysym& key) {
        const int count = int(controls.size());
        switch (key.sym) {
        case SDLK_ESCAPE: back(); break;
        case SDLK_BACKSPACE:
            if (!field.text.empty()) {
                field.erase();
                edited();
            } else if (view == Page::results && !typing) home();
            break;
        case SDLK_RIGHT:
        case SDLK_PAGEDOWN: turn(rtl && key.sym == SDLK_RIGHT ? -1 : 1); break;
        case SDLK_LEFT:
        case SDLK_PAGEUP: turn(rtl && key.sym == SDLK_LEFT ? 1 : -1); break;
        case SDLK_TAB:
        case SDLK_DOWN:
            if (count) focus = focus < 0 && view == Page::results && firstRow >= 0 && firstRow < count && !keys ? firstRow : (focus + 1) % count;
            break;
        case SDLK_UP:
            if (count) focus = (std::max(focus, 0) + count - 1) % count;
            break;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
            if (focus >= 0 && focus < count) activate(controls[std::size_t(focus)].area.center());
            else if (keys) keys = false;
            else if (view == Page::results && answered && !found.objects.empty()) mark(std::size_t(page * std::max(1, perPage())));
            break;
        default: break;
        }
    }
    [[nodiscard]] int perPage() const {
        const int total = int(found.objects.size());
        return pages > 1 ? (total + pages - 1) / pages : total;
    }

    bool handle(const SDL_Event& event) {
        if (event.type == SDL_WINDOWEVENT) {
            if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST || event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                pressed.reset();
                dirty = true;
            }
            return false;
        }
        if (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_f && (event.key.keysym.mod & KMOD_CTRL) &&
            !(event.key.keysym.mod & (KMOD_SHIFT | KMOD_ALT | KMOD_GUI))) {
            if (event.key.repeat) return true;
            if (visible) close();
            else show();
            return true;
        }
        const auto input = widgets::pointerEvent(event, frame.size);
        if (!visible) {
            if (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_ESCAPE && card_.valid()) {
                chosen.reset();
                return true;
            }
            return input && (card_.valid() || pressed) && pointer(*input, false);
        }
        dirty = true;
        switch (event.type) {
        case SDL_TEXTINPUT:
            field.insert(event.text.text);
            // Someone at a keyboard has no use for keys on the screen.
            keys = false;
            edited();
            return true;
        case SDL_KEYDOWN:
            pressed.reset();
            key(event.key.keysym);
            return true;
        case SDL_KEYUP: return true;
        case SDL_MOUSEWHEEL:
            if (event.wheel.y) turn((event.wheel.y > 0) != (event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) ? -1 : 1);
            return true;
        default: break;
        }
        if (input) (void)pointer(*input, true);
        // A finger also comes as a mouse. Neither may reach the chart.
        return widgets::isPointerEvent(event);
    }

    void theme(ChartPalette palette) {
        static_cast<widgets::SetupColors&>(*this) = setup::panelTheme(palette);
        rtl = ui::language() == "ar" || ui::language() == "fa";
    }
    void drawPage(chart_api::chart::ScreenCanvas& canvas) {
        if (!visible) {
            if (!block.empty()) canvas.applyUiBatch(block.clear());
            return;
        }
        if (!std::exchange(dirty, false)) return;
        start(frame.size);
        if (view == Page::home) drawHome();
        else drawResults();
        if (focus >= 0 && focus < int(controls.size())) paint.box(controls[std::size_t(focus)].area, {ink, 0, 3}, 9, 10);
        if (pressed && pressed->area.valid() && contains(pressed->area, pressed->at))
            paint.box(pressed->area, {accent, widgets::withAlpha(ink, 46), 2}, 9, 10);
        auto batch = block.replace(std::move(paint));
        for (auto& item : batch.upsert) item.policy.zOrder += 250;
        // Never leave the user behind a page that is only half there.
        if (!canvas.applyUiBatch(std::move(batch)).rejected.empty()) {
            canvas.applyUiBatch(block.clear());
            close();
        }
    }
};

ObjectSearch::ObjectSearch() : panel_(std::make_unique<Panel>()) {}
ObjectSearch::~ObjectSearch() = default;
void ObjectSearch::connect(Find find) { panel_->worker.connect(std::move(find)); }
bool ObjectSearch::open() const { return panel_->visible; }
double ObjectSearch::height() const {
    const auto& p = *panel_;
    return p.chosen && !p.visible && p.frame.allow ? p.cardHeight() + 8 : 0;
}
void ObjectSearch::show() { panel_->show(); }
void ObjectSearch::hide() { panel_->close(); }
void ObjectSearch::clear() {
    panel_->close();
    panel_->chosen.reset();
}
bool ObjectSearch::waiting() const { return panel_->worker.waiting(); }
bool ObjectSearch::tick() { return panel_->tick(); }
bool ObjectSearch::handle(const SDL_Event& event, Point size) {
    panel_->frame.size = size;
    return panel_->handle(event);
}
void ObjectSearch::layout(const Frame& frame) {
    auto& p = *panel_;
    if (frame.size != p.frame.size || frame.palette != p.frame.palette || frame.feet != p.frame.feet) p.dirty = true;
    p.frame = frame;
    p.theme(frame.palette);
}
void ObjectSearch::draw(chart_api::chart::ScreenCanvas& canvas) {
    panel_->drawPage(canvas);
    panel_->drawCard(canvas);
}
std::optional<ObjectSearch::Target> ObjectSearch::takeTarget() { return std::exchange(panel_->target, std::nullopt); }
bool ObjectSearch::takePackRequest() { return std::exchange(panel_->packs, false); }

} // namespace chart::app
