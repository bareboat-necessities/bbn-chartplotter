/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/overlay_scene.hpp"
#include "scheduler/resource_manager.hpp"
#include <chart_api/chart/language.hpp>
#include <chart_api/chart/tools/measure_tool.hpp>
#include "ui/navigation_layout.hpp"
#include "ui/viewer_interaction.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>

namespace {
using namespace chart;
using Action = MeasureTool::Action;

void expect(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

double distance(Point a, Point b) { return std::hypot(a.x - b.x, a.y - b.y); }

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

SDL_Event finger(Uint32 type, Point p, Point size, SDL_FingerID id = 1) {
    SDL_Event event{};
    event.type = type;
    event.tfinger.touchId = 1;
    event.tfinger.fingerId = id;
    event.tfinger.x = static_cast<float>(p.x / size.x);
    event.tfinger.y = static_cast<float>(p.y / size.y);
    return event;
}

SDL_Event mouse(Uint32 type, Point p, Uint8 button = SDL_BUTTON_LEFT, Point previous = {}) {
    SDL_Event event{};
    event.type = type;
    if (type == SDL_MOUSEMOTION) {
        event.motion.x = static_cast<int>(p.x);
        event.motion.y = static_cast<int>(p.y);
        event.motion.xrel = static_cast<int>(p.x - previous.x);
        event.motion.yrel = static_cast<int>(p.y - previous.y);
        event.motion.state = button ? SDL_BUTTON(button) : 0;
    } else {
        event.button.button = button;
        event.button.x = static_cast<int>(p.x);
        event.button.y = static_cast<int>(p.y);
    }
    return event;
}

// The tool between a viewer and its overlay layers.
struct Bench {
    explicit Bench(Point size, View view = {{-8'000'000, 4'800'000}, 100, 0, 0}) {
        // The same insets as a viewer with its status bar, piano, compass and GPS.
        const app::NavigationLayout box(size.x, true, true);
        frame = {.size = size, .view = view, .bottom = size.y - 36 - 56,
                 .button = {box.right - 48, box.rulerTop(), box.right, box.rulerTop() + 48},
                 .obstacles = {{box.left, box.top, box.right, box.top + 70}}, .allow = true};
        update();
    }

    bool send(const SDL_Event& event) { return tool.handle(event, frame.view); }
    bool touch(Uint32 type, Point p, SDL_FingerID id = 1) { return send(finger(type, p, frame.size, id)); }

    void update() {
        tool.layout(frame);
        if (auto batch = tool.draw()) {
            const auto apply = [](std::set<OverlayId>& ids, OverlayScene& scene, OverlayBatch changes) {
                for (const auto& item : changes.upsert) {
                    ids.insert(item.id);
                    expect(!item.policy.pickable, "The tool can be inspected like a chart object");
                }
                for (const auto id : changes.remove) ids.erase(id);
                expect(scene.apply(std::move(changes)).rejected.empty(), "The tool made an invalid overlay");
            };
            apply(chartIds, chartScene, std::move(batch->chart));
            apply(uiIds, uiScene, std::move(batch->ui));
        }
        const ChartCoordinates camera(frame.view, frame.size, frame.size);
        chartScene.project(camera, frame.view, frame.size, {}, 0);
        chartScene.present();
        uiScene.project(ChartCoordinates({}, frame.size, frame.size), {}, frame.size, {}, 0);
        uiScene.present();
        tool.presented(uiScene.resourceLimited());
    }

    void open() {
        if (!tool.open()) expect(send(key(SDLK_m)), "M did not reach the tool");
        update();
        expect(tool.open(), "The tool did not open");
    }
    void tap(Action action) {
        const auto area = tool.control(action);
        expect(area.valid(), "A button is missing");
        // A real tap lasts several frames.
        expect(touch(SDL_FINGERDOWN, area.center()), "A button leaked its press");
        update();
        update();
        expect(touch(SDL_FINGERUP, area.center()), "A button leaked its release");
        update();
    }
    [[nodiscard]] MeasureTool::Grip grip(std::size_t point) const {
        const auto found = std::ranges::find(tool.grips(), point, &MeasureTool::Grip::point);
        expect(found != tool.grips().end(), "The grip of point " + MeasureTool::pointName(point) + " is not shown");
        return *found;
    }
    // Drags the point itself to this position.
    void move(std::size_t point, Point to) {
        const auto before = grip(point);
        const Point end{before.center.x + to.x - before.position.x, before.center.y + to.y - before.position.y};
        expect(touch(SDL_FINGERDOWN, before.center) && tool.active() == point, "A grip was not picked up");
        touch(SDL_FINGERMOTION, end);
        update();
        touch(SDL_FINGERUP, end);
        update();
    }
    [[nodiscard]] Point screen(std::size_t point) const {
        return ChartCoordinates(frame.view, frame.size, frame.size).screenAtGeo(tool.points()[point]);
    }
    // Centres the view between two positions so that both grips can be placed exactly.
    void measure(GeoPoint a, GeoPoint b) {
        open();
        const ChartCoordinates camera(frame.view, frame.size, frame.size);
        move(0, camera.screenAtGeo(a));
        move(1, camera.screenAtGeo(b));
    }

    MeasureTool tool;
    MeasureTool::Frame frame;
    OverlayScene chartScene, uiScene;
    std::set<OverlayId> chartIds, uiIds;
};

constexpr Point sizes[]{{320, 480}, {1280, 800}};

Bounds gripArea(const MeasureTool::Grip& grip) {
    constexpr auto reach = MeasureTool::gripSize / 2;
    return {grip.center.x - reach, grip.center.y - reach, grip.center.x + reach, grip.center.y + reach};
}

void testOpening() {
    for (const auto size : sizes) {
        Bench bench(size);
        expect(!bench.tool.open() && bench.chartIds.empty() && bench.tool.height() == 0 && !bench.tool.capturing(),
               "The tool starts open");
        const auto button = bench.tool.control(Action::toggle);
        expect(button.east - button.west >= 48 && button.north - button.south >= 48 && button.east >= size.x - 16,
               "The ruler button is too small or not near the right edge");
        bench.tap(Action::toggle);
        expect(bench.tool.open() && bench.tool.points().size() == 2 && bench.tool.grips().size() == 2,
               "Opening did not place two points in view");
        const auto panel = bench.tool.panel();
        expect(panel.west >= 0 && panel.east <= size.x && panel.north <= bench.frame.bottom &&
               panel.south > bench.frame.bottom * 0.4, "The panel does not fit above the bottom controls");
        expect(!bench.tool.button().valid() || !bench.tool.button().intersects(panel), "The panel covers the ruler button");
        for (const auto action : {Action::add, Action::undo, Action::clear, Action::close}) {
            const auto area = bench.tool.control(action);
            expect(area.north - area.south >= 48 && area.east - area.west >= 48 && panel.contains(area),
                   "A panel button is too small or outside its panel");
        }
        const auto a = bench.grip(0), b = bench.grip(1);
        expect(a.position.x < b.position.x && !gripArea(a).intersects(gripArea(b)), "The first two grips overlap");
        for (const auto& grip : {a, b}) {
            const auto area = gripArea(grip);
            expect(Bounds{0, 0, size.x, panel.south}.contains(area) && !area.intersects(button) &&
                   !area.intersects(bench.frame.obstacles[0]), "A new grip is not clear of the panels");
            expect(std::abs(distance(grip.center, grip.position) - MeasureTool::stemLength) < 0.1,
                   "The grip does not keep a finger off its point");
        }
        const auto count = bench.uiIds.size();
        bench.update();
        expect(!bench.tool.draw() && bench.uiIds.size() == count, "An unchanged tool was drawn again");

        // Close keeps the points. They return while any of them is in view.
        const std::vector<GeoPoint> points(bench.tool.points().begin(), bench.tool.points().end());
        bench.tap(Action::close);
        expect(!bench.tool.open() && bench.chartIds.empty() && bench.tool.grips().empty() && bench.tool.height() == 0,
               "Closing left the measurement on screen");
        bench.frame.view.center.x += size.x * 0.4 * bench.frame.view.metersPerPixel;
        bench.open();
        expect(std::ranges::equal(points, bench.tool.points()) && bench.tool.grips().size() == 1,
               "Reopening lost points that are still in view");
        // The panel can cover every point that was in view while the tool was closed.
        bench.send(key(SDLK_ESCAPE));
        const auto before = bench.frame.view;
        const ChartCoordinates camera(before, size, size);
        const auto down = bench.frame.bottom - 20 - camera.screenAtGeo(points[1]).y;
        bench.frame.view.center.y += down * before.metersPerPixel;
        bench.open();
        expect(std::ranges::equal(points, bench.tool.points()) && bench.tool.grips().empty(),
               "Reopening lost points that the panel covers");
        bench.frame.view = before;
        bench.update();
        expect(bench.tool.grips().size() == 1, "Panning did not uncover the points");
        bench.send(key(SDLK_ESCAPE));
        bench.frame.view.center.x += 3 * size.x * bench.frame.view.metersPerPixel;
        bench.open();
        expect(bench.tool.points().size() == 2 && bench.tool.grips().size() == 2 && points[0] != bench.tool.points()[0],
               "Reopening elsewhere did not place a fresh pair");
        bench.move(0, {size.x * 0.2, 60});
        const auto moved = bench.tool.points()[0];
        bench.tap(Action::add);
        bench.tap(Action::clear);
        expect(bench.tool.points().size() == 2 && bench.tool.points()[0] != moved && bench.tool.grips().size() == 2,
               "Clear did not return to a fresh pair");

        bench.frame.allow = false;
        bench.update();
        expect(bench.uiIds.empty() && bench.chartIds.empty() && bench.tool.open() && bench.tool.height() == 0,
               "The tool appears in a snapshot or under a menu");
        expect(!bench.send(key(SDLK_ESCAPE)) && !bench.send(key(SDLK_m)) &&
               !bench.touch(SDL_FINGERDOWN, button.center()), "A hidden tool takes input");
        bench.frame.allow = true;
        bench.update();
        expect(bench.tool.grips().size() == 2, "The tool did not return after a menu closed");
    }
}

// A chart menu starts it from the place that was touched.
void testStart() {
    for (const Point size : {Point{800, 480}, Point{360, 640}})
        for (const double across : {.2, .8}) {
            Bench bench(size);
            const Point touched{size.x * across, size.y * .4};
            const auto from = toGeographic(ChartCoordinates(bench.frame.view, size, size).projectedAtScreen(touched));
            bench.tool.start(from);
            bench.update();
            expect(bench.tool.open() && bench.tool.points().size() == 2, "It did not start with one leg");
            expect(distance(bench.screen(0), touched) < 1, "It did not start where it was touched");
            const auto end = bench.screen(1);
            expect(end.x > 0 && end.x < size.x && distance(end, touched) > size.x * .2, "The end is not in reach");
            expect(bench.tool.active() == 1 && bench.grip(0).point != bench.grip(1).point, "The end has no grip");

            // Starting again replaces the measurement, and closing keeps it.
            bench.tool.start(bench.tool.points()[1]);
            bench.update();
            expect(bench.tool.points().size() == 2 && distance(bench.screen(0), end) < 1, "It did not start again");
            const std::vector kept(bench.tool.points().begin(), bench.tool.points().end());
            bench.tap(Action::close);
            bench.open();
            expect(std::ranges::equal(bench.tool.points(), kept), "Reopening changed the points");

            // Clear can come before the next frame, and then it wins.
            const auto clear = bench.tool.control(Action::clear).center();
            bench.tool.start(from);
            expect(bench.touch(SDL_FINGERDOWN, clear) && bench.touch(SDL_FINGERUP, clear), "Clear leaked");
            bench.update();
            expect(bench.tool.points().size() == 2 && distance(bench.screen(0), touched) > 1, "Clear kept the start");
        }
}

void testGrips() {
    for (const auto size : sizes) {
        Bench bench(size);
        bench.open();
        const auto bottom = bench.tool.panel().south;
        const auto fits = [&](const MeasureTool::Grip& grip) {
            return Bounds{0, 0, size.x, bottom}.contains(gripArea(grip));
        };
        // Keep the other point out of the way.
        bench.move(1, {size.x * 0.5, bottom - 90});
        bench.move(0, {size.x * 0.25, 40});
        expect(bench.grip(0).center.y > 40 && fits(bench.grip(0)), "A grip at the top does not hang below its point");
        bench.move(0, {size.x * 0.25, bottom - 12});
        expect(bench.grip(0).center.y < bottom - 12 && fits(bench.grip(0)), "A grip at the bottom did not flip up");
        for (const Point corner : {Point{3, 3}, Point{3, bottom - 3}, Point{size.x - 3, bottom - 3}}) {
            bench.move(0, corner);
            expect(distance(bench.grip(0).position, corner) < 0.01, "A point cannot reach a corner");
            expect(fits(bench.grip(0)), "A grip in a corner is out of reach");
        }
        bench.move(0, {-200, -200});
        expect(bench.grip(0).position.x < 2 && bench.grip(0).position.y < 2, "A point left the window");

        // Put the points side by side with overlapping grips.
        bench.move(0, {size.x * 0.2, 20});
        bench.move(1, {size.x * 0.2 + 30, 20});
        // Grips stay on their side while it fits. Reopening gives both the first choice.
        bench.send(key(SDLK_m));
        bench.update();
        bench.open();
        const auto a = bench.grip(0), b = bench.grip(1);
        expect(a.direction == b.direction && std::abs(b.center.x - a.center.x - 30) < 0.01, "The grips do not overlap");
        const Point shared{a.center.x + 12, a.center.y}; // Nearer to A.
        const auto pick = [&](Point p) {
            expect(bench.touch(SDL_FINGERDOWN, p) && bench.touch(SDL_FINGERUP, p), "A grip was not hit");
            bench.update();
            return bench.tool.active();
        };
        expect(pick({b.center.x + 15, b.center.y}) == 1 && pick(shared) == 1, "The active grip did not win an overlap");
        expect(pick({a.center.x - 15, a.center.y}) == 0 && pick(shared) == 0, "A grip outside the overlap was not picked");
        bench.tap(Action::add);
        expect(bench.tool.active() == 2 && pick(shared) == 0, "The nearest of two inactive grips did not win");
        bench.tap(Action::undo);
        bench.tap(Action::add);
        expect(pick({b.center.x - 12, b.center.y}) == 1, "The nearest of two inactive grips did not win");
        expect(!bench.touch(SDL_FINGERDOWN, bench.grip(0).position), "The point itself blocks the chart");
    }
}

void testDragging() {
    for (const auto size : sizes) {
        Bench bench(size);
        bench.open();
        const auto a = bench.grip(0);
        const auto original = bench.tool.points()[0];
        // Hold the grip off centre. The point keeps that offset from the finger.
        const Point start{a.center.x + 15, a.center.y - 11};
        expect(bench.touch(SDL_FINGERDOWN, start) && bench.tool.capturing(), "The grip was not captured");
        bench.update();
        expect(bench.tool.points()[0] == original, "Touching a grip moved its point");
        expect(bench.touch(SDL_FINGERMOTION, {start.x + 2, start.y + 1}), "Finger motion leaked");
        bench.update();
        expect(bench.tool.points()[0] == original, "A trembling finger moved the point");
        for (const Point step : {Point{6, 0}, Point{25, 14}, Point{-31, 22}}) {
            bench.touch(SDL_FINGERMOTION, {start.x + step.x, start.y + step.y});
            expect(bench.tool.points()[0] == original || step.x != 6, "Motion was not deferred to the frame");
            bench.update();
            expect(distance(bench.grip(0).position, {a.position.x + step.x, a.position.y + step.y}) < 0.01,
                   "The point jumped away from the finger");
            expect(bench.grip(0).direction == a.direction, "The grip flipped under the finger");
        }
        const auto dragged = bench.tool.points()[0];

        // Other fingers, the wheel and the mouse belong to the drag.
        const Point elsewhere{size.x * 0.5, 30};
        SDL_Event wheel{};
        wheel.type = SDL_MOUSEWHEEL;
        wheel.wheel.y = 1;
        expect(bench.touch(SDL_FINGERDOWN, elsewhere, 2) && bench.touch(SDL_FINGERMOTION, {90, 90}, 2) &&
               bench.touch(SDL_FINGERDOWN, bench.grip(1).center, 3) && bench.touch(SDL_FINGERUP, {90, 90}, 2) &&
               bench.touch(SDL_FINGERUP, bench.grip(1).center, 3) && bench.send(wheel) &&
               bench.send(mouse(SDL_MOUSEBUTTONDOWN, elsewhere)) && bench.send(mouse(SDL_MOUSEBUTTONUP, elsewhere)),
               "A second pointer escaped a grip drag");
        bench.update();
        expect(bench.tool.active() == 0 && bench.tool.points()[0] == dragged && bench.tool.capturing(),
               "A second pointer changed the drag");
        const Point last{start.x + 8, start.y + 30};
        expect(bench.touch(SDL_FINGERUP, last) && !bench.tool.capturing(), "The release was not taken");
        bench.update();
        expect(distance(bench.grip(0).position, {a.position.x + 8, a.position.y + 30}) < 0.01,
               "The last finger position was lost");
        expect(!bench.touch(SDL_FINGERMOTION, elsewhere) && !bench.touch(SDL_FINGERDOWN, elsewhere),
               "The tool blocks the rest of the chart");

        // Focus loss ends the drag and keeps the last drawn position.
        const auto kept = bench.tool.points()[0];
        const auto grip = bench.grip(0).center;
        bench.touch(SDL_FINGERDOWN, grip);
        expect(!bench.send(window(SDL_WINDOWEVENT_FOCUS_LOST)) && !bench.tool.capturing(), "Focus loss left a drag behind");
        expect(!bench.touch(SDL_FINGERMOTION, {grip.x + 40, grip.y}) && !bench.touch(SDL_FINGERUP, grip),
               "A cancelled finger is still captured");
        bench.update();
        expect(bench.tool.points()[0] == kept, "A cancelled drag moved the point");

        // A new window size stops the movement but still owns the finger.
        bench.touch(SDL_FINGERDOWN, grip);
        bench.send(window(SDL_WINDOWEVENT_SIZE_CHANGED));
        bench.frame.size.x -= 20;
        bench.update();
        expect(bench.touch(SDL_FINGERMOTION, {grip.x + 60, grip.y}) && bench.touch(SDL_FINGERUP, {grip.x + 60, grip.y}) &&
               !bench.tool.capturing(), "Resizing leaked the held finger to the chart");
        bench.update();
        expect(bench.tool.points()[0] == kept, "Resizing moved the point");

        // The mouse works alike. Its other buttons still turn the chart.
        const auto hold = bench.grip(1);
        const Point from{std::round(hold.center.x), std::round(hold.center.y)}, to{from.x - 20, from.y - 10};
        expect(!bench.send(mouse(SDL_MOUSEBUTTONDOWN, from, SDL_BUTTON_RIGHT)), "The right button was taken by a grip");
        expect(bench.send(mouse(SDL_MOUSEBUTTONDOWN, from)) && bench.send(mouse(SDL_MOUSEMOTION, to)) &&
               bench.send(mouse(SDL_MOUSEBUTTONUP, to)), "A mouse drag leaked");
        bench.update();
        expect(distance(bench.grip(1).position, {hold.position.x - 20, hold.position.y - 10}) < 0.01,
               "The mouse did not move the point");
        bench.send(mouse(SDL_MOUSEBUTTONDOWN, bench.grip(1).center));
        expect(!bench.send(mouse(SDL_MOUSEMOTION, from, 0)) && !bench.tool.capturing(),
               "A lost mouse release kept the grip");
        SDL_Event synthetic = mouse(SDL_MOUSEBUTTONDOWN, bench.grip(1).center);
        synthetic.button.which = SDL_TOUCH_MOUSEID;
        expect(!bench.send(synthetic), "A synthetic mouse event picked up a grip");

        // Sliding off a button cancels it. The panel between its buttons is solid.
        const auto close = bench.tool.control(Action::close).center();
        bench.touch(SDL_FINGERDOWN, close);
        bench.touch(SDL_FINGERMOTION, elsewhere);
        expect(bench.touch(SDL_FINGERUP, elsewhere) && bench.tool.open(), "A button acted after the finger left it");
        const auto panel = bench.tool.panel();
        expect(bench.touch(SDL_FINGERDOWN, {panel.west + 3, panel.south + 3}) &&
               bench.touch(SDL_FINGERUP, {panel.west + 3, panel.south + 3}), "The panel lets taps through");
    }
}

// Routes events like the viewer and checks which of them move the chart.
void testChartNavigation() {
    SDL_SetHint(SDL_HINT_VIDEODRIVER, "dummy");
    const app::Sdl sdl;
    constexpr Point size{800, 480};
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> target(
        SDL_CreateWindow("Measure test", 0, 0, int(size.x), int(size.y), SDL_WINDOW_HIDDEN), SDL_DestroyWindow);
    if (!target) throw std::runtime_error(SDL_GetError());
    app::Interaction interaction(target.get(), {-10'000, 5'000'000, 10'000, 5'010'000}, false, false, {}, 0, 0, false, {});
    Bench bench(size, interaction.view());
    bench.open();
    const auto route = [&](const SDL_Event& event) {
        const bool joins = interaction.navigating() && (event.type == SDL_FINGERDOWN || event.type == SDL_MOUSEBUTTONDOWN);
        auto action = app::Interaction::Action::none;
        if (joins || !bench.tool.handle(event, interaction.view())) action = interaction.handle(event);
        else if (bench.tool.capturing()) interaction.cancelGesture();
        bench.frame.view = interaction.view();
        bench.update();
        return action;
    };
    const auto touch = [&](Uint32 type, Point p, SDL_FingerID id = 1) { return route(finger(type, p, size, id)); };
    const auto camera = interaction.view();
    const auto grip = bench.grip(0);
    touch(SDL_FINGERDOWN, grip.center);
    touch(SDL_FINGERDOWN, {600, 60}, 2);
    touch(SDL_FINGERMOTION, {620, 90}, 2);
    touch(SDL_FINGERMOTION, {grip.center.x + 50, grip.center.y + 20});
    touch(SDL_FINGERDOWN, {500, 60}, 3);
    touch(SDL_FINGERMOTION, {400, 60}, 3);
    expect(touch(SDL_FINGERUP, {620, 90}, 2) == app::Interaction::Action::none &&
           touch(SDL_FINGERUP, {400, 60}, 3) == app::Interaction::Action::none, "An extra finger inspected the chart");
    touch(SDL_FINGERUP, {grip.center.x + 50, grip.center.y + 20});
    expect(interaction.view() == camera && !interaction.navigating(), "A grip drag moved the chart");
    expect(distance(bench.screen(0), {grip.position.x + 50, grip.position.y + 20}) < 0.01, "The grip did not follow");

    // Away from the grips the chart pans, pinches and inspects as before.
    const std::vector<GeoPoint> points(bench.tool.points().begin(), bench.tool.points().end());
    const auto before = bench.screen(1);
    touch(SDL_FINGERDOWN, {120, 40});
    expect(touch(SDL_FINGERMOTION, {160, 70}) == app::Interaction::Action::navigate, "The chart no longer pans");
    expect(distance(bench.screen(1), {before.x + 40, before.y + 30}) < 0.01, "Points are not fixed to the chart");
    // A second finger joins the map gesture even on a grip.
    const auto held = bench.grip(1).center;
    touch(SDL_FINGERDOWN, held, 2);
    expect(!bench.tool.capturing() && interaction.navigating(), "A grip stole a finger from a pinch");
    touch(SDL_FINGERMOTION, {held.x + 30, held.y}, 2);
    expect(interaction.view().metersPerPixel != camera.metersPerPixel, "The pinch did not zoom");
    touch(SDL_FINGERUP, held, 2);
    touch(SDL_FINGERUP, {160, 70});
    expect(std::ranges::equal(points, bench.tool.points()), "Navigation changed the measurement");
    touch(SDL_FINGERDOWN, {120, 40});
    expect(touch(SDL_FINGERUP, {121, 40}) == app::Interaction::Action::pick, "A tap no longer inspects the chart");

    using Interact = app::Interaction::Action;
    expect(route(key(SDLK_ESCAPE)) == Interact::none && !bench.tool.open(), "Escape did not close only the tool");
    expect(route(key(SDLK_ESCAPE, KMOD_NONE, true)) == Interact::none, "Holding Escape quit the viewer");
    expect(route(key(SDLK_ESCAPE)) == Interact::quit, "The next Escape does not quit");
    for (const auto modifier : {KMOD_CTRL, KMOD_ALT, KMOD_GUI, KMOD_SHIFT})
        expect(!bench.send(key(SDLK_m, Uint16(modifier))) && !bench.tool.open(), "A modified M opened the tool");
    expect(bench.send(key(SDLK_m, KMOD_CAPS)) && bench.tool.open(), "Caps Lock disabled M");
    expect(bench.send(key(SDLK_m, KMOD_NONE, true)) && bench.tool.open(), "Holding M toggled the tool again");
    expect(bench.send(key(SDLK_m)) && !bench.tool.open(), "M did not close the tool");
}

void testTilt() {
    for (const auto rotation : {0., 40.}) {
        // World scale with the top of the chart in view.
        Bench bench({1280, 800}, {{0, 9'000'000}, 25'000, rotation, 70});
        bench.open();
        const auto valid = [&] {
            return std::ranges::all_of(bench.tool.points(), [](GeoPoint p) {
                return std::isfinite(p.longitude) && std::abs(p.latitude) <= maximumLatitude + 1e-9;
            });
        };
        expect(bench.tool.points().size() == 2 && valid(), "New points are off a tilted chart");
        const auto start = bench.grip(0);
        expect(bench.touch(SDL_FINGERDOWN, start.center), "A tilted grip was not hit");
        const ChartCoordinates camera(bench.frame.view, bench.frame.size, bench.frame.size);
        auto last = bench.tool.points()[0];
        int beyond = 0;
        // Sweep all of the window, including space past the edge of the chart.
        for (double y = -50; y <= 850; y += 37) {
            for (double x = -50; x <= 1330; x += 53) {
                bench.touch(SDL_FINGERMOTION, {x, y});
                bench.update();
                const Point ring{std::clamp(start.position.x + x - start.center.x, 1., 1279.),
                                 std::clamp(start.position.y + y - start.center.y, 1., bench.tool.panel().south - 1)};
                const auto there = camera.projectedAtScreen(ring);
                const auto now = bench.tool.points()[0];
                expect(valid(), "A drag left the chart");
                if (std::abs(there.y) > worldWidth / 2) {
                    ++beyond;
                    expect(now == last, "A position past the Mercator limit moved the point");
                }
                last = now;
            }
        }
        expect(beyond > 20, "The sweep did not leave the chart");
        bench.touch(SDL_FINGERUP, {640, -40});
        expect(bench.tool.points()[0] == last, "Releasing past the chart moved the point");
        const auto grip = bench.grip(1);
        bench.move(1, {grip.position.x + 45, grip.position.y + 10});
        expect(distance(bench.screen(1), {grip.position.x + 45, grip.position.y + 10}) < 0.01,
               "A tilted drag is not under the finger");
    }
}

void testLegs() {
    for (const auto size : sizes) {
        Bench bench(size);
        bench.open();
        const auto total = [&] {
            double sum = 0;
            for (std::size_t i = 1; i < bench.tool.points().size(); ++i)
                sum += geodesicInverse(bench.tool.points()[i - 1], bench.tool.points()[i]).distanceMetres;
            return sum;
        };
        bench.tap(Action::undo);
        expect(bench.tool.points().size() == 2, "Undo went below two points");
        const auto shows = [&](const std::string& start) {
            return std::ranges::any_of(bench.tool.rows(), [&](const std::string& row) { return row.starts_with(start); });
        };
        expect(!shows("Total"), "One leg has a total");
        for (std::size_t count = 3; count <= MeasureTool::maximumPoints; ++count) {
            bench.tap(Action::add);
            expect(bench.tool.points().size() == count && bench.tool.active() == count - 1 && bench.tool.legs().size() == count - 1,
                   "Add did not append an active point");
            const auto added = bench.grip(count - 1);
            expect(Bounds{0, 0, size.x, bench.tool.panel().south}.contains(gripArea(added)), "Add placed a point out of reach");
            // Later grips have to overlap in the small window.
            if (count > (size.x < 400 ? 5 : 12)) continue;
            for (const auto& other : bench.tool.grips())
                expect(other.point == added.point || distance(other.center, added.center) >= MeasureTool::gripSize,
                       "Add placed a grip on another one");
        }
        expect(std::abs(bench.tool.totalMetres() - total()) < 1e-6 &&
               shows("Total  " + MeasureTool::distanceText(total())), "The total does not add up");
        expect(shows("AE–AF  " + MeasureTool::distanceText(bench.tool.legs().back().route.distanceMetres)),
               "The leg to the active point is not shown");
        const auto overlays = bench.chartIds.size(), controls = bench.uiIds.size();
        expect(overlays == 2 * (MeasureTool::maximumPoints - 1), "A leg is not drawn");
        bench.tap(Action::add);
        expect(bench.tool.points().size() == MeasureTool::maximumPoints, "Add went past the limit");
        // Pick a leg in the middle.
        const auto first = bench.grip(0).center;
        bench.touch(SDL_FINGERDOWN, first);
        bench.touch(SDL_FINGERUP, first);
        bench.update();
        if (bench.tool.active() == 0) expect(shows("A–B  "), "The first point does not show its leg");
        const auto points = bench.tool.points().size();
        bench.tap(Action::undo);
        expect(bench.tool.points().size() == points - 1 && bench.chartIds.size() == overlays - 2 && bench.uiIds.size() < controls,
               "Undo left stale overlays");
        while (bench.tool.points().size() > 2) bench.tap(Action::undo);
        expect(bench.chartIds.size() == 2 && bench.tool.active() < 2, "Undo left overlays of removed legs");
        bench.tap(Action::add);
        bench.tap(Action::clear);
        expect(bench.chartIds.size() == 2 && bench.tool.points().size() == 2, "Clear left an extra leg");
        bench.tap(Action::close);
        expect(bench.chartIds.empty() && bench.chartScene.draws().empty(), "Close left the line on the chart");
    }
}

void testText() {
    expect(MeasureTool::distanceText(0) == "0 m" && MeasureTool::distanceText(184.6) == "185 m" &&
           MeasureTool::distanceText(185.3) == "0.10 NM" && MeasureTool::distanceText(1852 * 9.5) == "9.50 NM" &&
           MeasureTool::distanceText(1852 * 2923.94) == "2923.9 NM", "Distances use the wrong unit or precision");
    // A host can change the unit while the ruler is open.
    {
        using chart_api::chart::DistanceUnit;
        const auto reads = [](DistanceUnit unit, double metres) {
            chart_api::chart::setDistanceUnit(unit);
            return MeasureTool::distanceText(metres);
        };
        expect(reads(DistanceUnit::kilometres, 999) == "999 m" && reads(DistanceUnit::kilometres, 1000) == "1.00 km" &&
               reads(DistanceUnit::kilometres, 184'640) == "184.6 km" && reads(DistanceUnit::statuteMiles, 100) == "328 ft" &&
               reads(DistanceUnit::statuteMiles, 1609.344) == "1.00 mi" && reads(DistanceUnit::nauticalMiles, 1852) == "1.00 NM",
               "Other distance units read wrong");
        Bench bench({800, 480}, {toProjected({-41, 40}), 8'000, 0, 0});
        bench.measure({-45, 40}, {-40, 40});
        const std::string miles = bench.tool.rows()[0];
        expect(!bench.tool.draw(), "An unchanged ruler is drawn again");
        chart_api::chart::setDistanceUnit(DistanceUnit::kilometres);
        bench.tool.layout(bench.frame);
        expect(miles.ends_with(" NM") && bench.tool.rows()[0].ends_with(" km") && bench.tool.draw(),
               "An open ruler kept the old unit");
        chart_api::chart::setDistanceUnit(DistanceUnit::nauticalMiles);
    }
    expect(MeasureTool::bearingText(69.954) == "070.0°" && MeasureTool::bearingText(359.97) == "000.0°" &&
           MeasureTool::bearingText(302.84) == "302.8°", "A bearing is not three digits");
    expect(MeasureTool::pointName(0) == "A" && MeasureTool::pointName(25) == "Z" && MeasureTool::pointName(26) == "AA" &&
           MeasureTool::pointName(31) == "AF", "Points have the wrong names");

    Bench atlantic({1280, 800}, {toProjected({-41, 40}), 8'000, 0, 0});
    atlantic.measure({-73.80, 40.45}, {-9.35, 38.66});
    const auto rows = atlantic.tool.rows();
    expect(rows.size() == 3 && rows[0] == "2923.9 NM" && rows[1] == "Initial 070.0°T  ·  Arriving 113.7°T" &&
           rows[2] == "Constant heading  +68.6 NM  (+2.3%)", "New York to Lisbon reads wrong");
    // Arabic must not reorder the sign, number and unit.
    ui::selectLanguage("ar");
    atlantic.update();
    expect(atlantic.tool.rows()[2].ends_with("  \u2066+68.6 NM  (+2.3%)\u2069"), "Right-to-left text scrambles a distance");
    ui::selectLanguage("en");
    // Every row and button fits a narrow panel too.
    Bench narrow({320, 480}, {toProjected({-41, 40}), 32'000, 0, 0});
    narrow.measure({-73.80, 40.45}, {-9.35, 38.66});
    expect(narrow.tool.rows().size() == 3 && narrow.tool.panel().east - narrow.tool.panel().west <= 320,
           "A narrow window lost part of the result");

    Bench harbor({1280, 800}, {toProjected({-74.02, 40.68}), 2, 0, 0});
    harbor.open();
    expect(harbor.tool.rows().size() == 2, "A short distance compares a constant heading");
    harbor.move(1, harbor.grip(0).position);
    const auto same = harbor.tool.rows();
    expect(same.size() == 1 && same[0] == "0 m", "Identical points still have a bearing");
    expect(harbor.uiIds.size() && harbor.tool.legs()[0].route.distanceMetres < 0.1, "Points do not coincide");
    // Exactly identical points have no line. The next change draws it again.
    MeasureTool::Frame frame = harbor.frame;
    harbor.move(1, {900, 200});
    expect(harbor.chartIds.size() == 2 && harbor.frame == frame, "The line did not return");
}

// Furthest visible part of a leg from the line actually drawn.
double drawnGap(const Bench& bench, OverlayId line, std::size_t& visible) {
    const auto size = bench.frame.size;
    const ChartCoordinates camera(bench.frame.view, size, size);
    std::vector<Point> drawn;
    for (const auto& draw : bench.chartScene.draws()) {
        if (draw.id != line) continue;
        for (const auto& v : draw.vertices) drawn.push_back({v.x + draw.translation.x, v.y + draw.translation.y});
    }
    double worst = 0;
    visible = 0;
    const auto& leg = bench.tool.legs()[0];
    for (int i = 0; i <= 2'000; ++i) {
        const auto position = geodesicDirect(leg.from, leg.route.initialBearingDegrees, leg.route.distanceMetres * i / 2'000);
        const auto p = camera.screenAtGeo(position);
        // Pieces are up to 1/256 of the world wide. Half of one can be missing at the seam.
        if (p.x < 4 || p.x > size.x - 4 || p.y < 0 || p.y > size.y) continue;
        ++visible;
        auto nearest = std::numeric_limits<double>::infinity();
        for (const auto& q : drawn) nearest = std::min(nearest, distance(p, q));
        worst = std::max(worst, nearest);
    }
    return worst;
}

void testAntimeridian() {
    constexpr Point size{1280, 700};
    const auto worldScale = worldWidth / size.x;
    const GeoPoint california{-122.60, 37.80}, tokyo{139.75, 35.20};
    for (const auto& [from, to] : {std::pair{california, tokyo}, std::pair{tokyo, california}}) {
        // Centre the Pacific to place the points, then pan both ways across 180 degrees.
        Bench bench(size, {toProjected({-170, 20}), worldScale, 0, 0});
        bench.measure(from, to);
        expect(std::abs(bench.tool.legs()[0].route.distanceMetres / 1852 - 4482.7) < 30, "The Pacific points were not placed");
        const auto line = *bench.chartIds.rbegin();
        const auto overlays = bench.chartIds;
        for (const double centre : {-170., -120., -60., 0., 60., 120., 170., 179.9, 180., 190., 240., 300., 360.,
                                    300., 200., 180., 100., 0., -100., -179.9, -180., -260., -360.}) {
            bench.frame.view.center = toProjected({centre, 20});
            bench.update();
            std::size_t visible{};
            const auto gap = drawnGap(bench, line, visible);
            expect(visible > 1'900, "The Pacific route is not in a world view");
            // Two vertices of a stroke lie half its width from the path.
            expect(gap < 5, "The Pacific route has a gap of " + std::to_string(gap) + " px at " + std::to_string(centre));
            // Nothing may cross the chart to join the two sides.
            for (const auto& draw : bench.chartScene.draws()) {
                if (draw.id != line) continue;
                for (std::size_t i = 0; i + 2 < draw.vertices.size(); i += 3) {
                    const auto [low, high] = std::minmax({draw.vertices[i].x, draw.vertices[i + 1].x, draw.vertices[i + 2].x});
                    expect(high - low < 12, "A segment crosses the chart to the other side of 180 degrees");
                }
            }
            expect(bench.chartIds == overlays, "Panning changed the overlay ids");
        }
        // At a closer scale the route enters from the other side of the seam.
        for (const auto metresPerPixel : {5'000., 200., 5.}) {
            for (const auto centre : {179.99, -179.99}) {
                const auto route = bench.tool.legs()[0];
                // Find the crossing by bisection.
                double low = 0, high = 1;
                const auto side = [&](double at) {
                    return geodesicDirect(route.from, route.route.initialBearingDegrees, route.route.distanceMetres * at).longitude < 0;
                };
                const bool west = side(0);
                for (int i = 0; i < 60; ++i) (side((low + high) / 2) == west ? low : high) = (low + high) / 2;
                const auto crossing = geodesicDirect(route.from, route.route.initialBearingDegrees, route.route.distanceMetres * low);
                bench.frame.view = {toProjected({centre, crossing.latitude}), metresPerPixel, 0, 0};
                if (metresPerPixel < 100) bench.frame.view.center = toProjected({std::copysign(180., centre), crossing.latitude});
                bench.update();
                const ChartCoordinates camera(bench.frame.view, size, size);
                const auto p = camera.screenAtGeo(crossing);
                double nearest = std::numeric_limits<double>::infinity();
                for (const auto& draw : bench.chartScene.draws()) {
                    if (draw.id != line) continue;
                    for (std::size_t i = 0; i + 2 < draw.vertices.size(); i += 3) {
                        Bounds box;
                        for (std::size_t j = 0; j < 3; ++j)
                            box.include({draw.vertices[i + j].x + draw.translation.x, draw.vertices[i + j].y + draw.translation.y});
                        const Point away{std::max({box.west - p.x, p.x - box.east, 0.}), std::max({box.south - p.y, p.y - box.north, 0.})};
                        nearest = std::min(nearest, std::hypot(away.x, away.y));
                    }
                }
                expect(nearest < 1, "The route is not drawn across 180 degrees at close range");
            }
        }
        // Panning within the refined area reuses the line. Scale, size and palette rebuild it.
        const auto rebuilds = [&](auto change) {
            change();
            bench.tool.layout(bench.frame);
            auto drawing = bench.tool.draw();
            const bool result = drawing && !drawing->chart.upsert.empty();
            bench.tool.presented({});
            return result;
        };
        auto& view = bench.frame.view;
        expect(!rebuilds([&] { view.center.x += 40 * view.metersPerPixel; }) &&
               !rebuilds([&] { view.metersPerPixel *= 0.9; }) && !rebuilds([&] { view.rotation = 5; }),
               "A small camera change rebuilt the line");
        expect(rebuilds([&] { view.metersPerPixel *= 0.5; }) && rebuilds([&] { view.center.x += 3'000 * view.metersPerPixel; }) &&
               rebuilds([&] { view.metersPerPixel *= 4; }) && rebuilds([&] { bench.frame.palette = ChartPalette::night; }),
               "A large change kept the old line");
    }
}

void testUndrawnGrip() {
    Bench bench({1280, 800});
    bench.open();
    const auto center = bench.grip(0).center;
    const std::vector<OverlayId> unavailable(bench.uiIds.begin(), bench.uiIds.end());
    bench.tool.presented(unavailable);
    expect(!bench.touch(SDL_FINGERDOWN, center) && !bench.tool.capturing(), "A grip that was not drawn took a press");
    bench.tool.presented({});
    expect(bench.touch(SDL_FINGERDOWN, center) && bench.touch(SDL_FINGERUP, center), "A drawn grip missed a press");
}

void testGpsDetails() {
    constexpr double geographyEast = 290;
    for (const Point size : {Point{320, 240}, Point{540, 320}, Point{800, 240}, Point{800, 480}, Point{1280, 800}}) {
        const app::NavigationLayout box(size.x, true, true);
        const Bounds ruler{box.right - 48, box.rulerTop(), box.right, box.rulerTop() + 48};
        const auto place = box.details(ruler, size.y - 36 - 56 - 16, 2); // Above the status bar and piano.
        for (std::size_t row = 0; row < 2; ++row) {
            const auto y = place.y + app::NavigationLayout::Details::spacing * double(row);
            const Bounds area{place.x - 3, y - app::NavigationLayout::Details::halfHeight, place.x + place.width,
                              y + app::NavigationLayout::Details::halfHeight};
            expect(!area.intersects(ruler) && !area.intersects({box.left, box.top, box.right, box.top + 70}) &&
                   !area.intersects({box.right - 190, box.unitsTop(), box.right, box.unitsTop() + 36}),
                   "GPS details cover another control");
            expect(size.x < 540 || area.west >= geographyEast, "GPS details reach under the geography panel");
            expect(area.west >= 0 && place.width >= 150, "GPS details are cut off");
        }
    }
    // Without a button in the way they keep their usual place.
    const app::NavigationLayout box(800, true, true);
    expect(box.details({}, 700, 5).y == box.unitsTop() + 50 && box.details({}, 700, 5).width == 220,
           "GPS details moved without a ruler button");
}

void testRejectedLine() {
    Bench bench({1280, 800});
    bench.open();
    const auto resources = std::make_shared<ResourceManager>(ResourceBudgets{.cpuBytes = 8 << 20, .temporaryBytes = 1 << 20});
    OverlayScene scene(resources);
    bool again{};
    const auto attempt = [&] {
        bench.tool.layout(bench.frame);
        auto drawing = bench.tool.draw();
        expect(drawing && drawing->chart.upsert.size() == 2, "The line was not sent again");
        const auto rejected = scene.apply(std::move(drawing->chart)).rejected;
        if (!rejected.empty()) {
            const auto removed = bench.tool.reject(rejected);
            expect(removed.upsert.empty() && removed.remove.size() == 2, "A rejected line left its old route");
            scene.apply(removed);
        }
        again = bench.tool.presented({});
        const auto view = bench.frame.view;
        scene.project(ChartCoordinates(view, bench.frame.size, bench.frame.size), view, bench.frame.size, {}, 0);
        scene.present();
        return rejected.empty();
    };
    // A new palette redraws the line on the same points.
    bench.frame.palette = ChartPalette::dusk;
    expect(attempt() && scene.draws().size() == 2, "The line was not drawn");

    // Leave no memory for another line, then move a point.
    std::vector<ResourceReservation> held;
    const auto exhaust = [&] {
        for (std::size_t bytes = 8 << 20; bytes >= 16; bytes /= 2)
            while (auto charge = resources->tryReserve(ResourceKind::overlayGeometry, bytes, Priority::criticalOverlay))
                held.push_back(std::move(*charge));
    };
    const auto movePoint = [&] {
        const auto center = bench.grip(0).center;
        bench.touch(SDL_FINGERDOWN, center);
        bench.touch(SDL_FINGERMOTION, {center.x + 40, center.y + 30});
        bench.touch(SDL_FINGERUP, {center.x + 40, center.y + 30});
    };
    exhaust();
    movePoint();
    expect(!attempt() && scene.draws().empty(), "The old route stayed beside the new distance");
    expect(again, "Nothing asked for the frame that can bring the line back");
    expect(attempt() && !again && scene.draws().size() == 2, "Removing the old route did not make room for the line");

    // Without that room the tool must not ask for frame after frame.
    exhaust();
    movePoint();
    expect(!attempt() && again, "A second rejection did not ask for another frame");
    exhaust();
    expect(!attempt() && !again, "The tool keeps asking for frames without memory");
    held.clear();
    expect(attempt() && scene.draws().size() == 2, "The line did not return with free memory");
    bench.tool.layout(bench.frame);
    expect(!again && !bench.tool.draw(), "An accepted line was drawn again");
}

} // namespace

int main() {
    try {
        ui::selectLanguage("en");
        testOpening();
        testStart();
        testGrips();
        testDragging();
        testChartNavigation();
        testTilt();
        testLegs();
        testText();
        testAntimeridian();
        testRejectedLine();
        testUndrawnGrip();
        testGpsDetails();
        std::cout << "Measuring grips, panel, legs, navigation and antimeridian passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
