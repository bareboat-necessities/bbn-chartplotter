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

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--visual") {
            testPagingThroughRuntimeLayers();
            std::cout << "Layer menu paging and Apply passed with 80 runtime overlays\n";
            return 0;
        }
        expect(argc == 1, "Usage: layer-menu-tests [--visual]");
        testLargeRuntimeList();
        testChangingRegistration();
        testCancelAndShowAll();
        std::cout << "Layer menu runtime registration, staged visibility and restore passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
