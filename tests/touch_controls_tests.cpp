/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/window_scale.hpp"
#include <chart_api/chart/widgets/key_pad.hpp>
#include "ui_widgets/touch_controls.hpp"
#include <chart_api/chart/tools/pack_controls.hpp>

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
    bool send(Uint32 type, Point at, SDL_FingerID id = 1, bool mapGesture = false, Uint32 time = 0) {
        SDL_Event event{};
        event.type = type;
        event.common.timestamp = time;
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

void symbols() {
    for (const auto size : phones) {
        Screen screen(size);
        const auto tile = [&](SDL_Keycode key, std::string title, std::string symbol, int group) -> TouchControls::Tile& {
            return screen.frame.tiles.emplace_back(TouchControls::Tile{
                .key = key, .title = std::move(title), .symbol = std::move(symbol), .group = group});
        };
        screen.frame.tiles.clear();
        for (int i = 0; i < 4; ++i) tile(SDLK_a, "Panel " + std::to_string(i), "route", 0).named = true;
        auto& tide = tile(SDLK_t, "Tide stations", "tide", 1);
        tide.on = false;
        tide.stay = true;
        tide.state = "Off";
        tile(SDLK_c, "Current stations", "current", 1).on = true;
        tile(SDLK_m, "Magnification", "search", 2).value = "150%";
        tile(SDLK_SPACE, "Man overboard", "alarm-pob", 3).named = true;
        screen.paint();
        screen.tap(screen.menu());
        expect(screen.texts.contains("Panel 3") && screen.texts.contains("150%") && screen.texts.contains("tide") &&
               !screen.texts.contains("Tide stations") && !screen.texts.contains("Off"),
               "The menu spells out what its symbols and lamps say");
        const auto at = screen.texts.at("tide");
        expect(screen.texts.at("current").y == at.y && screen.texts.at("current").x > at.x &&
               screen.texts.at("search").y > at.y && screen.texts.at("search").x == at.x,
               "A group did not start its own row");

        // Holding a symbol names it and leaves the setting alone.
        screen.send(SDL_FINGERDOWN, at, 1, false, 1000);
        screen.paint();
        expect(screen.texts.contains("Tide stations  ·  Off"), "A pressed symbol has no name");
        screen.send(SDL_FINGERUP, at, 1, false, 2500);
        screen.paint();
        expect(!screen.controls.takeInput() && screen.controls.menuOpen() &&
               screen.texts.contains("Tide stations  ·  Off"), "Looking up a symbol used it");
        screen.send(SDL_FINGERDOWN, at, 1, false, 3000);
        screen.send(SDL_FINGERUP, at, 1, false, 3100);
        const auto typed = screen.controls.takeInput();
        expect(typed && typed->key.keysym.sym == SDLK_t && screen.controls.menuOpen(), "A symbol ignored a tap");
        screen.frame.tiles[4].on = true;
        screen.frame.tiles[4].state = "On";
        screen.paint();
        expect(screen.texts.contains("Tide stations  ·  On"), "The name of a switch lost its new state");

        // Nobody holds back in an emergency.
        const auto overboard = screen.texts.at("alarm-pob");
        screen.send(SDL_FINGERDOWN, overboard, 1, false, 4000);
        screen.send(SDL_FINGERUP, overboard, 1, false, 9000);
        expect(screen.controls.takeInput().has_value(), "A long press lost the man overboard mark");
    }
}

// The whole menu of the viewer in a window as small as the controls allow.
void shortMenu() {
    for (const auto size : {Point{200, 200}, Point{320, 200}, Point{479, 200}, Point{480, 200}, Point{800, 200},
                            Point{320, 240}, Point{360, 360}, Point{568, 320}, Point{320, 480}, Point{360, 640}}) {
        const auto name = std::to_string(int(size.x)) + " x " + std::to_string(int(size.y));
        Screen screen(size);
        screen.frame.top = 0;
        screen.frame.bottom = screen.frame.sheetBottom = size.y - 36;
        screen.frame.tiles.clear();
        const std::array groups{4, 8, 9, 3};
        for (int group = 0, key = SDLK_a; group < int(groups.size()); ++group)
            for (int i = 0; i < groups[group]; ++i, ++key)
                screen.frame.tiles.push_back({.key = key, .title = "Tile " + std::to_string(key), .symbol = "route",
                                              .group = group, .named = group == 0 || group == 3});
        screen.paint();
        screen.tap(screen.menu());
        expect(screen.controls.menuOpen(), "The menu did not open at " + name);
        std::vector<Bounds> boxes;
        for (const auto& tile : screen.frame.tiles) {
            const auto box = screen.controls.tile(tile.key);
            expect(box.valid() && box.west >= 0 && box.south >= 48 && box.east <= size.x && box.north <= size.y - 36,
                   "A tile is out of reach at " + name);
            expect(size.y < 360 || (box.north - box.south >= 40 && box.east - box.west >= 36),
                   "A tile is too small at " + name);
            for (const auto& other : boxes) expect(!other.intersects(box), "Tiles overlap at " + name);
            boxes.push_back(box);
        }
    }
}

void editorKeys() {
    using Action = widgets::PadKey::Action;
    widgets::TextField field;
    const auto check = [](const Bounds& area, const std::vector<widgets::PadKey>& keys, double least) {
        for (std::size_t i = 0; i < keys.size(); ++i) {
            const auto& a = keys[i].area;
            expect(a.west >= area.west && a.east <= area.east + 1e-6 && a.south >= area.south &&
                   a.north <= area.north + 1e-6, "A key is outside the keyboard");
            expect(a.east - a.west >= least && a.north - a.south >= 30, "A key is too small");
            for (std::size_t k = 0; k < i; ++k)
                expect(!(a.west < keys[k].area.east && keys[k].area.west < a.east && a.south < keys[k].area.north &&
                         keys[k].area.south < a.north), "Two keys overlap");
        }
    };
    const auto find = [](const std::vector<widgets::PadKey>& keys, Action action, const std::string& text = {}) {
        const auto key = std::ranges::find_if(keys, [&](auto& k) { return k.action == action && k.text == text; });
        expect(key != keys.end(), "Missing key " + text);
        return *key;
    };
    // Compact and tall keyboards reach the same characters.
    for (const Bounds area : {Bounds{0, 0, 312, 140}, Bounds{0, 0, 350, 260}, Bounds{4, 100, 710, 360}}) {
        std::string reached;
        for (const bool symbols : {false, true}) {
            field.symbols = symbols;
            const auto keys = widgets::letterPad(area, field);
            check(area, keys, 27);
            for (const auto& key : keys) reached += key.text;
            find(keys, Action::apply);
            find(keys, Action::erase);
        }
        for (const char c : std::string_view("abcdefghijklmnopqrstuvwxyz0123456789 -_./:\\"))
            expect(reached.find(c) != std::string::npos, std::string("No key for ") + c);
    }
    field.open("My boat", true);
    auto keys = widgets::letterPad({0, 0, 350, 260}, field);
    field.press(find(keys, Action::text, "T"));
    expect(field.text == "T" && !field.selected, "The first key did not replace the old name");
    keys = widgets::letterPad({0, 0, 350, 260}, field);
    field.press(find(keys, Action::text, "e"));
    expect(field.text == "Te", "Only the first letter of a name is a capital");
    field.press(find(keys, Action::shift));
    field.press(find(keys, Action::shift));
    expect(field.shift == widgets::TextField::Shift::lock, "No capital lock");
    field.insert("A");
    expect(field.shift == widgets::TextField::Shift::lock, "The capital lock did not hold");
    field.open("Ægir ø");
    field.selected = false; // A tap on the text.
    field.erase();
    expect(field.text == "Ægir ", "Erasing split a character");
    field.open("route.gpx");
    field.erase();
    expect(field.text.empty() && field.changed, "Erasing kept a selected text");

    const Bounds pad{10, 20, 330, 230};
    const auto numbers = widgets::numberPad(pad, true);
    check(pad, numbers, 48);
    field.open("3.8");
    for (const auto* digit : {"4", ".", "2"}) field.press(find(numbers, Action::text, digit));
    field.press(find(numbers, Action::sign));
    expect(field.text == "-4.2", "The number pad typed " + field.text);
    field.press(find(numbers, Action::sign));
    expect(field.text == "4.2" && find(numbers, Action::text, "1").area.south < find(numbers, Action::text, "7").area.south,
           "The number pad is not in telephone order");
    expect(std::ranges::none_of(widgets::numberPad(pad, false), [](auto& k) { return k.action == Action::sign; }),
           "A length can be negative");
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

// Every setup page is built from these parts. They must stay apart, on the
// screen and large enough for a finger, also in a language written from right to left.
void setupPages() {
    for (const Point size : {Point{360, 640}, Point{800, 480}, Point{360, 360}, Point{640, 360}, Point{1920, 1080}}) {
        for (const bool rtl : {false, true}) {
            app::setup::PackControls ui;
            ui.rtl = rtl;
            int picked = -1, step = -1, back = 0, onward = 0, beside = 0;
            const auto draw = [&](int total) {
                ui.start(size);
                ui.header("Europe", [&] { ++back; }, false,
                          {{"chart", true, [&] { step = 0; }}, {"chart", false, [&] { step = 1; }},
                           {"chart", false, [&] { step = 2; }}, {"chart", false, [&] { step = 3; }}}, 1);
                ui.reserve();
                const auto [picture, body] = ui.panes(.5, 80);
                expect(picture.east < body.west || body.east < picture.west || picture.north < body.south,
                       "The map covers the charts");
                expect(!ui.split() || (picture.east < body.west) != rtl,
                       "The page is not mirrored");
                ui.grid(body, total, 1, 60, 84, [&](Bounds tile, int i) {
                    expect(tile.north <= ui.bottom + .01 && tile.south >= ui.top - .01, "Chart outside its list");
                    ui.press(tile, [&, i] { picked = i; });
                });
                const auto rest = ui.footer("Download 1.2 GB", "file-download-google", [&] { ++onward; }, 76);
                ui.press(rest, [&] { ++beside; });
            };
            draw(8);
            const int pages = ui.pages;
            expect(pages > 1 || size.y > 800, "Eight charts cannot fit a small screen");
            for (const auto& a : ui.controls) {
                expect(a.area.west >= 0 && a.area.east <= size.x && a.area.south >= 0 && a.area.north <= size.y,
                       "A setup control left the screen");
                expect(a.area.east - a.area.west >= 43.9 && a.area.north - a.area.south >= 43.9,
                       "A setup control is too small to touch");
                for (const auto& b : ui.controls)
                    expect(&a == &b || a.area.east <= b.area.west || b.area.east <= a.area.west ||
                           a.area.north <= b.area.south || b.area.north <= a.area.south,
                           "Overlapping chart and navigation controls");
            }
            const auto controls = ui.controls;
            for (const auto& control : controls) ui.activate(control.area.center());
            expect(back == 1 && onward == 1 && beside == 1 && step == 3 && picked >= 0, "A setup control does nothing");
            // Every chart can be reached, once.
            int seen = 0;
            ui.page = 0;
            for (int page = 0; page < pages; ++page) {
                draw(8);
                const auto shown = ui.controls;
                for (const auto& control : shown) {
                    const int before = picked, at = ui.page;
                    picked = -1;
                    ui.activate(control.area.center());
                    if (picked >= 0) expect(picked == seen++, "Charts are out of order");
                    else picked = before;
                    ui.page = at;
                }
                ui.turn(1);
            }
            expect(seen == 8, "Cannot reach every chart");
            // A shorter list drops the paging controls.
            const auto many = ui.controls.size();
            draw(1);
            expect(ui.page == 0 && ui.pages == 1 && ui.controls.size() < many + 1, "A shorter list retained paging");
        }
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
        symbols();
        shortMenu();
        editorKeys();
        cancelledTaps();
        keypad();
        setupPages();
        scale();
        std::cout << "Touch buttons, menu, keypad and window scale passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
