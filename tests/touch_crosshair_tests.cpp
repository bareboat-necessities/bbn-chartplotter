/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "ui/touch_crosshair.hpp"
#include "render/overlay_scene.hpp"

#include <SDL.h>

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {

void expect(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

SDL_Event finger(Uint32 type, Sint64 id, chart::Point position, chart::Point size) {
    SDL_Event event{};
    event.type = type;
    event.tfinger.type = type;
    event.tfinger.touchId = 1;
    event.tfinger.fingerId = id;
    event.tfinger.x = static_cast<float>(position.x / size.x);
    event.tfinger.y = static_cast<float>(position.y / size.y);
    return event;
}

void layoutAndPointers() {
    using namespace chart;
    for (const auto size : {Point{160, 160}, Point{800, 600}, Point{1280, 800}}) {
        const CrosshairLayout layout(size);
        expect(layout.center == Point{size.x / 2, size.y / 2}, "Reticle moved with the details panel");
        expect(layout.inspect.north - layout.inspect.south >= 44 &&
               layout.next.north - layout.next.south >= 44, "Touch buttons became too short");
        expect(layout.hit(layout.inspect.center(), false) == CrosshairButton::inspect &&
               layout.hit(layout.next.center(), false) == CrosshairButton::next,
               "Displayed touch rectangles do not match their hit areas");
        expect(layout.hit(layout.close.center(), true) == CrosshairButton::close,
               "Details panel close control is unreachable");
        expect(layout.close.east - layout.close.west >= 44 &&
               layout.previousPage.north - layout.previousPage.south >= 44,
               "Details paging buttons became too small");
        expect(layout.columns > 0 && layout.rows > 0, "Small viewport produced an empty details page");
        if (size.y >= 240) {
            expect(layout.panel.north < size.y - 96,
                   "Details paging controls overlap the toolbar target summary");
        }
    }
    const CrosshairLayout inset({800, 600}, 36);
    expect(inset.center == Point{400, 300} && inset.inspect.north == 556 &&
           !inset.blocks({400, 570}, false), "Status inset moved the pick or covered the bar");
    CrosshairPointer toolbar;
    toolbar.handle(finger(SDL_FINGERDOWN, 1, inset.inspect.center(), inset.size), inset, false);
    expect(toolbar.handle(finger(SDL_FINGERUP, 1, inset.inspect.center(), inset.size), inset, false).activated ==
           CrosshairButton::inspect, "Touch hit regions lost the status inset");
    const CrosshairLayout small({160, 160}, 58);
    expect(small.detailsCoverToolbar() && small.previousPage.south >= small.panel.south + 40 &&
           small.close.north < small.bottom && small.hit(small.close.center(), true) == CrosshairButton::close &&
           small.hit(small.inspect.center(), true) != CrosshairButton::inspect,
           "Short window overlapped object details, toolbar or expanded status");
    TouchCrosshair cursor(true);
    cursor.setViewport({160, 160}, 108);
    expect(!cursor.visible() && !cursor.waiting(), "Safety error left an unusable toolbar");
    cursor.setViewport({160, 160}, 36);
    expect(cursor.visible() && cursor.waiting(), "Closing the editor did not restore the cursor");
    const CrosshairLayout layout({800, 600});
    CrosshairPointer pointer;
    auto result = pointer.handle(finger(SDL_FINGERDOWN, 7, layout.inspect.center(), layout.size), layout, false);
    expect(result.consumed && result.activated == CrosshairButton::none, "Touch-down leaked to chart navigation");
    result = pointer.handle(finger(SDL_FINGERUP, 7, layout.inspect.center(), layout.size), layout, false);
    expect(result.consumed && result.activated == CrosshairButton::inspect, "Single touch did not activate Inspect");

    pointer.handle(finger(SDL_FINGERDOWN, 7, layout.inspect.center(), layout.size), layout, false);
    expect(pointer.handle(finger(SDL_FINGERDOWN, 8, layout.center, layout.size), layout, false).consumed,
           "Second finger leaked into chart pinch while a toolbar finger was captured");
    result = pointer.handle(finger(SDL_FINGERUP, 7, layout.inspect.center(), layout.size), layout, false);
    expect(result.consumed && result.activated == CrosshairButton::none, "Multitouch accidentally activated a button");
    expect(pointer.handle(finger(SDL_FINGERMOTION, 8, {500, 250}, layout.size), layout, false).consumed,
           "Remaining finger was released to navigation too soon");
    expect(pointer.handle(finger(SDL_FINGERUP, 8, {500, 250}, layout.size), layout, false).consumed,
           "Remaining finger-up leaked after captured finger lifted");
    expect(!pointer.handle(finger(SDL_FINGERDOWN, 9, layout.center, layout.size), layout, false).consumed,
           "Ordinary chart pan was intercepted");

    pointer.handle(finger(SDL_FINGERDOWN, 7, layout.inspect.center(), layout.size), layout, false);
    pointer.handle(finger(SDL_FINGERMOTION, 7, layout.center, layout.size), layout, false);
    result = pointer.handle(finger(SDL_FINGERUP, 7, layout.inspect.center(), layout.size), layout, false);
    expect(result.activated == CrosshairButton::none, "Drag away and back triggered an accidental inspection");
    pointer.reset();
    SDL_Event synthetic{};
    synthetic.type = SDL_MOUSEBUTTONDOWN;
    synthetic.button.which = SDL_TOUCH_MOUSEID;
    synthetic.button.button = SDL_BUTTON_LEFT;
    synthetic.button.x = 100;
    synthetic.button.y = 570;
    expect(!pointer.handle(synthetic, layout, false).consumed, "Synthetic touch mouse event activated twice");
}

void pagination() {
    using namespace chart;
    const std::string note = "NOAA NOTE\nCafé – 航路\nKeep clear of the submerged wreck.\nEND";
    auto first = crosshairTextPage(note, 14, 2, 0);
    expect(first.pages >= 3 && first.lines.size() == 2 && first.lines[1] == "Café – 航路",
           "UTF-8 or an explicit text line was damaged");
    const auto last = crosshairTextPage(note, 14, 2, std::numeric_limits<std::size_t>::max());
    expect(last.page + 1 == last.pages && last.lines.back() == "END", "Last page lost the end of a note");
    const auto wide = crosshairTextPage("航路航路航路航路", 6, 2, 0);
    expect(wide.lines[0] == "航路航" && wide.lines[1] == "路航路", "Wrapping split a UTF-8 character");
    const auto mixed = crosshairTextPage("A港湾부산上海", 5, 3, 0);
    expect(mixed.lines == std::vector<std::string>{"A港湾", "부산", "上海"},
           "Wide inspection characters were squeezed into Latin-width columns");
    const auto narrow = crosshairTextPage("か\u3099港", 1, 2, 0);
    expect(narrow.lines == std::vector<std::string>{"か\u3099", "港"},
           "A combining mark was separated from its kana at a line break");
    const auto empty = crosshairTextPage({}, 0, 0, 99);
    expect(empty.pages == 1 && empty.page == 0 && empty.lines.empty(), "Empty document paging was invalid");
    const auto huge = crosshairTextPage(std::string(128 * 1024, 'W'), 20, 8, 100);
    expect(huge.lines.size() == 8 && huge.pages > 800, "Large note was dropped or all pages were allocated");
}

void unavailableControls() {
    using namespace chart;
    const TouchCrosshair enabled(true), disabled(false);
    expect(enabled.waiting() && !enabled.controlsReady(),
           "Touch controls were active before their first successful presentation");
    expect(!disabled.waiting() && !disabled.controlsReady(),
           "Disabled touch controls requested presentation retries");

    const CrosshairLayout layout({800, 600});
    CrosshairPointer pointer;
    const auto inspect = layout.inspect.center();
    auto result = pointer.handle(finger(SDL_FINGERDOWN, 7, inspect, layout.size), layout, false, true);
    expect(result.consumed, "The ready toolbar did not capture its touch");
    // A failed presentation cancels the command without handing either finger
    // back to navigation while that captured gesture is still in progress.
    pointer.cancelActivation();
    expect(pointer.handle(finger(SDL_FINGERDOWN, 8, layout.center, layout.size), layout, false, false).consumed,
           "Memory pressure released a second captured finger to navigation");
    result = pointer.handle(finger(SDL_FINGERUP, 7, inspect, layout.size), layout, false, false);
    expect(result.consumed && result.activated == CrosshairButton::none,
           "An unavailable label allowed its captured touch to activate");
    expect(pointer.handle(finger(SDL_FINGERMOTION, 8, layout.center, layout.size), layout, false, true).consumed,
           "Recovery prematurely released the remaining captured finger");
    result = pointer.handle(finger(SDL_FINGERUP, 8, inspect, layout.size), layout, false, true);
    expect(result.consumed && result.activated == CrosshairButton::none,
           "A cancelled touch activated when labels recovered");

    result = pointer.handle(finger(SDL_FINGERDOWN, 9, inspect, layout.size), layout, false, false);
    expect(result.consumed && result.activated == CrosshairButton::none,
           "An unavailable control leaked its touch-down to navigation");
    result = pointer.handle(finger(SDL_FINGERUP, 9, inspect, layout.size), layout, false, true);
    expect(result.consumed && result.activated == CrosshairButton::none,
           "A press begun without a label became a deferred action after recovery");
    pointer.handle(finger(SDL_FINGERDOWN, 10, inspect, layout.size), layout, false, true);
    result = pointer.handle(finger(SDL_FINGERUP, 10, inspect, layout.size), layout, false, true);
    expect(result.consumed && result.activated == CrosshairButton::inspect,
           "A fresh touch remained disabled after label recovery");

    SDL_Event mouse{};
    mouse.type = SDL_MOUSEBUTTONDOWN;
    mouse.button.type = SDL_MOUSEBUTTONDOWN;
    mouse.button.button = SDL_BUTTON_LEFT;
    mouse.button.x = static_cast<int>(inspect.x);
    mouse.button.y = static_cast<int>(inspect.y);
    expect(pointer.handle(mouse, layout, false, false).consumed,
           "Unavailable mouse control did not capture the pointer sequence");
    mouse.type = mouse.button.type = SDL_MOUSEBUTTONUP;
    result = pointer.handle(mouse, layout, false, true);
    expect(result.consumed && result.activated == CrosshairButton::none,
           "Mouse-up after recovery activated a press begun without a label");
}

void fixedScreenGeometry() {
    using namespace chart;
    OverlayScene scene;
    const Point size{800, 600};
    const OverlayPolicy ui{.pickable = false, .zOrder = 100};
    const auto result = scene.apply({{
        {1, OverlayScreenPath{{{380, 300}, {420, 300}}, false}, {color(255, 255, 255), 0, 2}, ui},
        {2, OverlayScreenPath{{{10, 500}, {300, 500}, {300, 560}, {10, 560}}, true},
            {color(200, 200, 200), color(20, 20, 20), 1}, ui},
        {3, OverlayAnnotation{{20, 530}, std::string(80, 'W'), true, 260}, {color(255, 255, 255), 0, 1, 15}, ui}
    }, {}});
    expect(result.rejected.empty(), "Simple UI overlays were rejected");
    const View initial{{100, 200}, 20, 0, 0};
    scene.project(ChartCoordinates(initial, size, {1600, 1200}), initial, size, {}, 0);
    expect(scene.draws().size() == 3, "Screen overlays were culled as geographic objects");
    const auto before = scene.rebuiltMeshes();
    auto bounds = scene.draws()[0].bounds;
    for (const auto& draw : scene.draws()) if (draw.id == 3) {
        expect(draw.bounds.west >= 19.9 && draw.bounds.east <= 280.1,
               "Wide text escaped its bounded details panel width");
    }
    scene.present();
    expect(scene.pickPresented({400, 300}, 5).empty(), "Reticle incorrectly became a picked chart object");
    const View moved{{300000, 900000}, 350, 125, 76};
    scene.project(ChartCoordinates(moved, size, {1600, 1200}), moved, size, {}, 0);
    expect(scene.rebuiltMeshes() == before, "Camera move rebuilt fixed UI geometry");
    const auto after = scene.draws()[0].bounds;
    expect(bounds.west == after.west && bounds.east == after.east && bounds.south == after.south &&
           bounds.north == after.north, "Rotation or tilt moved a screen-space reticle");
    scene.project(ChartCoordinates(moved, size, {2400, 1500}), moved, size, {}, 0);
    expect(scene.rebuiltMeshes() == before + 2,
           "A framebuffer scale change did not refresh the screen text and stroke masks");
    const auto dpiBounds = scene.draws()[0].bounds;
    expect(std::abs(bounds.center().x - dpiBounds.center().x) < 1 &&
           std::abs(bounds.center().y - dpiBounds.center().y) < 1,
           "HiDPI refresh moved the screen-space reticle");
}

} // namespace

int main() {
    try {
        layoutAndPointers();
        pagination();
        unavailableControls();
        fixedScreenGeometry();
        std::cout << "Touch crosshair layout, capture, paging and screen geometry passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
