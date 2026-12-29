/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

// Drives the search for objects with a finger, a mouse and keys, without a
// chart or a graphics device.
#include "../src/ui/search/object_search.hpp"

#include <SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace chart_api::chart;
namespace api = chart_api::chart;
using ObjectSearch = chart::app::ObjectSearch;

void require(bool condition, const std::string& reason) {
    if (!condition) throw std::runtime_error(reason);
}

// Keeps what is on the screen, as the engine would.
struct Canvas final : api::ScreenCanvas {
    std::map<OverlayId, DynamicOverlay> shown;
    OverlayBatchResult applyUiBatch(OverlayBatch batch) override {
        for (const auto id : batch.remove) shown.erase(id);
        for (auto& item : batch.upsert) shown.insert_or_assign(item.id, item);
        return {};
    }
    [[nodiscard]] std::vector<Point> all(std::string_view text) const {
        std::vector<Point> places;
        for (const auto& [id, item] : shown)
            if (const auto* label = std::get_if<OverlayAnnotation>(&item.geometry); label && label->text == text)
                places.push_back(label->position);
        return places;
    }
    [[nodiscard]] bool shows(std::string_view text) const { return !all(text).empty(); }
    [[nodiscard]] Point find(std::string_view text) const {
        const auto places = all(text);
        require(!places.empty(), "Missing \"" + std::string(text) + '"');
        return places.front();
    }
};

api::FoundObject object(std::string name, double longitude, double miles) {
    api::FoundObject found;
    found.feature.id = {};
    found.feature.name = std::move(name);
    found.feature.objectClass = "HarbourFacility";
    found.attributes = {{"categoryOfHarbourFacility", "5"}};
    found.position = {0, longitude};
    found.distanceMeters = miles * 1852;
    found.bearingTrue = 90;
    found.scale = 12000;
    return found;
}

// Someone with a screen of this size, and charts that give the same answer to everything.
struct Skipper {
    Point size;
    Canvas canvas;
    ObjectSearch::Frame frame{.size = size, .view = {{0, 0}, 20, 0, 0}, .palette = {}, .boat = {},
                              .free = {0, 0, size.x, size.y - 48}, .bottom = size.y - 48};
    std::mutex mutex;
    api::Result<api::FoundObjects> answer{api::FoundObjects{}};
    std::vector<api::ObjectRequest> asked;
    std::vector<ObjectSearch::Target> moves;
    ObjectSearch search; // Its worker uses the members above until it ends.

    explicit Skipper(Point window) : size(window) {
        search.connect([this](const api::ObjectRequest& request, std::stop_token) {
            const std::lock_guard lock(mutex);
            asked.push_back(request);
            return answer;
        });
        api::FoundObjects found;
        // On the equator, a minute of longitude is a mile.
        for (int i = 0; i < 4; ++i) found.objects.push_back(object("Marina " + std::to_string(i), (i + 1) / 60., i + 1));
        answer = found;
        draw();
    }
    void draw() {
        search.layout(frame);
        search.draw(canvas);
    }
    // Lets the charts answer, and moves the chart where the search wants it.
    void wait() {
        for (int i = 0; i < 2000 && search.waiting(); ++i) {
            (void)search.tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        require(!search.waiting(), "The search did not end");
        follow();
    }
    void follow() {
        if (const auto target = search.takeTarget()) {
            moves.push_back(*target);
            frame.view.center = toProjected({target->position.longitude, target->position.latitude});
            frame.view.metersPerPixel = target->metersPerPixel;
        }
        draw();
    }
    // Returns whether the search took it. Everything else belongs to the chart.
    bool send(const SDL_Event& event) {
        const bool taken = search.handle(event, size) || search.tap(event, size, false);
        follow();
        return taken;
    }
    bool finger(Uint32 type, Point p) {
        SDL_Event event{};
        event.type = type;
        event.tfinger.touchId = event.tfinger.fingerId = 1;
        event.tfinger.x = float(p.x / size.x);
        event.tfinger.y = float(p.y / size.y);
        return send(event);
    }
    bool tap(Point p) {
        const bool down = finger(SDL_FINGERDOWN, p), up = finger(SDL_FINGERUP, p);
        return down || up;
    }
    bool tap(std::string_view label) { return tap(canvas.find(label)); }
    void press(SDL_Keycode key, Uint16 with = 0) {
        SDL_Event event{};
        event.type = SDL_KEYDOWN;
        event.key.keysym.sym = key;
        event.key.keysym.mod = with;
        (void)send(event);
    }
    void type(std::string_view text) {
        SDL_Event event{};
        event.type = SDL_TEXTINPUT;
        std::copy(text.begin(), text.end(), event.text.text);
        (void)send(event);
    }
    void open() {
        draw();
        search.show();
        draw();
    }
    [[nodiscard]] Point onChart(int i) const {
        return ChartCoordinates(frame.view, size, size).screenAtGeo({(i + 1) / 60., 0});
    }
    // The pin stands above the chosen object, and is drawn twice for its outline.
    [[nodiscard]] bool pinned(int i) const {
        const auto place = onChart(i);
        return std::ranges::any_of(canvas.all("location-generic"),
            [&](Point p) { return std::abs(p.x - place.x) < 1 && p.y < place.y && p.y > place.y - 50; });
    }
    [[nodiscard]] bool marked(int i) const {
        const auto place = onChart(i);
        return pinned(i) || std::ranges::any_of(canvas.all("marina"),
            [&](Point p) { return std::hypot(p.x - place.x, p.y - place.y) < 1; });
    }
    // Where the chart is free for the finger.
    [[nodiscard]] bool visible(int i) const {
        const auto p = onChart(i);
        const auto list = search.panel();
        return p.x > (list.valid() ? list.east : 0) && p.x < size.x && p.y > 0 && p.y < frame.bottom - search.height();
    }
};

// One tap on a category gives both the chart with everything marked and a list.
void nearby(Point size) {
    Skipper user(size);
    require(!user.search.open() && user.canvas.shown.empty(), "The search shows up by itself");
    user.open();
    require(user.search.open(), "The page did not open");
    require(user.tap("Marinas"), "The chart got a tap on the page");
    user.wait();
    require(!user.search.open(), "The page still covers the chart");
    const auto question = user.asked.back();
    require(question.name.empty() && !question.kinds.empty() && !question.radiusMeters && question.near.latitude == 0, "Wrong question");
    require(user.moves.size() == 1, "The chart did not go to the answer");
    for (int i = 0; i < 4; ++i) {
        require(user.canvas.shows("Marina " + std::to_string(i)), "The list is not complete");
        require(user.marked(i) && user.visible(i), "An object is not on the free part of the chart");
    }
    require(user.pinned(0) && !user.pinned(1), "The closest one stands out");
    const bool beside = size.x >= 700;
    require(user.search.panel().valid() == beside && (user.search.height() > 0) == !beside, "The list is in the wrong place");

    // The list and the chart choose the same object, and the chart stays where it is.
    user.tap("Marina 2");
    require(user.pinned(2) && !user.pinned(0) && user.marked(0) && user.moves.size() == 1, "The list does not show an object on the chart");
    require(user.search.covers(user.onChart(1)) && user.tap(user.onChart(1)) && user.pinned(1), "A marker does not take a tap");
    user.frame.free.south = user.onChart(2).y + 100;
    require(user.tap(user.onChart(2)) && user.pinned(2) && user.moves.size() == 1, "The chart moved under the finger");
    user.frame.free.south = 0;
    require(user.tap(user.onChart(1)) && user.pinned(1), "Lost the way back");
    // The symbol below the chosen marker belongs to the chart, and so does the open water.
    require(!user.search.covers(user.onChart(1)) && !user.tap(user.onChart(1)), "The chosen marker hides the chart");
    require(!user.tap(Point{user.size.x - 20, 30}), "The search took a tap on the chart");
    // A drag that starts on a marker moves the chart.
    const auto from = user.onChart(3);
    (void)user.finger(SDL_FINGERDOWN, from);
    (void)user.finger(SDL_FINGERMOTION, {from.x + 60, from.y + 40});
    (void)user.finger(SDL_FINGERUP, {from.x + 60, from.y + 40});
    require(user.pinned(1), "A drag chose an object");
    // Again on the same row goes close.
    const double before = user.frame.view.metersPerPixel;
    user.tap("Marina 1");
    require(user.moves.size() == 2 && user.frame.view.metersPerPixel < before && user.pinned(1) && user.visible(1), "No closer look at an object");
    // The chart follows to an object that is out of sight.
    if (!user.visible(3)) {
        user.tap("Marina 3");
        require(user.moves.size() == 3 && user.visible(3) && user.pinned(3), "The chosen object is out of sight");
    }

    // Other panels take the room of the list, and give it back.
    user.frame.list = false;
    user.draw();
    require(!user.search.panel().valid() && user.search.height() > 0 && user.canvas.shows("chevron-right-google") && user.marked(3),
            "Without room the chosen object has a card");
    const bool last = user.pinned(3);
    user.tap(last ? "chevron-left-google" : "chevron-right-google");
    require(user.pinned(2), "The card does not step");
    user.frame.list = true;
    user.draw();
    require(user.canvas.shows("Marina 0") && user.canvas.shows("Marina 3"), "The list did not come back");
    // The list folds to that card, and does not cover the chosen object when it returns.
    const auto closing = user.canvas.find("close-google");
    user.tap(Point{closing.x - 50, closing.y});
    require(!user.search.panel().valid() && user.search.height() > 0 && !user.canvas.shows("Marina 0"), "The list does not fold");
    user.frame.view.center = toProjected({3 / 60. + user.size.x * .4 * user.frame.view.metersPerPixel / 111320, 0});
    user.draw();
    require(user.pinned(2), "Lost the chosen object");
    user.tap("menu-iec");
    require(user.canvas.shows("Marina 0") && user.pinned(2) && user.visible(2), "The list covers the chosen object");

    user.frame.allow = false;
    user.draw();
    require(user.canvas.shown.empty() && !user.search.panel().valid() && user.search.height() == 0, "The answer covers a menu");
    user.frame.allow = true;
    user.draw();
    require(user.pinned(2), "The answer did not come back");

    require(user.tap("close-google") && user.canvas.shown.empty(), "The answer cannot be closed");
}

void distances() {
    Skipper user({1280, 800});
    user.open();
    user.tap("Marinas");
    user.wait();
    user.tap("10 NM");
    user.wait();
    require(user.asked.back().radiusMeters == 18520. && !user.search.open(), "The distance does not reach the charts");
    user.answer = api::FoundObjects{};
    user.tap("2 NM");
    user.wait();
    require(user.canvas.shows("Nothing found") && user.canvas.shows("Try a larger distance."), "An empty answer has no explanation");
    require(!user.canvas.shows("marina"), "Markers of an old answer");
    user.answer = api::FoundObjects{.objects = {object("Far away", 1, 60)}};
    user.tap("Any distance");
    user.wait();
    require(!user.asked.back().radiusMeters && user.canvas.shows("Far away"), "No way out of an empty answer");
}

void boat() {
    Skipper user({1280, 800});
    user.frame.boat = GeoPoint{.01, .02};
    user.open();
    user.tap("Fuel");
    user.wait();
    require(user.asked.back().near.longitude == .01 && user.asked.back().near.latitude == .02, "The boat in sight does not count");
    // Another place on the chart counts more than a boat that is far away.
    user.frame.view.center = toProjected({5, 5});
    user.open();
    user.tap("Fuel");
    user.wait();
    require(std::abs(user.asked.back().near.longitude - 5) < 1e-6, "The boat counts from out of sight");
    user.open();
    user.tap("Near the boat");
    user.tap("Fuel");
    user.wait();
    require(user.asked.back().near.longitude == .01, "Cannot choose the boat");
}

void names(Point size, bool touch) {
    Skipper user(size);
    user.frame.touch = touch;
    user.press(SDLK_f, KMOD_CTRL);
    require(user.search.open(), "No key for the search");
    user.type("m");
    require(user.asked.empty() && !user.search.waiting(), "One letter is no question");
    user.type("arina");
    user.wait();
    require(user.search.open() && user.asked.back().name == "marina" && user.asked.back().kinds.empty(), "Wrong name");
    require(user.canvas.shows("Marina 0") && user.moves.empty(), "The names do not come up while typing");
    user.press(SDLK_BACKSPACE);
    user.wait();
    require(user.asked.back().name == "marin", "Cannot correct a name");
    user.press(SDLK_RETURN);
    require(!user.search.open() && user.moves.size() == 1 && user.pinned(0) && user.visible(0), "Enter does not go to the best one");
    user.press(SDLK_ESCAPE);
    require(user.canvas.shown.empty(), "Escape does not clear the chart");

    // The same with the keys on the screen.
    user.open();
    if (!touch) return;
    user.tap("Name of a place, light or buoy");
    for (const auto* key : {"M", "a", "r"}) user.tap(user.canvas.shows(key) ? key : user.canvas.shows("m") ? "m" : "A");
    user.wait();
    const auto name = user.asked.back().name;
    require(name.size() == 3 && (name[0] == 'm' || name[0] == 'M'), "The keys on the screen do not type");
    user.press(SDLK_ESCAPE); // The keys,
    require(user.search.open(), "Escape closed more than the keys");
    user.press(SDLK_ESCAPE); // the results,
    require(user.search.open() && user.canvas.shows("Marinas"), "No way back to the categories");
    user.press(SDLK_ESCAPE); // and the page.
    require(!user.search.open() && user.canvas.shown.empty(), "The page cannot be closed");
}

void trouble() {
    Skipper user({800, 480});
    user.answer = api::Error{api::ErrorCode::storage, "disk"};
    user.open();
    user.tap("Lights");
    user.wait();
    require(user.search.open() && user.canvas.shows("Search failed"), "A failure is not explained");
    user.answer = api::FoundObjects{.objects = {object("Good again", 0, 0)}};
    user.tap("Retry");
    user.wait();
    require(user.canvas.shows("Good again"), "Cannot try again");
    user.search.clear();
    user.answer = api::Error{api::ErrorCode::unavailable, "none"};
    user.open();
    user.tap("Lights");
    user.wait();
    require(!user.search.takePackRequest(), "Packs without a wish");
    user.tap("Find available chart packs");
    require(user.search.takePackRequest() && !user.search.open(), "No way to get charts");
}

// Nothing in the charts that opened is not nothing at all.
void incomplete() {
    Skipper user({1280, 800});
    api::FoundObjects none;
    none.incomplete = true;
    user.answer = none;
    user.open();
    user.tap("Lights");
    user.wait();
    require(user.canvas.shows("Nothing found") && user.canvas.shows("Some charts could not be loaded") && user.canvas.shows("Retry") &&
            !user.canvas.shows("The charts on this device do not show any."), "Claims to know all charts");
    user.answer = api::FoundObjects{.objects = {object("Found", 0, 0)}};
    user.tap("Retry");
    user.wait();
    require(user.canvas.shows("Found") && !user.canvas.shows("Some charts could not be loaded"), "Cannot look again");
}

// Enter opens the first object on the page, also on the last page, which is not full.
void pages() {
    Skipper user({1280, 800});
    api::FoundObjects many;
    for (int i = 0; i < 21; ++i) many.objects.push_back(object("Place " + std::to_string(i), (i + 1) / 60., i + 1));
    user.answer = many;
    user.open();
    user.type("place");
    user.wait();
    user.press(SDLK_PAGEDOWN);
    int first = 0;
    while (first < 21 && !user.canvas.shows("Place " + std::to_string(first))) ++first;
    require(first > 11 && first < 21, "There is no second page of this kind");
    user.press(SDLK_RETURN);
    require(user.pinned(first), "Enter opened an object of another page");
}

// Fingers and keys can be quicker than the screen.
void stale() {
    for (const auto& [finger, left] : {std::pair{true, 1}, {true, 4}, {false, 1}, {false, 4}}) {
        Skipper user({1280, 800});
        user.open();
        user.type("marina");
        user.wait();
        const auto row = user.canvas.find("Marina 3");
        if (!finger) for (int i = 0; i < 4; ++i) user.press(SDLK_DOWN);
        api::FoundObjects others;
        for (int i = 0; i < left; ++i) others.objects.push_back(object("Other " + std::to_string(i), (i + 1) / 60., i + 1));
        user.answer = others;
        SDL_Event event{};
        event.type = SDL_TEXTINPUT;
        event.text.text[0] = 's';
        (void)user.search.handle(event, user.size);
        for (int i = 0; i < 2000 && user.search.waiting(); ++i) {
            (void)user.search.tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        event = {};
        if (finger) {
            event.tfinger.touchId = event.tfinger.fingerId = 1;
            event.tfinger.x = float(row.x / user.size.x);
            event.tfinger.y = float(row.y / user.size.y);
            for (const Uint32 type : {SDL_FINGERDOWN, SDL_FINGERUP}) {
                event.type = type;
                (void)user.search.handle(event, user.size);
            }
            require(!user.search.takeTarget() && user.search.open(), "A tap opened what was not on the screen");
        } else {
            event.type = SDL_KEYDOWN;
            event.key.keysym.sym = SDLK_RETURN;
            (void)user.search.handle(event, user.size);
            user.follow();
            require(user.moves.size() == 1 && user.pinned(0), "Enter does not take the new answer");
        }
    }
}

// The engine has converted the units of the chart.
void measures() {
    Skipper user({1280, 800});
    auto bridge = object("Low", 1 / 60., 1), unknown = object("High", 2 / 60., 2);
    bridge.feature.objectClass = unknown.feature.objectClass = "Bridge";
    bridge.attributes = unknown.attributes = {{"verticalClearanceFixed.verticalClearanceValue", "20"}};
    bridge.clearanceMeters = 6.096;
    user.answer = api::FoundObjects{.objects = {bridge, unknown}};
    const auto lines = [&](std::string_view text) {
        return std::ranges::count_if(user.canvas.shown, [&](const auto& item) {
            const auto* label = std::get_if<OverlayAnnotation>(&item.second.geometry);
            return label && label->text.find(text) != std::string::npos;
        });
    };
    user.open();
    user.tap("Bridges");
    user.wait();
    require(lines("6.0 m") == 1 && lines("Clearance") == 1 && !lines("20"), "Wrong clearance in metres");
    user.frame.feet = true;
    user.draw();
    require(lines("20 ft") == 1 && lines("Clearance") == 1, "Wrong clearance in feet");
}

// The answer to an old question must not replace that to a new one.
void hurry() {
    Skipper user({800, 480});
    user.open();
    for (const char* letters : {"ma", "ri", "na"}) user.type(letters);
    user.search.clear();
    user.draw();
    require(!user.search.waiting() && !user.search.tick() && user.canvas.shown.empty(), "A closed search still answers");
}

} // namespace

int main() try {
    for (const Point size : {Point{1280, 800}, {800, 480}, {390, 780}, {1024, 600}}) nearby(size);
    distances();
    boat();
    names({1280, 800}, false);
    names({390, 780}, true);
    names({800, 480}, true);
    trouble();
    incomplete();
    pages();
    stale();
    measures();
    hurry();
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
