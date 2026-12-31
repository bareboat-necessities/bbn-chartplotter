/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "object_search.hpp"
#include "categories.hpp"
#include <chart_api/chart/tools/measure_tool.hpp>
#include <chart_api/chart/tools/route_gesture.hpp>
#include <chart_api/chart/tools/pack_controls.hpp>
#include <chart_api/chart/widgets/key_pad.hpp>
#include <chart_api/chart/widgets/pointer.hpp>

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

constexpr std::size_t listed = 120;
constexpr double metresPerNm = 1852;
constexpr std::chrono::milliseconds patience{300}; // Before a search shows that it takes a while.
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
    bool docked{};       // The answer is on the chart.
    bool expanded{true}; // With its list, not only the card of the chosen object.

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
    bool toChart{};  // Where the answer goes.
    std::optional<api::Error> failure;
    Clock::time_point asked{};
    int firstRow{-1};
    std::size_t firstShown{}; // The first object on the page.

    // The objects on the chart, and the one that stands out.
    struct Marker {
        std::size_t object{};
        Point at;
        bool small{};
    };
    std::vector<Marker> markers;
    std::optional<std::size_t> chosen;
    bool reveal{}; // Turn the list to it.
    std::optional<Target> target;
    route::Tap tap;
    widgets::OverlayBlock markerBlock{(1ULL << 47) + 5000};
    Bounds area{}; // Of the page, the list or the card, which takes every touch there.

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
        docked = false;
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
        toChart = false;
        found = {};
        looks.clear();
        markers.clear();
        failure.reset();
        answered = false;
        firstShown = 0;
    }
    void leavePage() {
        if (std::exchange(visible, false)) SDL_StopTextInput();
        typing = keys = false;
        focus = -1;
        pressed.reset();
        dirty = true;
    }
    void close() {
        leavePage();
        worker.cancel();
    }
    void clear() {
        close();
        docked = false;
        home();
    }
    void back() {
        if (keys) keys = false;
        else if (view == Page::results && chosen) dock();
        else if (view == Page::results) home();
        else close();
    }
    void choose(const search::Category& wanted) {
        home();
        category = &wanted;
        view = Page::results;
        ask();
        toChart = true;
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
        if (category) request.kinds = api::objectKinds(category->category);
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
            // Nothing on the screen belongs to the new answer yet.
            controls.clear();
            markers.clear();
            focus = firstRow = -1;
            firstShown = 0;
            looks.clear();
            for (const auto& object : found.objects) looks.push_back(search::look(object));
            page = 0;
            chosen.reset();
            // The rows under the finger have changed.
            pressed.reset();
            dirty = true;
            const bool wanted = std::exchange(toChart, false) || docked;
            if (wanted && !found.objects.empty()) {
                dock();
                chosen = 0;
                target = nearest();
            } else if (docked && !showsList()) {
                // Only the page has room to say what is wrong.
                docked = false;
                show(Page::results);
            }
        } else if ((visible || docked) && worker.waiting()) dirty = true; // The sign of life moves.
        return dirty && (visible || docked);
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
        const auto add = [&, name = title(i)](const std::string& part) {
            if (!part.empty() && part != name) text += (text.empty() ? "" : "  ·  ") + part;
        };
        add(object.otherName);
        // The title of the list already tells the usual type.
        if (!object.feature.name.empty() && !(docked && category && looks[i].icon == category->icon)) add(looks[i].type);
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
            panel(b, category == &entry);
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
            back();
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

    // How far away an object may be. The first button turns the way of counting
    // around, which the home page explains.
    void drawReach(double height = 44) {
        const double side = boat ? 46 : 0;
        const Bounds line{left, top, right, top + height};
        if (boat) {
            iconButton(mirror({left, top, left + side, top + height}), fromBoat ? "ship" : "center-iec", accent, [this] {
                fromBoat = !fromBoat;
                again();
            }, true);
        }
        segments(mirror({left + (side ? side + 8 : 0), line.south, right, line.north}), reaches.size(), [&](Bounds b, std::size_t i) {
            const bool on = reach == i;
            paint.box(b, {on ? accent : edge(), on ? blend(card, accent, 18) : card, on ? 2. : 1.}, 1, height / 2);
            const auto text = i ? ui::isolate(std::format("{} NM", reaches[i])) : tr(wide(b) < 110 ? "All" : "Any distance");
            label(b, text, 15, on ? accent : ink, on);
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

    // Says why there is no list. Returns whether there is one.
    bool problem() {
        const auto charts = [this] {
            packs = true;
            clear();
        };
        if (failure) {
            if (failure->code == api::ErrorCode::unavailable) {
                nothing("chart", tr("No detailed nautical charts installed."), {}, tr("Find available chart packs"), charts);
            } else {
                nothing("warning-google", tr("Search failed"), failure->message, tr("Retry"), [this] { again(); });
            }
            return false;
        }
        const auto since = Clock::now() - asked;
        if (!answered && found.objects.empty()) {
            if (since < patience) return false;
            const Point c{(left + right) / 2, (top + bottom) / 2 - 20};
            const double turn = std::fmod(std::chrono::duration<double>(since).count() * 260, 360.);
            if (bottom - top > 150) ring(c, 30, {}, accent, turn);
            label({left, c.y + 40, right, c.y + 72}, tr("Searching…"), 18, muted());
            return false;
        }
        // What is missing may be in the charts that did not open.
        if (found.incomplete && !keys) banner(tr("Some charts could not be loaded"));
        if (found.objects.empty()) {
            if (reach) {
                nothing("search", tr("Nothing found"), tr("Try a larger distance."), tr("Any distance"), [this] {
                    reach = 0;
                    again();
                });
            } else if (!field.text.empty()) {
                nothing("search", tr("Nothing found"), tr("Check the spelling or type fewer letters."));
            } else if (found.incomplete) {
                nothing("search", tr("Nothing found"), {}, tr("Retry"), [this] { again(); });
            } else {
                nothing("search", tr("Nothing found"), tr("The charts on this device do not show any."),
                        tr("Find available chart packs"), charts);
            }
            return false;
        }
        return true;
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
        if (!problem()) return;
        firstRow = int(controls.size());
        const Bounds body{left, top, right, bottom};
        const int columns = wide(body) >= 860 ? 2 : 1;
        firstShown = found.objects.size();
        grid(body, int(found.objects.size()), columns, shallow() || keys ? 52 : 60, 72, [&](Bounds b, int i) {
            firstShown = std::min(firstShown, std::size_t(i));
            row(b, std::size_t(i));
        });
        // The arrows of the list come first in the order of controls.
        if (pages > 1) firstRow = std::min(int(controls.size()) - 1, firstRow + (page > 0) + (page + 1 < pages));
    }

    void row(Bounds b, std::size_t i) {
        const auto& object = found.objects[i];
        panel(b, chosen == i, coral);
        // A slim list needs the room for the names. Its title has the icon already.
        const bool plain = docked && w < 330 && category && looks[i].icon == category->icon;
        const double side = plain ? -6 : std::clamp(tall(b) - 16, 36., 48.), column = narrow() ? 92 : 104;
        if (!plain) badge(mirrorIn(b, {b.west + 8, b.south, b.west + 8 + side, b.north}).center(), side, std::string(looks[i].icon),
              hue(looks[i].tint));
        auto text = mirrorIn(b, {b.west + side + 14, b.south, b.east - column, b.north});
        const auto name = title(i), more = subtitle(i);
        words(text, name, more, 17);
        distance(paint, mirrorIn(b, {b.east - column, b.south, b.east - 4, b.north}), object, false);
        press(b, [this, i] {
            const bool again = docked && chosen == i;
            if (docked && !again) select(i);
            else goTo(i);
        });
    }
    // One line each. A long name takes two, and makes room for the rest where it can.
    void words(Bounds b, const std::string& name, const std::string& more, double size) {
        if (more.empty()) {
            label(b, name, size, ink, true, true);
            return;
        }
        const double y = b.center().y;
        if (tall(b) >= 54 && textWidth(name, size, true) > wide(b) - 8) {
            label({b.west, y - 27, b.east, y + 11}, name, size - 2, ink, true, true);
            label({b.west, y + 9, b.east, y + 27}, more, 13, muted(), false, true);
            return;
        }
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

    // --- The answer on the chart ---

    // Wide windows have the list at the side. Others show it on the lower half.
    [[nodiscard]] bool beside() const { return frame.size.x >= 700; }
    [[nodiscard]] bool listFits() const { return frame.list && frame.bottom >= (beside() ? 260 : 440); }
    [[nodiscard]] bool showsList() const { return docked && expanded && listFits(); }
    [[nodiscard]] Bounds listArea() const {
        const double end = frame.bottom - 6;
        if (beside()) return {12, 12, 12 + std::clamp(frame.size.x * .32, 316., 410.), end};
        return {6, end - std::clamp(end * .5, 220., 400.), frame.size.x - 6, end};
    }
    [[nodiscard]] double cardHeight() const { return frame.size.x < 560 ? 116 : 68; }

    // What the list or the card leaves of the chart.
    [[nodiscard]] Bounds room() const {
        auto b = frame.free;
        const auto list = listArea();
        if (showsList() && beside()) b.west = std::max(b.west, list.east + 8);
        else b.north = std::min(b.north, showsList() ? list.south - 8 : frame.bottom - cardHeight() - 12);
        // The pin stands above its place.
        const Bounds inner{b.west + 28, b.south + 66, b.east - 28, b.north - 28};
        if (wide(inner) >= 40 && tall(inner) >= 30) return inner;
        const auto c = b.valid() ? b.center() : Point{frame.size.x / 2, frame.size.y / 2};
        return {c.x - 40, c.y - 30, c.x + 40, c.y + 30};
    }
    // Shows all the places in that room, no closer than the finest resolution.
    [[nodiscard]] Target aim(const std::vector<GeoPoint>& places, double finest) const {
        auto flat = frame.view;
        flat.tilt = 0;
        flat.center = toProjected(places.front());
        const ChartCoordinates at(flat, frame.size, frame.size);
        Bounds box{1e300, 1e300, -1e300, -1e300};
        for (const auto& place : places) {
            const auto p = at.screenAtGeo(place);
            box = {std::min(box.west, p.x), std::min(box.south, p.y), std::max(box.east, p.x), std::max(box.north, p.y)};
        }
        const auto free = room();
        const double span = std::max(wide(box) / wide(free), tall(box) / tall(free));
        const double wanted = std::max(finest, flat.metersPerPixel * span), change = wanted / flat.metersPerPixel;
        const auto c = at.projectedAtScreen({box.center().x - (free.center().x - frame.size.x / 2) * change,
                                             box.center().y - (free.center().y - frame.size.y / 2) * change});
        auto position = toGeographic(c);
        position.longitude = std::remainder(position.longitude, 360.);
        return {position, wanted};
    }
    // The origin with the closest objects, but without those that are far behind the rest.
    [[nodiscard]] Target nearest() const {
        constexpr double near = 50 * metresPerNm, least = 2 * metresPerNm;
        std::vector<GeoPoint> places;
        const auto& list = found.objects;
        for (std::size_t i = 0; i < std::min<std::size_t>(list.size(), 12); ++i) {
            if (i >= 3 && list[i].distanceMeters > 2 * std::max(least, list[i - 1].distanceMeters)) break;
            places.push_back(geo(list[i].position));
        }
        if (list.front().distanceMeters < near) places.push_back(origin());
        return aim(places, frame.view.metersPerPixel * 10000 / displayedScale(frame.view));
    }

    void dock() {
        leavePage();
        docked = reveal = true;
        view = Page::results;
    }
    void highlight(std::size_t i) {
        if (i >= found.objects.size()) return;
        chosen = i;
        reveal = dirty = true;
    }
    // Moves the chart only if the object is out of sight.
    void select(std::size_t i) {
        if (i >= found.objects.size()) return;
        highlight(i);
        const auto position = geo(found.objects[i].position);
        if (!contains(room(), ChartCoordinates(frame.view, frame.size, frame.size).screenAtGeo(position)))
            target = aim({position}, frame.view.metersPerPixel);
    }
    // Shows the object up close.
    void goTo(std::size_t i) {
        if (i >= found.objects.size()) return;
        dock();
        chosen = i;
        const auto& object = found.objects[i];
        const auto position = geo(object.position);
        auto next = frame.view;
        next.center = toProjected(position);
        const double now = displayedScale(next), charted = std::clamp(object.scale ? double(object.scale) : 20000., 4000., 80000.);
        // Stay at a scale that already shows the object well.
        double finest = next.metersPerPixel;
        if (now > charted * 1.6 || now < charted / 8) finest *= charted / now;
        target = aim({position}, finest);
        if (isPoint(object)) return;
        const auto& b = *object.feature.bounds;
        const auto whole = aim({position, {b.west, b.south}, {b.west, b.north}, {b.east, b.south}, {b.east, b.north}}, finest);
        // Seas and countries are larger than any window needs to show.
        if (whole.metersPerPixel < 2000) target = whole;
    }
    void step(int by) {
        const int next = int(*chosen) + by;
        if (next >= 0 && next < int(found.objects.size())) select(std::size_t(next));
    }
    void showList() {
        if (listFits()) {
            expanded = true;
            // The list must not cover the chosen object.
            select(*chosen);
            return;
        }
        docked = false;
        show(Page::results);
    }
    void show(Page wanted) {
        if (!visible) SDL_StartTextInput();
        visible = dirty = true;
        view = wanted;
        focus = -1;
    }

    void drawList() {
        const auto b = area = listArea();
        w = wide(b);
        h = tall(b);
        paint.box(b, {edge(), widgets::withAlpha(bg, 246), 1}, 0, 14);
        left = b.west + 8;
        right = b.east - 8;
        top = b.south + 8;
        bottom = b.north - 8;

        constexpr double side = 44;
        const double y = top;
        iconButton(mirror({left, y, left + side, y + side}), rtl ? "arrow-right-google" : "arrow-left-google", ink, [this] {
            home();
            docked = false;
            show(Page::home);
        });
        const double tools = right - 2 * side - 6;
        const auto name = category ? tr(category->title) : field.text;
        label(mirror({left + side + 4, y, tools - 4, y + side}), name, 18, ink, true, true);
        const auto fold = mirror({tools, y, tools + side, y + side});
        iconButton(fold, "", ink, [this] {
            expanded = false;
            dirty = true;
        });
        // Points to where the list goes.
        const auto c = fold.center();
        if (beside()) stroke({{c.x + 4, c.y - 8}, {c.x - 4, c.y}, {c.x + 4, c.y + 8}}, ink, 2.6);
        else stroke({{c.x - 8, c.y - 4}, {c.x, c.y + 4}, {c.x + 8, c.y - 4}}, ink, 2.6);
        iconButton(mirror({right - side, y, right, y + side}), "close-google", ink, [this] { clear(); });
        top += side + 8;
        if (tall(b) >= 300) drawReach(38);
        if (!problem()) return;

        const Bounds body{left, top, right, bottom};
        constexpr double least = 56;
        if (std::exchange(reveal, false) && chosen) page = int(*chosen) / std::max(1, int((tall(body) + 8) / (least + 8)));
        grid(body, int(found.objects.size()), 1, least, 68, [&](Bounds part, int i) { row(part, std::size_t(i)); });
    }

    void drawCard() {
        const auto& object = found.objects[*chosen];
        const auto size = frame.size;
        const double width = std::min(size.x - 12, 720.), height = cardHeight();
        const Bounds b{(size.x - width) / 2, frame.bottom - height - 6, (size.x + width) / 2, frame.bottom - 6};
        area = b;
        paint.box(b, {edge(), widgets::withAlpha(bg, 246), 1}, 0, 14);
        const bool low = height > 100;
        const double line = low ? 60 : height, side = 40, column = 98;
        const double tools = low ? 0 : 4 * 52 + 4;
        const Bounds facts{b.west, b.south, b.east - tools, b.south + line};
        const auto place = [&](Bounds part) { return mirrorIn(b, part); };
        badge(place({b.west + 10, facts.south, b.west + 10 + side, facts.north}).center(), side,
              std::string(looks[*chosen].icon), hue(looks[*chosen].tint));
        words(place({b.west + side + 14, facts.south, facts.east - column, facts.north}), title(*chosen), subtitle(*chosen), 17);
        distance(paint, place({facts.east - column, facts.south, facts.east - 4, facts.north}), object, true);
        press(place(facts), [this] { goTo(*chosen); });

        const double count = 4, y = low ? b.south + line : b.south + (height - 48) / 2;
        const double from = low ? b.west + 8 : b.east - tools, pitch = low ? (width - 10) / count : 52;
        const struct {
            const char* icon;
            Click click;
        } actions[]{
            {"menu-iec", [this] { showList(); }},
            {rtl ? "chevron-right-google" : "chevron-left-google", *chosen > 0 ? Click([this] { step(-1); }) : Click{}},
            {rtl ? "chevron-left-google" : "chevron-right-google",
             *chosen + 1 < found.objects.size() ? Click([this] { step(1); }) : Click{}},
            {"close-google", [this] { clear(); }},
        };
        for (int i = 0; i < 4; ++i) {
            const auto cell = place({from + i * pitch, y, from + (i + 1) * pitch - 6, y + 48});
            paint.box(cell, {edge(), card, 1}, 1, 10);
            icon(cell.center(), actions[i].icon, 24, actions[i].click ? ink : edge());
            press(cell, actions[i].click);
        }
    }

    // Every object that was found. Where they crowd, the closer ones keep their
    // picture and the others shrink to dots.
    void drawMarkers(chart_api::chart::ScreenCanvas& canvas) {
        markers.clear();
        if (!docked || visible || !frame.allow) {
            if (!markerBlock.empty()) canvas.applyUiBatch(markerBlock.clear());
            return;
        }
        auto kept = std::exchange(paint, markerBlock.painter());
        const auto size = frame.size;
        const ChartCoordinates chart(frame.view, size, size);
        const auto list = showsList() ? listArea() : Bounds{};
        const auto put = [&](std::size_t i) {
            const auto p = chart.screenAtGeo(geo(found.objects[i].position));
            if (!(p.x > -20 && p.x < size.x + 20 && p.y > -20 && p.y < size.y + 20) || (list.valid() && contains(list, p))) return;
            bool small = false;
            for (const auto& other : markers) {
                const double apart = std::hypot(p.x - other.at.x, p.y - other.at.y);
                if (apart < (other.small ? 11 : 18)) return;
                small |= !other.small && apart < 34;
            }
            markers.push_back({i, p, small});
            const auto tint = hue(looks[i].tint);
            if (chosen == i) pin(p);
            else if (small) paint.box({p.x - 6, p.y - 6, p.x + 6, p.y + 6}, {bg, tint, 1.5}, 0, 6);
            else {
                paint.box({p.x - 16, p.y - 16, p.x + 16, p.y + 16}, {tint, widgets::withAlpha(bg, 240), 2}, 1, 16);
                icon(p, std::string(looks[i].icon), 21, tint);
            }
        };
        if (chosen) put(*chosen);
        for (std::size_t i = 0; i < found.objects.size(); ++i)
            if (chosen != i) put(i);
        // Where the distances count from, unless that is the boat.
        if (!fromBoat && center) {
            const auto p = chart.screenAtGeo(*center);
            if (p.x > 0 && p.x < size.x && p.y > 0 && p.y < size.y) {
                paint.box({p.x - 11, p.y - 11, p.x + 11, p.y + 11}, {0, widgets::withAlpha(bg, 200), 0}, -2, 11);
                paint.add(OverlayAnnotation{p, "center-iec", false, 0, OverlayAnnotation::Style::openBridge}, {accent, 0, 1, 20}, -1);
            }
        }
        auto batch = markerBlock.replace(std::exchange(paint, std::move(kept)));
        // Above the chart and its lights, below every button and panel.
        for (auto& item : batch.upsert) item.policy.zOrder += 60;
        if (!canvas.applyUiBatch(std::move(batch)).rejected.empty()) {
            canvas.applyUiBatch(markerBlock.clear());
            markers.clear();
        }
    }
    // The tip is on the object. The ring keeps the symbol of the chart in sight.
    void pin(Point at) {
        const auto ringAt = [&](double radius, unsigned tint, double width, int z) {
            paint.add(OverlayScreenPath{widgets::circle(at, radius, 40), true}, {tint, 0, width}, z);
        };
        ringAt(22, bg, 7, 7);
        ringAt(22, coral, 3.5, 8);
        const auto place = [&](Point p, double side, unsigned tint, int z) {
            paint.add(OverlayAnnotation{p, "location-generic", false, 0, OverlayAnnotation::Style::openBridge}, {tint, 0, 1, side}, z);
        };
        place({at.x, at.y - 42}, 44, bg, 9);
        place({at.x, at.y - 43}, 38, coral, 10);
    }
    [[nodiscard]] std::optional<std::size_t> markerAt(Point p) const {
        std::optional<std::size_t> found;
        double closest = 26;
        for (const auto& marker : markers) {
            const double apart = std::hypot(p.x - marker.at.x, p.y - marker.at.y) + (marker.small ? 4 : 0);
            if (apart < closest) std::tie(closest, found) = std::tuple{apart, marker.object};
        }
        // A tap on the chosen one is for the symbol of the chart below.
        return found == chosen ? std::nullopt : found;
    }

    // --- Input ---

    [[nodiscard]] Bounds hit(Point p) const {
        const auto found = std::ranges::find_if(controls, [&](const auto& control) { return contains(control.area, p); });
        return found == controls.end() ? Bounds{} : found->area;
    }
    // Returns whether the event belongs to the page, the list or the card.
    bool pointer(const widgets::PointerEvent& event) {
        using Step = widgets::PointerOwner::Step;
        using Phase = widgets::PointerEvent::Phase;
        dirty = true;
        if (pressed) {
            const auto next = pressed->owner.follow(event);
            if (next == Step::other) return true;
            pressed->at = event.position;
            if (next == Step::move) return true;
            const auto press = *std::exchange(pressed, std::nullopt);
            if (next == Step::up) {
                const double dx = event.position.x - press.start.x, dy = event.position.y - press.start.y;
                if (pages > 1 && std::abs(dy) > 40 && std::abs(dy) > std::abs(dx)) turn(dy < 0 ? 1 : -1);
                else if (press.area.valid() && contains(press.area, event.position) && press.area == hit(event.position))
                    activate(event.position);
                return true;
            }
        }
        const bool here = visible || (area.valid() && contains(area, event.position));
        if (event.phase != Phase::down) return here;
        if (!here) return false;
        pressed = Press{widgets::PointerOwner(event), event.position, event.position,
                        event.primary() ? hit(event.position) : Bounds{}};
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
            else if (view == Page::results && answered && !found.objects.empty()) goTo(firstShown);
            break;
        default: break;
        }
    }

    void wheel(const SDL_MouseWheelEvent& event) {
        dirty = true;
        if (event.y) turn((event.y > 0) != (event.direction == SDL_MOUSEWHEEL_FLIPPED) ? -1 : 1);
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
            if (!area.valid() && !pressed) return false;
            if (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_ESCAPE) {
                clear();
                return true;
            }
            if (event.type == SDL_MOUSEWHEEL && input && contains(area, input->position)) {
                wheel(event.wheel);
                return true;
            }
            return input && pointer(*input);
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
            wheel(event.wheel);
            return true;
        default: break;
        }
        if (input) (void)pointer(*input);
        // A finger also comes as a mouse. Neither may reach the chart.
        return widgets::isPointerEvent(event);
    }

    void theme(ChartPalette palette) {
        static_cast<widgets::SetupColors&>(*this) = setup::panelTheme(palette);
        rtl = ui::language() == "ar" || ui::language() == "fa";
    }
    void draw(chart_api::chart::ScreenCanvas& canvas) {
        drawMarkers(canvas);
        const bool list = showsList(), card = docked && !list && chosen && *chosen < found.objects.size();
        if (!visible && !(frame.allow && (list || card))) {
            if (!block.empty()) canvas.applyUiBatch(block.clear());
            controls.clear();
            area = {};
            // Draw it again as soon as it may show.
            dirty = docked;
            return;
        }
        // The distance on the card follows the boat.
        if (!std::exchange(dirty, false) && !(card && !visible)) return;
        start(frame.size);
        if (visible) {
            area = {0, 0, w, h};
            // Most answers are there at once, so the page need not change for them.
            if (view == Page::home || (toChart && Clock::now() - asked < patience)) drawHome();
            else drawResults();
        } else {
            paint = block.painter();
            if (list) drawList();
            else drawCard();
        }
        if (focus >= 0 && focus < int(controls.size())) paint.box(controls[std::size_t(focus)].area, {ink, 0, 3}, 9, 10);
        if (pressed && pressed->area.valid() && contains(pressed->area, pressed->at))
            paint.box(pressed->area, {accent, widgets::withAlpha(ink, 46), 2}, 9, 10);
        auto batch = block.replace(std::move(paint));
        for (auto& item : batch.upsert) item.policy.zOrder += visible ? 250 : 120;
        // Never leave the user behind a page that is only half there.
        if (!canvas.applyUiBatch(std::move(batch)).rejected.empty()) {
            canvas.applyUiBatch(block.clear());
            clear();
        }
    }
};

ObjectSearch::ObjectSearch() : panel_(std::make_unique<Panel>()) {}
ObjectSearch::~ObjectSearch() = default;
void ObjectSearch::connect(Find find) { panel_->worker.connect(std::move(find)); }
bool ObjectSearch::open() const { return panel_->visible; }
double ObjectSearch::height() const {
    const auto& p = *panel_;
    if (!p.docked || p.visible || !p.frame.allow) return 0;
    if (!p.showsList()) return p.chosen ? p.cardHeight() + 8 : 0;
    const auto list = p.listArea();
    return p.beside() ? 0 : list.north - list.south + 8;
}
Bounds ObjectSearch::panel() const {
    const auto& p = *panel_;
    return p.showsList() && !p.visible && p.frame.allow && p.beside() ? p.listArea() : Bounds{};
}
bool ObjectSearch::tap(const SDL_Event& event, Point size, bool busy) {
    auto& p = *panel_;
    if (p.markers.empty()) return false;
    const auto input = widgets::pointerEvent(event, size);
    if (!input || !p.tap.released(*input, busy)) return false;
    const auto marker = p.markerAt(input->position);
    // The chart holds still under the finger.
    if (marker) p.highlight(*marker);
    return marker.has_value();
}
bool ObjectSearch::covers(Point position) const { return panel_->markerAt(position).has_value(); }
void ObjectSearch::show() { panel_->show(); }
void ObjectSearch::clear() { panel_->clear(); }
bool ObjectSearch::waiting() const { return panel_->worker.waiting(); }
bool ObjectSearch::tick() { return panel_->tick(); }
bool ObjectSearch::handle(const SDL_Event& event, Point size) {
    panel_->frame.size = size;
    return panel_->handle(event);
}
void ObjectSearch::layout(const Frame& frame) {
    auto& p = *panel_;
    if (frame.size != p.frame.size || frame.palette != p.frame.palette || frame.feet != p.frame.feet ||
        frame.bottom != p.frame.bottom || frame.list != p.frame.list) p.dirty = true;
    p.frame = frame;
    p.theme(frame.palette);
}
void ObjectSearch::draw(chart_api::chart::ScreenCanvas& canvas) {
    panel_->draw(canvas);
}
std::optional<ObjectSearch::Target> ObjectSearch::takeTarget() { return std::exchange(panel_->target, std::nullopt); }
bool ObjectSearch::takePackRequest() { return std::exchange(panel_->packs, false); }

} // namespace chart::app
