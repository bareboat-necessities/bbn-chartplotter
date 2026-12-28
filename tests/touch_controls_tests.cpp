/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/window_scale.hpp"
#include "ui_widgets/touch_controls.hpp"
#include "ui/setup/pack_controls.hpp"

#include <SDL.h>

#include <iostream>
#include <map>
#include <stdexcept>
#include <string>

namespace {
using namespace chart;
using widgets::TouchControls;

void expect(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

constexpr Point phones[]{{320, 568}, {360, 640}, {360, 720}, {430, 932}, {568, 320}, {640, 360}, {844, 390}};
constexpr double statusBar = 36, piano = 56;

// One finger on the controls, with the texts they last painted.
struct Screen {
    TouchControls controls;
    TouchControls::Frame frame;
    std::map<std::string, Point> texts;

    explicit Screen(Point size, double buttonScale = 1) {
        const bool narrow = size.x < 490;
        frame = {.size = size, .top = narrow ? 236. : 186., .bottom = size.y - statusBar - piano,
                 .sheetBottom = size.y - statusBar, .buttonScale = buttonScale, .allow = true, .zoom = true};
        for (int i = 0; i < 20; ++i)
            frame.tiles.push_back({.key = SDL_Keycode(SDLK_a + i), .modifiers = Uint16(i % 2 ? KMOD_LCTRL : 0),
                                   .title = "Tile " + std::to_string(i), .value = i % 3 ? "Shown" : "",
                                   .enabled = i != 4, .stay = i == 5});
        paint();
    }
    void paint() {
        controls.layout(frame);
        if (const auto batch = controls.draw()) {
            texts.clear();
            for (const auto& drawing : batch->upsert) {
                expect(drawing.id > 0, "Missing overlay id");
                if (const auto* path = std::get_if<OverlayScreenPath>(&drawing.geometry)) {
                    for (const auto& p : path->points)
                        expect(p.x >= 0 && p.x <= frame.size.x && p.y >= 0 && p.y <= frame.size.y,
                               "A touch control left the screen");
                } else if (const auto* text = std::get_if<OverlayAnnotation>(&drawing.geometry)) {
                    texts[text->text] = text->position;
                }
            }
        }
        controls.presented({});
    }
    bool send(Uint32 type, Point at, SDL_FingerID id = 1, bool mapGesture = false) {
        SDL_Event event{};
        event.type = type;
        event.tfinger.touchId = 1;
        event.tfinger.fingerId = id;
        event.tfinger.x = float(at.x / frame.size.x);
        event.tfinger.y = float(at.y / frame.size.y);
        return controls.handle(event, mapGesture);
    }
    bool tap(Point at) {
        const bool down = send(SDL_FINGERDOWN, at);
        expect(send(SDL_FINGERUP, at) == down, "A tap was split between the controls and the chart");
        paint();
        return down;
    }
    void tap(const std::string& text) {
        expect(texts.contains(text), "Not on screen: " + text);
        expect(tap(texts.at(text)), "Ignored a tap on " + text);
    }
    // The menu button is in the lower right corner of the group.
    Point menu() const { return {controls.buttons().east - 24, controls.buttons().north - 24}; }
};

void chartButtons() {
    for (const auto size : phones) {
        const auto name = std::to_string(int(size.x)) + "x" + std::to_string(int(size.y));
        Screen screen(size);
        const auto area = screen.controls.buttons();
        const bool column = area.north - area.south > area.east - area.west;
        expect(std::max(area.north - area.south, area.east - area.west) == 3 * TouchControls::buttonSize + 16,
               "Missing touch buttons at " + name);
        expect(area.north <= screen.frame.bottom, "Touch buttons cover the lower controls at " + name);
        const auto step = TouchControls::buttonSize + 8;
        const auto at = [&](int index) {
            const auto menu = screen.menu();
            return column ? Point{menu.x, menu.y - index * step} : Point{menu.x - index * step, menu.y};
        };
        for (const auto& [index, key] : {std::pair{1, SDLK_MINUS}, std::pair{2, SDLK_PLUS}}) {
            expect(screen.tap(at(index)), "Zoom button did not take the finger at " + name);
            const auto typed = screen.controls.takeInput();
            expect(typed && typed->type == SDL_KEYDOWN && typed->key.keysym.sym == key && !screen.controls.takeInput(),
                   "Zoom button typed the wrong key at " + name);
        }
        expect(!screen.tap(Point{size.x / 4, screen.frame.top}), "Touch controls took a tap on the chart");
    }
}

void buttonScale() {
    for (const auto size : phones) {
        for (const auto scale : {.5, 1., 1.5, 4.}) {
            Screen screen(size, scale);
            const auto side = TouchControls::buttonSide(size, scale);
            expect(scale > 1 ? side >= TouchControls::buttonSize && side <= TouchControls::buttonSize * scale :
                   side == TouchControls::buttonSize * scale, "Wrong size of the touch buttons");
            const auto area = screen.controls.buttons();
            // The shortest windows have them beside the ruler instead of below it.
            const bool below = screen.frame.bottom - screen.frame.top >= side + 8;
            expect(area.west >= 0 && area.north <= screen.frame.bottom && area.east <= size.x &&
                   area.south >= (below ? screen.frame.top : 0), "Large touch buttons leave the chart");
            const Point last{area.east - side / 2, area.north - side / 2};
            expect(screen.tap(last) && screen.controls.menuOpen(), "The scaled menu button did not open");
            for (const auto& tile : screen.frame.tiles)
                expect(screen.texts.contains(tile.title), "A menu tile is missing with scaled buttons");
        }
    }
}

void buttonRows() {
    // Fractional sizes must not turn a row into a column.
    int rows = 0;
    for (double height = 240; height < 420; height += 3) {
        const Point size{560, height};
        for (const auto scale : {.7, .9, 1.05, 1.15, 1.3}) {
            const Screen screen(size, scale);
            const auto area = screen.controls.buttons();
            if (!area.valid() || area.east - area.west <= area.north - area.south) continue;
            ++rows;
            const auto side = TouchControls::buttonSide(size, scale);
            for (int i = 0; i < 3; ++i) {
                Screen other(size, scale);
                const Point at{area.east - side / 2 - i * (side + 8), area.north - side / 2};
                expect(other.tap(at) && (i == 0 ? other.controls.menuOpen() : other.controls.takeInput().has_value()),
                       "A row of touch buttons is not where the panels expect it");
            }
        }
    }
    expect(rows > 100, "Too few rows of touch buttons");
}

void magnifiedMenu() {
    Screen screen({844, 390});
    expect(screen.tap(screen.menu()) && screen.controls.menuOpen(), "The menu did not open");
    screen.frame.size = {563, 260};
    screen.frame.bottom = 260 - statusBar - piano;
    screen.frame.sheetBottom = 260 - statusBar;
    screen.frame.magnification = 1.5;
    screen.paint();
    expect(screen.controls.menuOpen(), "A new magnification closed the menu");
    screen.tap("Tile 5");
    expect(screen.controls.takeInput() && screen.controls.menuOpen(), "The magnified menu ignores a tap");
    screen.frame.size = {600, 260};
    screen.paint();
    expect(!screen.controls.menuOpen(), "The menu survived a new window size");
}

void menu() {
    for (const auto size : phones) {
        Screen screen(size);
        expect(screen.tap(screen.menu()) && screen.controls.menuOpen(), "The menu did not open");
        for (const auto& tile : screen.frame.tiles)
            expect(screen.texts.contains(tile.title), "The menu lost " + tile.title);
        screen.tap("Tile 1");
        const auto typed = screen.controls.takeInput();
        expect(typed && typed->key.keysym.sym == SDLK_b && typed->key.keysym.mod == KMOD_LCTRL,
               "A tile typed the wrong shortcut");
        expect(!screen.controls.menuOpen(), "The menu stayed open over the panel it opened");

        screen.tap(screen.menu());
        screen.tap("Tile 4");
        expect(!screen.controls.takeInput() && screen.controls.menuOpen(), "A disabled tile worked");
        screen.tap("Tile 5");
        expect(screen.controls.takeInput() && screen.controls.menuOpen(), "A setting closed the menu");
        // Beside the menu, where there is room for a tap, or on the close button.
        if (size.y > 700) expect(screen.tap(Point{size.x / 2, 10}), "The tap that closes the menu reached the chart");
        else {
            SDL_Event escape{};
            escape.type = SDL_KEYDOWN;
            escape.key.keysym.sym = SDLK_ESCAPE;
            expect(screen.controls.handle(escape), "Escape skipped the menu");
        }
        expect(!screen.controls.menuOpen() && !screen.controls.takeInput(), "The menu did not close");
    }
    Screen quit({360, 720});
    quit.frame.tiles = {{.key = SDLK_UNKNOWN, .title = "Exit"}};
    quit.paint();
    quit.tap(quit.menu());
    quit.tap("Exit");
    const auto event = quit.controls.takeInput();
    expect(event && event->type == SDL_QUIT, "Exit did not quit");
}

void cancelledTaps() {
    Screen screen({360, 720});
    const auto menu = screen.menu();
    expect(screen.send(SDL_FINGERDOWN, menu) && screen.send(SDL_FINGERMOTION, {menu.x - 40, menu.y}) &&
           screen.send(SDL_FINGERUP, {menu.x - 40, menu.y}) && !screen.controls.menuOpen(),
           "Sliding off a button did not cancel it");
    expect(screen.send(SDL_FINGERDOWN, menu) && screen.send(SDL_FINGERMOTION, {menu.x - 6, menu.y + 5}) &&
           screen.send(SDL_FINGERUP, {menu.x - 6, menu.y + 5}) && screen.controls.menuOpen(),
           "A rolling fingertip cancelled the button");
    Screen pinch({360, 720});
    expect(!pinch.send(SDL_FINGERDOWN, pinch.menu(), 2, true), "A button stole the second finger of a pinch");
    pinch.send(SDL_FINGERUP, pinch.menu(), 2, true);
    expect(pinch.send(SDL_FINGERDOWN, pinch.menu()) && pinch.send(SDL_FINGERDOWN, {40, 300}, 2) &&
           pinch.send(SDL_FINGERUP, {40, 300}, 2) && pinch.send(SDL_FINGERUP, pinch.menu()) &&
           !pinch.controls.menuOpen(), "A second finger did not cancel the button");
    // The box under a finger can change between pressing and lifting.
    Screen moved({360, 720});
    moved.send(SDL_FINGERDOWN, moved.menu());
    const auto old = moved.menu();
    moved.frame.bottom -= 56;
    moved.paint();
    moved.send(SDL_FINGERUP, old);
    expect(!moved.controls.menuOpen(), "A button that moved away was pressed");
    moved.frame.allow = false;
    moved.paint();
    expect(!moved.controls.buttons().valid() && !moved.tap(old), "Hidden controls took a tap");
}

void keypad() {
    for (const auto size : phones) {
        Screen screen(size);
        screen.frame.editor = "Safety contour (m) _";
        screen.paint();
        expect(screen.controls.keypadOpen() && screen.texts.contains(screen.frame.editor),
               "The keypad hides what is being edited");
        for (const std::string digit : {"1", "2", ".", "5", "0"}) {
            screen.tap(digit);
            const auto typed = screen.controls.takeInput();
            expect(typed && typed->type == SDL_TEXTINPUT && typed->text.text == digit, "Wrong digit");
        }
        for (const auto& [text, key] : {std::pair{"Cancel", SDLK_ESCAPE}, std::pair{"Apply", SDLK_RETURN}}) {
            screen.tap(text);
            const auto typed = screen.controls.takeInput();
            expect(typed && typed->type == SDL_KEYDOWN && typed->key.keysym.sym == key, "Wrong keypad command");
        }
        screen.frame.editor.clear();
        screen.paint();
        expect(!screen.controls.keypadOpen() && screen.controls.buttons().valid(), "The keypad stayed open");
    }
}

void setupPacks() {
    app::setup::PackControls ui;
    for (Point size : {Point{360, 640}, Point{800, 480}, Point{360, 360}, Point{640, 360}}) {
        ui.page = 0;
        ui.begin(size);
        ui.top = size.y < 480 ? 16 : ui.split() ? 76 : 54;
        auto [side, body] = ui.panes(size.y < 510 ? 50 : 128);
        expect(side.east < body.west || side.north < body.south, "Cart obscures products");
        ui.packTitle(body, "Europe", "All charts", [] {});
        int picked = -1;
        auto draw = [&](Bounds tile, int i) {
            expect(tile.north <= ui.bottom && tile.north - tile.south >= 44, "Pack outside usable area");
            ui.controls.push_back({tile, [&, i] { picked = i; }});
        };
        ui.tiles(body, 8, 1, 58, 75, draw);
        if (size.y >= 480)
            expect(ui.pages == 2, "Expected four charts per page");
        ui.footer("Back", [] {}, "Review cart", [] {});
        for (auto &a : ui.controls) {
            for (auto &b : ui.controls) {
                if (&a == &b) continue;
                expect(a.area.east <= b.area.west || b.area.east <= a.area.west ||
                       a.area.north <= b.area.south || b.area.north <= a.area.south,
                       "Overlapping pack and navigation controls");
            }
        }
        ui.activate(ui.controls[1].area.center());
        expect(picked == 0, "Chart not selectable");
        ui.activate(ui.controls[ui.controls.size() - 2].area.center());
        expect(ui.page == 1, "Cannot reach next chart page");
        ui.begin(size);
        ui.tiles(body, 1, 1, 58, 75, draw);
        expect(ui.page == 0 && !ui.raisedPager, "A shorter cart retained paging controls");
    }
}

void scale() {
    expect(automaticWindowScale({1920, 1080}, 96) == 1 && automaticWindowScale({3840, 2160}, 163) == 1 &&
           automaticWindowScale({1920, 1200}, 224) == 1, "A desktop or tablet was scaled");
    expect(automaticWindowScale({1080, 1920}, 96) == 1 && automaticWindowScale({2560, 1080}, 0) == 1,
           "A rotated or wide monitor was taken for a phone");
    expect(automaticWindowScale({1080, 2340}, 400) == 2.5 && automaticWindowScale({2340, 1080}, 400) == 2.5 &&
           automaticWindowScale({1080, 2340}, 96) == 2.5 && automaticWindowScale({1440, 3200}, 0) == 3.25,
           "A phone kept tiny controls");
    expect(automaticWindowScale({360, 720}, 0) == 1 && automaticWindowScale({720, 1440}, 500) == 2.25,
           "Scaling left less than 320 pixels across");
    SDL_Event drag{};
    drag.type = SDL_MOUSEMOTION;
    int x = 0, sum = 0;
    for (int i = 0; i < 100; ++i) {
        drag.motion.x = ++x;
        drag.motion.xrel = 1;
        toLogicalPixels(drag, 2.5);
        sum += drag.motion.xrel;
        expect(drag.motion.x == int(x / 2.5), "Wrong scaled position");
    }
    expect(sum == 40, "A slow drag lost its movement");
}

} // namespace

int main(int, char**) {
    try {
        chartButtons();
        buttonScale();
        buttonRows();
        magnifiedMenu();
        menu();
        cancelledTaps();
        keypad();
        setupPacks();
        scale();
        std::cout << "Touch buttons, menu, keypad and window scale passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
