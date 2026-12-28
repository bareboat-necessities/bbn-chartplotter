/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include <chart_api/chart/language.hpp>
#include "ui/man_overboard.hpp"
#include "ui_widgets/shapes.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>

namespace {
using namespace chart;
using namespace std::chrono_literals;
using Action = ManOverboard::Action;
using Clock = ManOverboard::Clock;

void expect(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

constexpr Point screens[]{{320, 568}, {360, 640}, {430, 932}, {568, 320}, {640, 360}, {844, 390}, {1280, 800}};
constexpr GeoPoint harbor{-74.021, 40.694};
constexpr UtcTime pressedAt{std::chrono::milliseconds{1'798'236'000'500}}; // 2026-12-25 22:00:00.5 UTC

SDL_Event key(SDL_Keycode code, Uint16 modifiers = KMOD_NONE, bool repeat = false) {
    SDL_Event event{};
    event.type = SDL_KEYDOWN;
    event.key.keysym.sym = code;
    event.key.keysym.mod = modifiers;
    event.key.repeat = repeat;
    return event;
}

SDL_Event window(Uint8 change) {
    SDL_Event event{};
    event.type = SDL_WINDOWEVENT;
    event.window.event = change;
    return event;
}

// The control between a viewer and its boat, with a clock that only the test moves.
struct Bench {
    explicit Bench(Point size = {360, 640}, bool gps = true) {
        frame = {.size = size, .view = {toProjected(harbor), 2, 0, 0}, .bottom = size.y - 36 - 56, .allow = true};
        if (gps) sail(harbor, 0, 3);
        update();
    }

    void sail(GeoPoint position, float course, float speed) {
        vessel.state = {};
        vessel.state.position = navigation::Position{position.latitude, position.longitude};
        vessel.state.courseTrue = course;
        vessel.state.speedMetresPerSecond = speed;
        vessel.received = now;
        update();
    }
    void update() {
        mob.tick(vessel, now);
        mob.layout(frame);
        mob.placeButton({10, frame.bottom - 56, 58, frame.bottom - 8});
        const auto drawing = mob.draw();
        if (!drawing) return;
        for (const auto* batch : {&drawing->ui, &drawing->chart}) {
            for (const auto& item : batch->upsert) {
                expect(!item.policy.pickable, "A control can be inspected like a chart object");
                ids.insert(item.id);
                const auto* text = std::get_if<OverlayAnnotation>(&item.geometry);
                if (text && mob.panel().valid() && item.policy.zOrder > 100)
                    expect(widgets::contains(mob.panel(), text->position) && !text->text.empty(), "A text left the panel");
            }
            for (const auto id : batch->remove) ids.erase(id);
        }
    }
    void wait(Clock::duration time) {
        now += time;
        update();
    }
    bool touch(Uint32 type, Point p, SDL_FingerID id = 1) {
        SDL_Event event{};
        event.type = type;
        event.tfinger.touchId = 1;
        event.tfinger.fingerId = id;
        event.tfinger.x = float(p.x / frame.size.x);
        event.tfinger.y = float(p.y / frame.size.y);
        return mob.handle(event, now, utc());
    }
    bool click(Uint32 type, Point p, Uint8 button = SDL_BUTTON_LEFT) {
        SDL_Event event{};
        event.type = type;
        event.button.button = button;
        event.button.x = int(p.x);
        event.button.y = int(p.y);
        return mob.handle(event, now, utc());
    }
    bool press(SDL_Keycode code, Uint16 modifiers = KMOD_NONE, bool repeat = false) {
        const bool used = mob.handle(key(code, modifiers, repeat), now, utc());
        update();
        return used;
    }
    void tap(Action action) {
        const auto area = mob.control(action);
        expect(area.valid(), "A button is missing");
        expect(touch(SDL_FINGERDOWN, area.center()), "A button leaked its press");
        wait(80ms);
        expect(touch(SDL_FINGERUP, area.center()), "A button leaked its release");
        update();
    }
    [[nodiscard]] UtcTime utc() const { return pressedAt + std::chrono::duration_cast<std::chrono::milliseconds>(now - start); }
    [[nodiscard]] bool says(std::string_view text) const {
        const auto rows = mob.rows();
        return std::ranges::any_of(rows, [&](const auto& row) { return row.find(text) != std::string::npos; });
    }

    const Clock::time_point start{Clock::time_point{} + 1h};
    Clock::time_point now{start};
    navigation::Snapshot vessel;
    ManOverboard mob;
    ManOverboard::Frame frame;
    std::set<OverlayId> ids;
};

bool closeTo(GeoPoint a, GeoPoint b, double metres = 1) { return geodesicInverse(a, b).distanceMetres < metres; }

// A tap, a hold, the mouse and both keys mark where the boat was at the press.
void testMarking() {
    {
        Bench compact({568, 320});
        compact.mob.placeButton({10, -62, 58, -14});
        const auto visible = compact.mob.button();
        expect(visible.south >= 0 && visible.north <= 320 && visible.north - visible.south == 48,
               "A tall route panel pushed the emergency target off-screen");
        expect(compact.touch(SDL_FINGERDOWN, visible.center()), "Repositioned MOB button was not tappable");
    }
    const auto moved = geodesicDirect(harbor, 0, 40);
    const auto begin = [&](Bench& bench) {
        expect(bench.touch(SDL_FINGERDOWN, bench.mob.button().center()), "The button did not take the finger");
        bench.sail(moved, 0, 3);
    };
    for (int way = 0; way < 6; ++way) {
        Bench bench;
        const auto name = " in way " + std::to_string(way);
        const auto center = bench.mob.button().center();
        switch (way) {
        case 0:
            begin(bench);
            expect(!bench.mob.active(), "A press marked before its release");
            bench.wait(100ms);
            bench.touch(SDL_FINGERUP, center);
            break;
        case 1: // Held like on other plotters. The release then does nothing more.
            begin(bench);
            bench.wait(ManOverboard::holdTime);
            expect(bench.mob.active(), "Holding the button did not mark");
            expect(bench.touch(SDL_FINGERUP, center) && !bench.mob.capturing(), "The held finger was lost");
            break;
        case 2: // A wet finger slides a little.
            begin(bench);
            bench.touch(SDL_FINGERMOTION, {center.x + 32, center.y - 10});
            bench.touch(SDL_FINGERUP, {center.x + 32, center.y - 10});
            break;
        case 3:
            expect(bench.click(SDL_MOUSEBUTTONDOWN, center), "The button did not take the mouse");
            bench.sail(moved, 0, 3);
            bench.click(SDL_MOUSEBUTTONUP, center);
            break;
        default:
            expect(bench.press(way == 4 ? SDLK_SPACE : SDLK_PAUSE, way == 4 ? KMOD_LCTRL : KMOD_NONE), "The key was ignored");
            bench.sail(moved, 0, 3);
        }
        bench.update();
        const auto& mark = bench.mob.mark();
        expect(mark && mark->position && closeTo(*mark->position, harbor), "Marked the wrong place" + name);
        expect(mark->pressed == pressedAt && mark->fixAge == 0s, "Marked the wrong time" + name);
        expect(!bench.mob.button().valid() && bench.mob.panel().valid() && bench.mob.takeShow() && !bench.mob.takeShow(),
               "The panel did not take the place of the button" + name);
        expect(bench.says("40 m  180°T"), "The way back is wrong" + name);
    }
}

void testAccidents() {
    Bench bench;
    const auto center = bench.mob.button().center();
    const auto quiet = [&](const char* what) { bench.wait(2s); expect(!bench.mob.active() && !bench.mob.capturing(), what); };
    // Sliding away takes the press back, also after a long hold.
    for (const auto hold : {100ms, 1000ms}) {
        bench.touch(SDL_FINGERDOWN, center);
        bench.touch(SDL_FINGERMOTION, {center.x + 120, center.y});
        bench.wait(hold);
        bench.touch(SDL_FINGERUP, {center.x + 120, center.y});
        quiet("Sliding off the button still marked");
    }
    expect(bench.click(SDL_MOUSEBUTTONDOWN, center, SDL_BUTTON_RIGHT), "The right button reached the chart");
    bench.click(SDL_MOUSEBUTTONUP, center, SDL_BUTTON_RIGHT);
    quiet("The right mouse button marked");
    bench.touch(SDL_FINGERDOWN, center);
    bench.mob.handle(window(SDL_WINDOWEVENT_FOCUS_LOST), bench.now, bench.utc());
    quiet("A press survived the loss of the window");
    expect(!bench.touch(SDL_FINGERDOWN, {200, 200}) && !bench.press(SDLK_SPACE) &&
           !bench.press(SDLK_SPACE, KMOD_LCTRL | KMOD_LSHIFT) && !bench.press(SDLK_ESCAPE), "Took input of the chart");
    // A finger that slips off in a seaway and comes back still counts.
    {
        Bench slipped;
        slipped.touch(SDL_FINGERDOWN, center);
        slipped.touch(SDL_FINGERMOTION, {center.x + 120, center.y});
        slipped.touch(SDL_FINGERMOTION, center);
        slipped.touch(SDL_FINGERUP, center);
        expect(slipped.mob.active(), "A finger that came back was ignored");
    }
    // The palm of the hand must not stop the finger.
    bench.touch(SDL_FINGERDOWN, center, 1);
    expect(bench.touch(SDL_FINGERDOWN, {200, 200}, 2) && bench.touch(SDL_FINGERUP, {200, 200}, 2), "Another finger went to the chart");
    bench.touch(SDL_FINGERUP, center, 1);
    expect(bench.mob.active(), "A second finger stopped the press");
    // Pressing again in a hurry never moves the mark, wherever the boat is by then.
    bench.update();
    bench.sail(geodesicDirect(harbor, 90, 300), 0, 3);
    const auto first = bench.mob.mark();
    (void)bench.mob.takeShow();
    for (const auto repeat : {false, true}) bench.press(SDLK_SPACE, KMOD_LCTRL, repeat);
    expect(bench.mob.mark() == first && bench.mob.takeShow(), "Pressing again changed the mark");
    expect(widgets::contains(bench.mob.control(Action::show), center), "A hasty second tap would not find Show");
}

void testEnding() {
    Bench bench;
    bench.press(SDLK_PAUSE);
    const auto end = bench.mob.control(Action::end);
    bench.tap(Action::end);
    expect(bench.mob.active() && bench.mob.control(Action::remove).valid(), "Ending did not ask first");
    expect(!bench.mob.control(Action::remove).intersects(end), "A double tap ends without an answer");
    bench.tap(Action::back);
    expect(bench.mob.active() && bench.mob.control(Action::show).valid(), "Back did not return to the panel");
    // The same with a keyboard. Esc must never close the viewer while a mark is active.
    expect(bench.mob.escape(key(SDLK_ESCAPE)), "Esc went on to close the viewer");
    bench.update();
    expect(bench.press(SDLK_ESCAPE) && bench.mob.active() && !bench.mob.control(Action::remove).valid(), "Esc did not go back");
    expect(!bench.press(SDLK_RETURN), "Enter was taken without a question");
    bench.mob.escape(key(SDLK_ESCAPE));
    bench.update();
    expect(bench.press(SDLK_RETURN) && !bench.mob.active(), "Enter did not end it");
    bench.update();
    // The button is a circle, an icon and a label.
    expect(bench.mob.button().valid() && !bench.mob.panel().valid() && bench.ids.size() == 3, "The controls did not go away");
    bench.press(SDLK_PAUSE);
    bench.tap(Action::end);
    bench.tap(Action::remove);
    expect(!bench.mob.active() && !bench.mob.wait(bench.now), "The confirmed end did nothing");
}

// Which position counts, and what the panel says about it.
void testFixes() {
    using navigation::Fix;
    struct Case {
        const char* name;
        bool position, valid;
        std::chrono::seconds age;
        bool marked;
        std::chrono::seconds old;
        const char* says;
    };
    for (const auto& c : {Case{"a current fix", true, true, 2s, true, 0s, "0 m"},
                          Case{"a stale fix", true, true, 35s, true, 35s, "Last GPS position  35 s"},
                          Case{"a lost fix", true, false, 0s, true, 1s, "Last GPS position  1 s"},
                          Case{"a fix from long ago", true, true, 121s, false, 0s, "Position unavailable"},
                          Case{"no fix", false, true, 0s, false, 0s, "Position unavailable"}}) {
        Bench bench({360, 640}, c.position);
        if (!c.valid) bench.vessel.state.valid = false;
        bench.wait(c.age);
        bench.press(SDLK_PAUSE);
        const auto& mark = *bench.mob.mark();
        expect(mark.position.has_value() == c.marked && mark.fixAge == c.old && bench.says(c.says),
               std::string("Wrong mark from ") + c.name);
        expect(bench.mob.placing() == !c.marked && bench.says("22:0"), std::string("Wrong panel after ") + c.name);
        // An old position gives no distance to steer by.
        expect(bench.says("°T") == (c.marked && c.old == 0s), std::string("Wrong way back after ") + c.name);
    }
}

void testPlacing() {
    Bench bench({360, 640}, false);
    expect(!bench.mob.place({100, 100}), "A tap on the chart marked without a press");
    bench.press(SDLK_PAUSE);
    expect(bench.says("Tap the chart") && !bench.mob.control(Action::show).valid(), "The panel does not ask for a tap");
    const ChartCoordinates camera(bench.frame.view, bench.frame.size, bench.frame.size);
    const auto place = [&](Point tap) {
        expect(bench.mob.place(tap), "The tap was not used");
        bench.update();
        expect(!bench.mob.placing() && closeTo(*bench.mob.mark()->position, camera.geoAtScreen(tap)), "Marked beside the tap");
    };
    place({100, 100});
    expect(bench.says("40°") && bench.mob.mark()->pressed == pressedAt, "The panel does not show the position to report");
    // It can be corrected, and the correction can be given up.
    bench.tap(Action::move);
    expect(bench.mob.placing(), "The mark cannot be moved");
    bench.tap(Action::back);
    expect(!bench.mob.placing() && !bench.mob.place({200, 200}), "Back did not keep the mark");
    bench.tap(Action::move);
    place({200, 150});
    // Beyond the edge of the world there is nothing to mark.
    bench.tap(Action::move);
    bench.frame.view = {{0, 0}, worldWidth / 300, 0, 0};
    bench.update();
    expect(bench.mob.place({180, 4}) && bench.mob.placing(), "Marked a place beyond the chart");
}

void testSteering() {
    struct Case {
        double from; // Bearing of the boat from the mark.
        std::optional<float> heading;
        float speed;
        std::optional<double> turn;
    };
    // Without a heading the course counts, unless the boat only drifts. It sails north.
    for (const auto& c : {Case{180, 0.F, 0, 0}, Case{270, 0.F, 0, 90}, Case{90, 0.F, 0, -90}, Case{0, 350.F, 0, -170},
                          Case{90, {}, 3, -90}, Case{90, {}, .1F, {}}}) {
        Bench bench;
        bench.press(SDLK_PAUSE);
        bench.sail(geodesicDirect(harbor, c.from, 500), 0, c.speed);
        bench.vessel.state.headingTrue = c.heading;
        bench.update();
        const auto turn = bench.mob.turn();
        expect(turn.has_value() == c.turn.has_value() && (!turn || std::abs(*turn - *c.turn) < 1), "Wrong turn to the mark");
        expect(bench.says("0.27 NM"), "Wrong distance to the mark");
    }
}

void testClock() {
    Bench bench;
    expect(!bench.mob.wait(bench.now) && !bench.mob.tick(bench.vessel, bench.now + 1h), "An unused button needs a clock");
    bench.touch(SDL_FINGERDOWN, bench.mob.button().center());
    expect(*bench.mob.wait(bench.now + 300ms) <= 501ms, "A hold is noticed too late");
    bench.touch(SDL_FINGERUP, bench.mob.button().center());
    bench.now += 2300ms;
    bench.update();
    expect(bench.mob.elapsedText() == "00:02" && *bench.mob.wait(bench.now) == 701ms, "The clock is wrong");
    expect(!bench.mob.tick(bench.vessel, bench.now + 600ms) && bench.mob.tick(bench.vessel, bench.now + 701ms),
           "The panel is not drawn once a second");
    bench.wait(1h + 2min);
    expect(bench.mob.elapsedText() == "1:02:02", "An hour is shown wrong");
    // Nothing is drawn, and no time runs, for a hidden panel.
    bench.frame.allow = false;
    bench.update();
    expect(bench.ids.empty() && !bench.mob.wait(bench.now) && !bench.mob.panel().valid(), "A menu does not hide the panel");
    expect(bench.press(SDLK_PAUSE) && bench.mob.takeShow(), "The key does not work under a menu");
}

void testLayout() {
    for (const auto* language : {"en", "de", "el", "ar", "ja"}) {
        ui::selectLanguage(language);
        for (const auto size : screens) for (const auto scale : {1., 1.5}) {
            const auto name = std::to_string(int(size.x)) + "x" + std::to_string(int(size.y)) + " " + language;
            Bench bench(size);
            // The piano makes room in a short window.
            if (size.y < 480) bench.frame.bottom += 56;
            bench.frame.buttonScale = scale;
            bench.press(SDLK_PAUSE);
            bench.sail(geodesicDirect(harbor, 20, 400), 0, 3);
            for (const auto stage : {Action::none, Action::move, Action::end}) {
                if (stage != Action::none) bench.tap(stage);
                const auto panel = bench.mob.panel();
                expect(panel.west >= 0 && panel.south >= 0 && panel.east <= size.x && panel.north <= bench.frame.bottom,
                       "The panel leaves the window at " + name);
                expect(bench.mob.height() <= bench.frame.bottom * 0.62, "The panel hides the chart at " + name);
                expect(bench.mob.rows().size() >= 2, "The panel dropped the position at " + name);
                std::vector<Bounds> buttons;
                for (const auto action : {Action::show, Action::move, Action::back, Action::end, Action::remove}) {
                    const auto area = bench.mob.control(action);
                    if (!area.valid()) continue;
                    expect(area.east - area.west >= 48 && area.north - area.south >= 48 && panel.contains(area),
                           "A button is too small for a finger at " + name);
                    for (const auto& other : buttons) expect(!other.intersects(area), "Two buttons overlap at " + name);
                    buttons.push_back(area);
                }
                expect(buttons.size() >= 2, "A button is missing at " + name);
            }
        }
    }
    ui::selectLanguage("en");
}

void testFraming() {
    const auto check = [](Bench& bench, const Bounds& area, const std::string& name) {
        const auto size = bench.frame.size;
        auto& view = bench.frame.view;
        view = bench.mob.framed(view, size, area, true);
        const ChartCoordinates camera(view, size, size);
        const auto mark = camera.screenAtGeo(*bench.mob.mark()->position);
        const auto& at = *bench.vessel.state.position;
        const auto boat = camera.screenAtGeo({at.longitude, at.latitude});
        expect(widgets::contains(area, mark) && widgets::contains(area, boat), "The mark or the boat is out of view " + name);
        expect(bench.mob.framed(view, size, area, false) == view, "The chart moves without need " + name);
    };
    {
        // A mark set by hand without a boat stays where it was tapped, at any scale.
        Bench bench({360, 640}, false);
        bench.press(SDLK_PAUSE);
        bench.frame.view.metersPerPixel = 500;
        bench.update();
        bench.mob.place({200, 250});
        bench.update();
        expect(bench.mob.framed(bench.frame.view, bench.frame.size, {12, 130, 300, 400}, false) == bench.frame.view,
               "The chart jumped after a tap");
    }
    for (const auto size : screens) for (const auto rotation : {0., 130.}) for (const auto away : {0., 60., 5000.}) {
        Bench bench(size);
        const Bounds area{12, 90, size.x - 70, size.y - 120};
        bench.press(SDLK_PAUSE);
        bench.sail(geodesicDirect(harbor, 70, away), 0, 3);
        bench.frame.view = {{0, 0}, 5000, rotation, 0};
        const auto name = "after " + std::to_string(int(away)) + " m at " + std::to_string(int(size.x));
        check(bench, area, name);
        // It follows once the boat gets near the edge.
        bench.sail(geodesicDirect(harbor, 70, away * 4 + 2000), 0, 3);
        const auto wider = bench.mob.framed(bench.frame.view, size, area, false);
        expect(wider != bench.frame.view, "The boat sailed out of view " + name);
        bench.frame.view = wider;
        check(bench, area, name);
    }
    // Across the 180 degree meridian, seen from the other side of the world.
    Bench bench({360, 640}, false);
    bench.sail({179.999, -17}, 0, 3);
    bench.press(SDLK_PAUSE);
    bench.sail({-179.999, -17}, 0, 3);
    for (const auto center : {0., 179., -179.}) {
        bench.frame.view = {toProjected({center, 0}), 100, 0, 0};
        check(bench, {12, 90, 290, 400}, "at the date line");
    }
}

void testStorage() {
    namespace fs = std::filesystem;
    const auto directory = fs::temp_directory_path() / ("chart_api-man-overboard-" + std::to_string(Clock::now().time_since_epoch().count()));
    fs::create_directories(directory);
    const struct Remove {
        const fs::path& path;
        ~Remove() { std::error_code ignored; fs::remove_all(path, ignored); }
    } remove{directory};
    expect(!readManOverboard(directory), "Found a mark in an empty directory");
    for (const auto& mark : {ManOverboardMark{pressedAt, GeoPoint{-179.123456789, -17.5}, 35s}, ManOverboardMark{pressedAt, {}, 0s}}) {
        writeManOverboard(directory, mark);
        const auto read = readManOverboard(directory);
        expect(read && read->pressed == mark.pressed && read->fixAge == mark.fixAge &&
               read->position.has_value() == mark.position.has_value() &&
               (!mark.position || closeTo(*read->position, *mark.position, .01)), "The mark changed on disk");
        // The clock goes on where it was, and the mark needs no fix.
        Bench bench({360, 640}, false);
        bench.mob.restore(*read, bench.now, mark.pressed + 95s);
        bench.update();
        expect(bench.mob.elapsedText() == "01:35" && bench.mob.placing() == !mark.position &&
               bench.mob.takeShow() == mark.position.has_value(),
               "A restart lost the mark");
    }
    // Another viewer may have started its own mark in the meantime.
    const ManOverboardMark ours{pressedAt, harbor, 0s}, theirs{pressedAt + 1min, harbor, 0s};
    writeManOverboard(directory, theirs);
    removeManOverboard(directory, ours);
    expect(readManOverboard(directory).has_value(), "Ending one mark removed another");
    for (int again = 0; again < 2; ++again) removeManOverboard(directory, theirs);
    expect(!readManOverboard(directory), "An ended mark came back");
    for (const auto* damaged : {"", "MAN-OVERBOARD-1", "MAN-OVERBOARD-2\n1 0 0\n", "MAN-OVERBOARD-1\n1 0 1 40.5\n",
                                "MAN-OVERBOARD-1\n1 0 1 91 0\n", "MAN-OVERBOARD-1\n1 0 1 nan 0\n", "MAN-OVERBOARD-1\n-1 0 0\n",
                                "MAN-OVERBOARD-1\n1 0 0 7\n", "MAN-OVERBOARD-1\n1 999 0\n", "MAN-OVERBOARD-1\n99999999999999999 0 0\n"}) {
        std::ofstream(directory / "man-overboard", std::ios::trunc) << damaged;
        expect(!readManOverboard(directory), std::string("Read a damaged mark: ") + damaged);
    }
    expect(describe({pressedAt, GeoPoint{-74.021, 40.694}, 35s}) ==
           "2026-12-25 22:00:00 UTC | 40°41.640′N  74°01.260′W | GPS position 35 s old", "Wrong log entry");
}

} // namespace

int main() try {
    testMarking();
    testAccidents();
    testEnding();
    testFixes();
    testPlacing();
    testSteering();
    testClock();
    testLayout();
    testFraming();
    testStorage();
    std::cout << "Man overboard tests passed\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
