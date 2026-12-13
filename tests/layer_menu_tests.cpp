/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/layer_menu.hpp"
#include "render/renderer.hpp"

#include <SDL.h>

#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<chart::LayerMenuEntry> overlayLayers() {
    std::vector<chart::LayerMenuEntry> layers;
    for (std::uint64_t index = 0; index < 80; ++index) {
        layers.push_back({(1ULL << 40U) + index * 97U, "Overlay " + std::to_string(index)});
    }
    return layers;
}

void testLargeRuntimeList() {
    auto layers = overlayLayers();
    layers[67].visible = false;
    chart::LayerMenuModel menu;
    menu.setEntries(layers);
    expect(menu.entries().size() == layers.size(), "The model truncated the registered overlay list");
    menu.open();
    menu.toggle(63);
    expect(!menu.visible(63), "A high-index layer could not be unchecked");
    expect(!menu.visible(67), "Opening the menu did not honor a hidden registered layer");
    expect(menu.visible(31), "A high-index change affected a different layer");
    const auto changes = menu.apply();
    expect(changes.size() == 1 && changes.front().id == layers[63].id && !changes.front().visible,
           "Apply did not return the intended high-index layer by its runtime ID");
}

void testChangingRegistration() {
    constexpr std::uint64_t retained = 88001, removed = 88075, added = 43001, external = 902;
    const std::vector<chart::LayerMenuEntry> initial{
        {retained, "Shared label"}, {removed, "Temporary overlay"}, {external, "External overlay"}
    };
    chart::LayerMenuModel menu;
    menu.setEntries(initial);
    menu.open();
    menu.toggle(0);
    menu.toggle(1);

    const std::vector<chart::LayerMenuEntry> updated{
        {external, "External overlay", false}, {added, "Shared label"}, {retained, "Renamed overlay"}
    };
    menu.setEntries(updated);
    expect(menu.isOpen() && menu.entries().size() == updated.size(), "Registry changes left stale rows in the menu");
    expect(!menu.visible(0) && menu.visible(1) && !menu.visible(2),
           "Reordering did not preserve the live state and draft by stable ID");
    const auto changes = menu.apply();
    expect(changes.size() == 1 && changes.front().id == retained && !changes.front().visible,
           "Apply targeted a replaced or deleted entry");
}

void testCancelAndShowAll() {
    const std::vector<chart::LayerMenuEntry> layers{{1, "First overlay", false}, {5, "Second overlay"}};
    chart::LayerMenuModel menu;
    menu.setEntries(layers);
    menu.open();
    menu.toggle(1);
    menu.cancel();
    expect(!menu.isOpen(), "Cancel left the menu open");
    menu.open();
    expect(!menu.visible(0) && menu.visible(1), "Cancel changed the applied visibility");
    menu.showAll();
    expect(menu.visible(0) && menu.visible(1), "Show all did not check dynamically supplied layers");
    const auto changes = menu.apply();
    expect(changes.size() == 1 && changes.front().id == 1 && changes.front().visible,
           "Show all changed an already-shown layer or failed to enable a hidden layer");
}

void testNumericStaging() {
    constexpr std::uint64_t reliefSetting = 6001;
    const std::vector<chart::LayerMenuEntry> layers{
        {1, "Depth areas", false},
        {.id = reliefSetting, .label = "Seabed exaggeration", .number = chart::LayerMenuNumber{2, 1, 4, 0.25F, 2, "×"}},
        {2, "Standard chart", true, false, 42},
        {3, "Terrain exploration", false, false, 42}
    };
    chart::LayerMenuModel menu;
    menu.setEntries(layers);
    expect(!menu.adjust(1, 1), "A closed panel accepted a numeric edit");
    menu.open();
    expect(menu.adjust(1, 1) && menu.number(1) == 2.25F, "Numeric increment was not staged");
    expect(menu.adjust(1, 20) && menu.number(1) == 4.0F && !menu.adjust(1, 1),
           "Numeric changes exceeded the stated upper limit");
    expect(menu.adjust(1, -20) && menu.number(1) == 1.0F && !menu.adjust(1, -1),
           "Numeric changes exceeded the stated lower limit");
    menu.cancel();
    menu.open();
    expect(menu.number(1) == 2.0F, "Cancel changed the active numeric value");
    menu.toggle(1);
    menu.showAll();
    expect(menu.number(1) == 2.0F && menu.visible(2) && !menu.visible(3),
           "Show all or Toggle changed a numeric field or presentation mode");
    expect(menu.adjust(1, 1), "Could not stage a numeric edit before reordering");
    auto reordered = layers;
    std::swap(reordered[0], reordered[1]);
    menu.setEntries(reordered);
    expect(menu.number(0) == 2.25F && menu.visible(1), "Reordering misplaced a staged edit");
    const auto changes = menu.apply();
    expect(changes.size() == 2 && changes[0] == chart::LayerVisibilityChange{1, true} &&
           changes[1] == chart::LayerVisibilityChange{reliefSetting, true, 2.25F},
           "Apply did not return numeric and visibility changes by their stable IDs");
}

struct Video {
    Video() {
        if (SDL_Init(SDL_INIT_VIDEO) != 0) throw std::runtime_error(SDL_GetError());
    }
    ~Video() { SDL_Quit(); }
};

SDL_Event key(SDL_Keycode symbol, Uint16 modifiers = KMOD_NONE) {
    SDL_Event event{};
    event.type = SDL_KEYDOWN;
    event.key.keysym.sym = symbol;
    event.key.keysym.mod = modifiers;
    return event;
}

void presentMenu(chart::LayerMenu& menu, chart::Renderer& renderer) {
    const chart::View view{{0, 0}, 500, 0, 0};
    for (int attempt = 0; attempt < 10; ++attempt) {
        SDL_PumpEvents();
        menu.draw(renderer, true);
        if (renderer.draw(view)) {
            menu.presented(renderer);
            return;
        }
        SDL_Delay(10);
    }
    throw std::runtime_error("Could not present the layer panel");
}

void testPagingThroughRuntimeLayers() {
    const Video video;
    constexpr int width = 320, height = 240;
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Layer menu paging test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                         width, height, SDL_WINDOW_VULKAN), SDL_DestroyWindow);
    if (!window) throw std::runtime_error(SDL_GetError());
    chart::Renderer renderer(window.get(), {.samples = 1});
    const auto layers = overlayLayers();
    chart::LayerMenu menu;
    menu.setViewport({width, height});
    menu.setEntries(layers);
    expect(menu.handle(key(SDLK_l, KMOD_SHIFT)) && menu.open(), "Shift+L did not open the layer panel");
    presentMenu(menu, renderer);

    constexpr std::size_t selected = 53;
    for (std::size_t index = 0; index < selected; ++index) {
        expect(menu.handle(key(SDLK_DOWN)), "Layer navigation leaked to the chart");
    }
    presentMenu(menu, renderer);
    expect(menu.handle(key(SDLK_SPACE)), "A layer on a later page could not be selected");
    expect(menu.takeChanges().empty(), "Keyboard selection changed the chart before Apply");
    presentMenu(menu, renderer);
    expect(menu.handle(key(SDLK_END)) && menu.handle(key(SDLK_RETURN)) && !menu.open(),
           "The Apply button was inaccessible after scrolling");
    const auto changes = menu.takeChanges();
    expect(changes.size() == 1 && changes.front().id == layers[selected].id && !changes.front().visible,
           "Scrolling selected the wrong runtime layer");
}

SDL_Event mouseButton(Uint32 type, int x, int y) {
    SDL_Event event{};
    event.type = type;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = x;
    event.button.y = y;
    return event;
}

void testNumericPointerAndKeyboard() {
    const Video video;
    constexpr int width = 320, height = 240;
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Layer menu numeric test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                         width, height, SDL_WINDOW_VULKAN), SDL_DestroyWindow);
    if (!window) throw std::runtime_error(SDL_GetError());
    chart::Renderer renderer(window.get(), {.samples = 1});
    const std::vector<chart::LayerMenuEntry> entries{
        {.id = 8, .label = "Sun elevation", .number = chart::LayerMenuNumber{20, 0, 90, 5, 0, "°"}}
    };
    chart::LayerMenu menu;
    menu.setViewport({width, height});
    menu.setEntries(entries);
    expect(menu.handle(key(SDLK_l, KMOD_SHIFT)), "Could not open panel with numerical setting");
    presentMenu(menu, renderer);
    expect(menu.handle(mouseButton(SDL_MOUSEBUTTONDOWN, 285, 70)) &&
           menu.handle(mouseButton(SDL_MOUSEBUTTONUP, 285, 70)), "Mouse increment did not belong to the panel");
    presentMenu(menu, renderer);
    SDL_Event touch{};
    touch.type = SDL_FINGERDOWN;
    touch.tfinger.touchId = 1;
    touch.tfinger.fingerId = 2;
    touch.tfinger.x = 184.0F / width;
    touch.tfinger.y = 70.0F / height;
    expect(menu.handle(touch), "Touch decrement did not belong to the panel");
    touch.type = SDL_FINGERUP;
    expect(menu.handle(touch), "Touch decrement was not accepted");
    presentMenu(menu, renderer);
    expect(menu.handle(key(SDLK_RIGHT)) && menu.handle(key(SDLK_RIGHT)) && menu.takeChanges().empty(),
           "A numeric edit escaped staging");
    presentMenu(menu, renderer);
    expect(menu.handle(key(SDLK_END)) && menu.handle(key(SDLK_LEFT)) && menu.open(),
           "Left on a footer control closed the menu");
    expect(menu.handle(key(SDLK_RETURN)) && !menu.open(), "Could not apply the staged numerical change");
    const auto changes = menu.takeChanges();
    expect(changes.size() == 1 && changes.front() == chart::LayerVisibilityChange{8, true, 30},
           "Mouse plus and Right did not increment the intended entry twice");
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--visual") {
            testPagingThroughRuntimeLayers();
            testNumericPointerAndKeyboard();
            std::cout << "Layer menu paging, numeric pointer and keyboard input, and Apply passed\n";
            return 0;
        }
        expect(argc == 1, "Usage: layer-menu-tests [--visual]");
        testLargeRuntimeList();
        testChangingRegistration();
        testCancelAndShowAll();
        testNumericStaging();
        std::cout << "Layer menu registration, staged visibility and numeric controls passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
