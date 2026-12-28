#include "charts/chart_plan.hpp"
/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/renderer.hpp"
#include "ui/layer_menu.hpp"
#include "ui/navigation_layout.hpp"
#include "ui/viewer_layers.hpp"
#include "ui/viewer_ui.hpp"
#ifdef CHART_API_CHART_QUERIES
#include "ui/route/planner.hpp"
#endif

#include <SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

void expect(bool condition, const std::string& message) {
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

void testViewerLayers() {
    using namespace chart;
    using namespace chart::app;
    ViewerLayers layers;
    layers.providers.charts.set(ChartProvider::peru, true);
    const LayerMenuOptions options{.initialProviders = layers.providers, .localInputs = true};
    LayerMenuModel menu;
    menu.setEntries(layers.entries(options));
    const auto row = [&](std::string_view label) {
        const auto entries = menu.entries();
        const auto it = std::ranges::find(entries, label, &LayerMenuEntry::label);
        expect(it != entries.end(), "Missing viewer layer");
        return static_cast<std::size_t>(it - entries.begin());
    };
    const auto peru = row("Peru raster");
    const auto local = row("Local ENC files");
    expect(menu.entries()[peru].notifyWhenHidden && !menu.entries()[local].notifyWhenHidden,
           "Disabled opt-in providers should not trigger hidden-layer warnings");

    menu.open();
    menu.toggle(peru);
    menu.toggle(local);
    menu.toggle(row("NOAA online tiles"));
    menu.toggle(row("Standard nautical chart"));
    const auto aids = row("Buoys and lighthouses");
    expect(menu.visible(aids), "Buoys and lighthouses should start visible over terrain");
    menu.toggle(aids);
    const auto depth = row("Seabed exaggeration");
    expect(menu.adjust(depth, 1), "Could not adjust the seabed setting");
    const auto adjusted = menu.number(depth);
    expect(layers.providers == options.initialProviders && layers.display.shows(ChartLayer::relief),
           "A draft edit changed the applied chart layers");

    layers.apply(menu.apply(), View{});
    expect(!layers.providers.charts.contains(ChartProvider::peru) &&
           layers.providers.charts.contains(ChartProvider::local) && layers.providers.noaaTiles,
           "Apply mixed provider switches or the independent online tile switch");
    expect(layers.reliefStyle.mode == ReliefPresentation::standard && !layers.display.shows(ChartLayer::relief) &&
           layers.reliefStyle.depthExaggeration == adjusted && !layers.reliefStyle.showAids &&
           layers.reliefStyle.showLabels, "The applied terrain controls disagree with the view");
    menu.setEntries(layers.entries(options));
    expect(!menu.visible(peru) && menu.visible(local) && menu.number(depth) == adjusted &&
           !menu.visible(row("3D relief")), "Refreshing the picker lost applied changes");

    expect(layers.graticule && menu.visible(row("Coordinate grid")), "The coordinate grid should start visible");
    menu.open();
    menu.toggle(row("Coordinate grid"));
    layers.apply(menu.apply(), View{});
    expect(!layers.graticule && layers.showUnits && layers.showZoom, "The coordinate grid switch changed another layer");
    expect(layers.nightShadow && menu.visible(row("Night shadow")), "The night shadow should start visible");
    menu.setEntries(layers.entries(options));
    menu.open();
    menu.toggle(row("Night shadow"));
    layers.apply(menu.apply(), View{});
    expect(!layers.nightShadow && !layers.graticule && layers.showUnits, "The night shadow switch changed another layer");

    // CM93 has a switch only after an import, since nothing can be downloaded.
    const auto offers = [&](bool imported) {
        const auto entries = layers.entries({.importedCm93 = imported});
        return std::ranges::find(entries, providerLayerId(ChartProvider::cm93), &LayerMenuEntry::id) != entries.end();
    };
    expect(offers(true) && !offers(false), "The CM93 switch does not follow the imported charts");

    const auto limited = layers.entries({.initialProviders = {}, .basemapOnly = true, .reliefEnabled = false});
    expect(std::ranges::none_of(limited, [](const LayerMenuEntry& entry) {
        return providerForLayer(entry.id) || entry.id == noaaTilesLayerId || entry.id >= terrainModeStart ||
               entry.id == static_cast<std::uint64_t>(ChartLayer::relief);
    }), "Unavailable providers or terrain settings appeared in the basemap-only picker");
}

void testMeasureLayer() {
    using namespace chart;
    using namespace chart::app;
    ViewerLayers layers;
    LayerMenuModel menu;
    menu.setEntries(layers.entries({}));
    menu.open();
    menu.showAll();
    layers.apply(menu.apply(), View{});
    expect(layers.tides && !layers.measure, "Show all opened the measuring tool");
    menu.setEntries(layers.entries({}));
    const auto entry = std::ranges::find(menu.entries(), "Measure distance", &LayerMenuEntry::label);
    expect(entry != menu.entries().end() && !entry->notifyWhenHidden, "The measuring tool has no plain Layers entry");
    menu.open();
    menu.toggle(static_cast<std::size_t>(entry - menu.entries().begin()));
    layers.apply(menu.apply(), View{});
    expect(layers.measure, "The Layers entry does not open the measuring tool");
}

void testMagnification() {
    using namespace chart;
    using namespace chart::app;
    const auto near = [](double a, double b) { return std::abs(a - b) < 1e-9; };
    const Magnification doubled{2};
    expect(doubled.symbolSize() == 2 && doubled.buttonSize() == 1.5, "Buttons should grow half as much as the rest");

    const auto wide = fitMagnification(doubled, 1, {1280, 800});
    expect(wide.window == 2 && wide.symbols == 1 && wide.buttons == .75, "A roomy window did not get its magnification");
    const auto small = fitMagnification(doubled, 1, {800, 480});
    expect(near(small.window, 1.5) && near(small.window * small.symbols, 2) && near(small.window * small.buttons, 1.5),
           "A small window should cap the panels but neither the symbols nor the buttons");
    const auto phone = fitMagnification({3}, 2.5, {720, 1440});
    expect(phone.window == 2.5 && phone.symbols == 3, "Panels no longer fit on a phone");
    const auto symbols = fitMagnification({1, 2.5}, 1, {1280, 800});
    expect(symbols.window == 1 && symbols.symbols == 2.5 && symbols.buttons == 1, "Symbols alone changed other sizes");

    double factor = 1;
    for (int i = 0; i < 20; ++i) factor = stepMagnification(factor, true);
    expect(factor == maximumMagnification, "Steps do not reach the largest magnification");
    expect(stepMagnification(1.1, true) == 1.25 && stepMagnification(1.1, false) == 1, "Steps skip a neighbour");
    for (int i = 0; i < 20; ++i) factor = stepMagnification(factor, false);
    expect(factor == 1, "Steps do not return to normal");
    expect(cycleMagnification(1) == 1.5 && cycleMagnification(2.5) == 3 && cycleMagnification(4) == 1,
           "The menu tile does not go around");

    const Magnification saved{1.5}, run{3, {}, 2.};
    expect(rememberedMagnification(saved, run, {3, 2., 2.}) == Magnification{1.5, 2.},
           "A size from the command line was saved with another change");
    expect(rememberedMagnification(saved, run, {2}) == Magnification{2}, "A new magnification was not saved whole");

    const auto directory = std::filesystem::temp_directory_path() /
        ("chart_api-magnification-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    expect(!readMagnification(directory), "Read a magnification that was never saved");
    for (const Magnification saved : {Magnification{1.75}, Magnification{1.5, 3., 1.25}, Magnification{}}) {
        writeMagnification(directory, saved);
        expect(readMagnification(directory) == saved, "The saved magnification changed");
    }
    for (const auto* damaged : {"", "MAGNIFICATION-1\n9 0 0\n", "MAGNIFICATION-1\nnan 0 0\n", "MAGNIFICATION-1\n2 0\n"}) {
        for (const auto& entry : std::filesystem::directory_iterator(directory)) std::ofstream(entry.path()) << damaged;
        expect(!readMagnification(directory), "Used a damaged magnification file");
    }
    std::filesystem::remove_all(directory);
}

void testMagnificationLayers() {
    using namespace chart;
    using namespace chart::app;
    ViewerLayers layers;
    LayerMenuModel menu;
    const auto open = [&] { menu.setEntries(layers.entries({})); menu.open(); };
    const auto row = [&](std::string_view label) {
        const auto entries = menu.entries();
        const auto it = std::ranges::find(entries, label, &LayerMenuEntry::label);
        expect(it != entries.end(), "Missing size in Layers");
        return static_cast<std::size_t>(it - entries.begin());
    };
    open();
    for (int i = 0; i < 4; ++i) menu.adjust(row("Magnification"), 1);
    layers.apply(menu.apply(), View{});
    expect(layers.magnification == Magnification{2}, "Layers did not apply the magnification");
    open();
    expect(menu.number(row("Chart symbol size")) == 200 && menu.number(row("Button size")) == 150,
           "Layers does not show the sizes that follow the magnification");
    menu.adjust(row("Chart symbol size"), 1);
    layers.apply(menu.apply(), View{});
    expect(layers.magnification == Magnification{2, 2.25}, "Layers did not apply the symbol size alone");
    open();
    menu.adjust(row("Magnification"), 1);
    menu.adjust(row("Button size"), -1);
    layers.apply(menu.apply(), View{});
    expect(layers.magnification == Magnification{2.25, {}, 1.25},
           "A new magnification should reset sizes, except one changed with it");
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

SDL_Event finger(Uint32 type, chart::Point at, chart::Point size) {
    SDL_Event event{};
    event.type = type;
    event.tfinger.touchId = 1;
    event.tfinger.fingerId = 1;
    event.tfinger.x = static_cast<float>(at.x / size.x);
    event.tfinger.y = static_cast<float>(at.y / size.y);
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

void testViewerUiPresentation() {
    using namespace chart;
    using namespace chart::app;
    const Video video;
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Viewer UI test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                         800, 480, SDL_WINDOW_VULKAN), SDL_DestroyWindow);
    if (!window) throw std::runtime_error(SDL_GetError());
    Renderer renderer(window.get(), {.samples = 1});
    SelectionInspector inspector(5, {});
    ViewerLayers layers;
    ViewerUi ui(renderer, inspector, false, layers, {.offline = true});
    const Bounds bounds{-10000, -10000, 10000, 10000};
    Interaction interaction(window.get(), bounds, true, false, {}, 0, 0, false, {});
    UiFrame frame{.logical = windowSize(window.get()), .palette = ChartPalette::day};
    frame.status.fields.push_back({StatusIcon::scale, "1:24000"});
    // A drawn chart with soundings, so the sounding units label is shown.
    Chart sounded{.name = "US5PORT1", .bounds = bounds};
    sounded.tiles.emplace_back().layer = ChartLayer::soundings;
    ActivePlan plan;
    plan.charts.push_back({&sounded});
    frame.view = interaction.view();
    ui.piano().setStack({{"US5PORT1", 10000, 5, bounds}, {"peru:112", 100000, 3, bounds}}, plan,
                        frame.view.center);
    const auto present = [&] {
        for (int attempt = 0; attempt < 10; ++attempt) {
            SDL_PumpEvents();
            ui.draw(frame, plan);
            if (renderer.draw(interaction.view())) {
                if (ui.presented()) continue;
                return renderer.visibilityReport();
            }
            SDL_Delay(10);
        }
        throw std::runtime_error("Viewer controls did not settle");
    };
    const auto press = [&](SDL_Keycode code, Uint16 modifiers = KMOD_NONE) {
        expect(ui.handle(key(code, modifiers), frame.logical, interaction) == ViewerUi::Action::redraw,
               "Viewer shortcut escaped to the chart");
    };

    const auto initial = present();
    expect(initial.uiElements && ui.piano().height(), "The chart piano did not appear");
    press(SDLK_u, KMOD_CTRL);
    expect(present().uiElements < initial.uiElements, "The sounding units label was not shown");
    press(SDLK_u, KMOD_CTRL);
    const auto labelled = present();
    expect(labelled.uiElements == initial.uiElements, "The sounding units label did not return");
    for (const auto code : {SDLK_RIGHT, SDLK_PLUS}) {
        expect(interaction.handle(key(code)) == Interaction::Action::navigate, "Could not pan or zoom");
        expect(present().uiGeneration == labelled.uiGeneration && ui.piano().height(),
               "Navigation rebuilt or removed the piano while awaiting the next stack");
    }
    // The camera has left the center the stack was made for, so the center
    // chart stays unknown until the next stack. The units must not wait.
    frame.view = interaction.view();
    expect(!ui.piano().centerChart(frame.view.center), "The camera did not leave the stack center");
    expect(present().uiElements == labelled.uiElements,
           "The sounding units label disappeared while awaiting the next stack");
    expect(ui.statusHeight() == 36, "Default status bar was missing");
    const auto beforeToggle = interaction.view();
    press(SDLK_s, KMOD_CTRL);
    const auto hidden = present();
    expect(hidden.uiElements < initial.uiElements && !ui.statusHeight() && ui.piano().height() &&
           interaction.view().tilt == beforeToggle.tilt, "Ctrl+S changed the piano or tilted the chart");
    press(SDLK_s, KMOD_CTRL);
    expect(present().uiElements == initial.uiElements && ui.statusHeight(), "Bar did not return");
    press(SDLK_k, KMOD_CTRL);
    for (const auto palette : {ChartPalette::day, ChartPalette::dusk, ChartPalette::night}) {
        frame.palette = palette;
        expect(present().uiElements && ui.menuOpen() && !ui.piano().height(),
               "Pack manager failed to open over the chart");
    }
    frame.palette = ChartPalette::day;
    press(SDLK_ESCAPE);
    present();
    expect(!ui.menuOpen() && ui.piano().height(), "Closing the pack manager left a modal panel");
    press(SDLK_l, KMOD_SHIFT);
    present();
    expect(ui.menuOpen() && !ui.piano().height(), "The layer picker did not cover the piano");
    press(SDLK_b, KMOD_CTRL);
    press(SDLK_ESCAPE);
    present();
    expect(!ui.menuOpen() && ui.piano().height(), "The modal picker leaked Ctrl+B to the piano");
    press(SDLK_c);
    present();
    press(SDLK_RETURN);
    present();
    expect(!ui.piano().height(), "The piano overlapped object details");
    press(SDLK_ESCAPE);
    present();
    expect(ui.piano().height(), "Closing object details did not restore the piano");
    press(SDLK_b, KMOD_CTRL);
    present();
    expect(!ui.piano().height() && ui.statusHeight(), "Ctrl+B did not hide just the piano");

    // On an 800 x 480 chart the same point falls on the coverage prompt,
    // a menu tile and the digit 2. Only the topmost control should receive it.
    const Point overlap{350, frame.logical.y - ui.statusHeight() - 96};
    const auto tap = [&](Point at) {
        for (const auto type : {SDL_FINGERDOWN, SDL_FINGERUP})
            (void)ui.handle(finger(type, at, frame.logical), frame.logical, interaction);
        return ui.takeInput();
    };
    const auto checkPromptHidden = [&] {
        const auto count = present().uiElements;
        ui.suggestPacks = false;
        expect(present().uiElements == count, "Coverage prompt was drawn over touch controls");
        ui.suggestPacks = true;
        present();
    };
    const auto bare = present().uiElements;
    ui.suggestPacks = true;
    expect(present().uiElements == bare, "Zoom offered chart packs for a stale center");
    ui.piano().setStack({{"US5PORT1", 10000, 5, bounds}}, {}, frame.view.center);
    checkPromptHidden();
    ui.piano().setStack({}, {}, frame.view.center);
    frame.coveragePending = true;
    checkPromptHidden();
    frame.coveragePending = false;
    plan.pending = {"US5PORT1"};
    checkPromptHidden();
    plan.pending.clear();
    ui.suggestPacks = false;
    const auto gap = present().uiElements;
    ui.suggestPacks = true;
    expect(present().uiElements > gap, "Missing coverage did not offer chart packs");
    const auto buttons = ui.touchControls().buttons();
    tap({buttons.east - 24, buttons.north - 24});
    checkPromptHidden();
    expect(ui.touchControls().menuOpen(), "Touch menu did not open over the coverage prompt");
    const auto tile = tap(overlap);
    expect(tile && tile->type == SDL_KEYDOWN && !ui.menuOpen(), "Coverage prompt intercepted a menu tile");
    frame.status.editor = "Safety contour (m) 5_";
    checkPromptHidden();
    expect(ui.touchControls().keypadOpen(), "Keypad did not open over the coverage prompt");
    const auto digit = tap(overlap);
    expect(digit && digit->type == SDL_TEXTINPUT && digit->text.text[0] == '2' && !ui.menuOpen(),
           "Coverage prompt intercepted a keypad digit");
    frame.status.editor.clear();
    present();
    tap(overlap);
    expect(ui.menuOpen(), "Coverage prompt did not return after the keypad closed");
    press(SDLK_ESCAPE);
    ui.suggestPacks = false;
    frame.batchMode = true;
    present();
    expect(!ui.statusHeight(), "Status appeared on a batch render");
}

void testViewerUiOverzoom() {
    using namespace chart;
    using namespace chart::app;
    const Video video;
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Overzoom test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                         800, 480, SDL_WINDOW_VULKAN), SDL_DestroyWindow);
    if (!window) throw std::runtime_error(SDL_GetError());
    Renderer renderer(window.get(), {.samples = 1});
    SelectionInspector inspector(5, {});
    ViewerLayers layers;
    ViewerUi ui(renderer, inspector, false, layers, {.offline = true});
    const Bounds bounds{-10000, -10000, 10000, 10000};
    const std::vector<ChartStackEntry> stack{{"US5PORT1", 10000, 5, bounds}};
    Chart chart{.name = "US5PORT1", .bounds = bounds};
    ActivePlan plan;
    plan.charts.push_back({&chart});
    // The chart fits 2.8 m/px, so this magnifies it five times.
    UiFrame frame{.logical = windowSize(window.get()), .view = {{0, 0}, 0.56, 0, 0}, .palette = ChartPalette::day};
    const auto present = [&] {
        for (int attempt = 0; attempt < 10; ++attempt) {
            SDL_PumpEvents();
            ui.draw(frame, plan);
            if (renderer.draw(frame.view)) {
                if (ui.presented()) continue;
                return renderer.visibilityReport();
            }
            SDL_Delay(10);
        }
        throw std::runtime_error("Overzoom label did not settle");
    };
    ui.piano().setStack(stack, plan, frame.view.center);
    const auto shown = present();
    layers.showZoom = false;
    const auto without = present().uiElements;
    expect(without < shown.uiElements, "The overzoom label was not shown");
    layers.showZoom = true;
    const auto settled = present();
    expect(settled.uiElements == shown.uiElements, "The overzoom label did not return");

    for (int step = 1; step <= 3; ++step) {
        frame.view.center.x = 40 * step;
        expect(!ui.piano().centerChart(frame.view.center), "The camera did not leave the stack center");
        expect(present().uiGeneration == settled.uiGeneration, "Panning redrew the overzoom label");
    }
    frame.view.metersPerPixel = 0.5;
    expect(present().uiElements == settled.uiElements, "Zooming hid the overzoom label");
    frame.view.metersPerPixel = 2.8;
    expect(present().uiElements == without, "Zooming out kept the overzoom label");
    frame.view.metersPerPixel = 0.56;
    expect(present().uiElements == settled.uiElements, "Zooming back in did not restore the overzoom label");

    // Another chart reaches the center while the controls are hidden. It is not magnified.
    const Chart fine{.name = "US5PORT2", .bounds = bounds};
    ActivePlan next;
    next.charts.push_back({&fine});
    std::swap(plan, next);
    frame.batchMode = true;
    ui.piano().setStack({{"US5PORT2", 2000, 5, bounds}}, plan, frame.view.center);
    present();
    frame.batchMode = false;
    frame.view.center.x += 40;
    const auto moved = present().uiElements;
    layers.showZoom = false;
    expect(present().uiElements == moved, "The overzoom label compared with a chart from before it was hidden");
    layers.showZoom = true;
    std::swap(plan, next);

    // The chart leaves the plan while its page is replaced.
    ui.piano().setStack(stack, plan, frame.view.center);
    expect(present().uiElements == settled.uiElements, "The overzoom label did not follow the center chart");
    plan.charts.clear();
    plan.pending = {"US5PORT1"};
    ui.piano().setStack(stack, plan, frame.view.center);
    expect(present().uiElements == settled.uiElements, "Replacing a page hid the overzoom label");
    plan.pending.clear();
    ui.piano().setStack(stack, plan, frame.view.center);
    const auto empty = present().uiElements;
    layers.showZoom = false;
    expect(present().uiElements == empty, "The overzoom label outlived its chart");
}

void testEnlargedHome() {
    using namespace chart;
    using namespace chart::app;
    const Video video;
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Home test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                         800, 480, SDL_WINDOW_HIDDEN), SDL_DestroyWindow);
    if (!window) throw std::runtime_error(SDL_GetError());
    const auto near = [](double a, double b) { return std::abs(a - b) < 1e-9 * std::abs(b); };
    const Bounds bounds{-8000, -4800, 8000, 4800};
    setWindowScale(window.get(), 2);
    Interaction interaction(window.get(), bounds, true, false, {}, 0, 0, false, {});
    // Of 400 logical pixels across, each covers twice as much, so a sheet looks as it does unscaled.
    expect(near(interaction.view().metersPerPixel, 40), "The home area does not fill the window");
    double scale = 2;
    ChartDisplay display;
    const auto enlargement = [&](const View& home) { return showsRasterCharts(home, display) ? scale : 1; };
    interaction.setHomeEnlargement(enlargement, true);
    expect(near(interaction.view().metersPerPixel, 20) && interaction.view().center == bounds.center(),
           "The scale did not enlarge the sheets of the home area");
    scale = 4;
    interaction.setHomeEnlargement(enlargement, false);
    expect(near(interaction.view().metersPerPixel, 20), "A later magnification moved the view");
    // Home follows a change at once, without a frame in between.
    const auto press = [](Interaction& target, SDL_Keycode key) {
        SDL_Event event{};
        event.type = SDL_KEYDOWN;
        event.key.keysym.sym = key;
        static_cast<void>(target.handle(event));
        return target.view().metersPerPixel;
    };
    scale = 2;
    display.nautical = false;
    expect(near(press(interaction, SDLK_HOME), 40), "Home crops the area of hidden sheets");
    display.nautical = true;
    expect(near(press(interaction, SDLK_HOME), 20), "Home did not enlarge the sheets shown again");
    // 3D relief hides the sheets, but Home leaves it.
    Interaction tilting(window.get(), bounds, true, false, {}, 0, 0, true, {});
    tilting.setHomeEnlargement(enlargement, true);
    while (showsRasterCharts(tilting.view(), display)) {
        const auto tilt = tilting.view().tilt;
        static_cast<void>(press(tilting, SDLK_w));
        expect(tilting.view().tilt > tilt, "The view does not tilt into 3D relief");
    }
    expect(near(press(tilting, SDLK_HOME), 20), "Home from 3D relief did not enlarge the sheets");
    interaction.setHomeEnlargement([](const View&) { return 0.5; }, true);
    expect(near(interaction.view().metersPerPixel, 40), "A small scale left the home area unfilled");
    const View saved{.center = {10, 20}, .metersPerPixel = 5};
    Interaction resumed(window.get(), bounds, false, false, saved, 0, 0, false, {});
    resumed.setHomeEnlargement([](const View&) { return 2.; }, true);
    expect(near(resumed.view().metersPerPixel, 5), "A saved view was enlarged twice");
}

void testViewerUiMeasure() {
    using namespace chart;
    using namespace chart::app;
    using Measure = MeasureTool::Action;
    const Video video;
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Measure test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                         800, 480, SDL_WINDOW_VULKAN), SDL_DestroyWindow);
    if (!window) throw std::runtime_error(SDL_GetError());
    Renderer renderer(window.get(), {.samples = 1});
    SelectionInspector inspector(5, {});
    ViewerLayers layers;
    // The first finger would bring up the touch buttons and change the counts below.
    ViewerUi ui(renderer, inspector, false, layers, {.offline = true}, TouchMode::off);
    const Bounds bounds{-10000, -10000, 10000, 10000};
    Interaction interaction(window.get(), bounds, true, false, {}, 0, 0, false, {});
    UiFrame frame{.logical = windowSize(window.get()), .palette = ChartPalette::day};
    frame.status.fields.push_back({StatusIcon::scale, "1:24000"});
    Chart sounded{.name = "US5PORT1", .bounds = bounds};
    ActivePlan plan;
    plan.charts.push_back({&sounded});
    ui.piano().setStack({{"US5PORT1", 10000, 5, bounds}}, plan, interaction.view().center);
    const auto present = [&] {
        for (int attempt = 0; attempt < 20; ++attempt) {
            SDL_PumpEvents();
            frame.view = interaction.view();
            ui.draw(frame, plan);
            if (renderer.draw(interaction.view())) {
                if (ui.presented()) continue;
                return renderer.visibilityReport();
            }
            SDL_Delay(10);
        }
        throw std::runtime_error("Measuring controls did not settle");
    };
    // The controls of the viewer come first and the chart takes the rest.
    const auto route = [&](const SDL_Event& event) {
        return ui.handle(event, frame.logical, interaction) == ViewerUi::Action::none ?
            interaction.handle(event) : Interaction::Action::none;
    };
    const auto touch = [&](Uint32 type, Point p, SDL_FingerID id = 1) {
        SDL_Event event{};
        event.type = type;
        event.tfinger.touchId = 1;
        event.tfinger.fingerId = id;
        event.tfinger.x = static_cast<float>(p.x / frame.logical.x);
        event.tfinger.y = static_cast<float>(p.y / frame.logical.y);
        return route(event);
    };
    const auto tap = [&](Point p, SDL_FingerID id = 1) {
        touch(SDL_FINGERDOWN, p, id);
        return touch(SDL_FINGERUP, p, id);
    };

    const auto initial = present();
    const auto& tool = ui.measure();
    const auto ruler = tool.control(Measure::toggle).center();
    touch(SDL_FINGERDOWN, ruler);
    present();
    touch(SDL_FINGERUP, ruler);
    present();
    expect(tool.open() && layers.measure && tool.grips().size() == 2 && tool.height() > 0,
           "The ruler button did not open the tool and its Layers entry");
    expect(tool.panel().north <= frame.logical.y - ui.statusHeight() - ui.piano().height(),
           "The measuring panel covers the piano or status bar");

    // Extra fingers reach neither the bottom bar, the ruler nor the chart.
    const auto camera = interaction.view();
    const auto grip = tool.grips()[0];
    touch(SDL_FINGERDOWN, grip.center);
    touch(SDL_FINGERMOTION, {grip.center.x + 20, grip.center.y + 10});
    for (double x = 20; x < frame.logical.x; x += 40) tap({x, frame.logical.y - 18}, 2);
    expect(touch(SDL_FINGERDOWN, tool.control(Measure::toggle).center(), 2) == Interaction::Action::none, "A finger escaped");
    touch(SDL_FINGERMOTION, {30, 200}, 2);
    expect(touch(SDL_FINGERUP, {30, 200}, 2) == Interaction::Action::none, "An extra finger inspected the chart");
    present();
    expect(!ui.menuOpen() && tool.open() && interaction.view() == camera && !interaction.navigating(),
           "An extra finger changed the viewer during a grip drag");
    route(key(SDLK_l, KMOD_SHIFT));
    present();
    expect(ui.menuOpen() && !tool.height() && tool.grips().empty(), "The tool stays visible under the Layers panel");
    touch(SDL_FINGERUP, grip.center);
    route(key(SDLK_ESCAPE));
    present();
    expect(!ui.menuOpen() && tool.open() && tool.height() > 0, "Escape in the Layers panel closed the tool");

    touch(SDL_FINGERDOWN, {400, 20});
    expect(touch(SDL_FINGERMOTION, {440, 40}) == Interaction::Action::navigate && interaction.view() != camera,
           "The open tool blocks panning");
    expect(touch(SDL_FINGERUP, {440, 40}) == Interaction::Action::none, "A pan ended in a pick");
    expect(tap({440, 20}) == Interaction::Action::pick, "The open tool blocks inspection");

    expect(route(key(SDLK_ESCAPE)) == Interaction::Action::none && !tool.open() && !layers.measure,
           "Escape did not close only the tool");
    expect(route(key(SDLK_ESCAPE)) == Interaction::Action::quit, "The next Escape does not quit");
    expect(present().uiElements == initial.uiElements, "Closing left controls behind");

    route(key(SDLK_m));
    frame.batchMode = true;
    const auto batch = present();
    expect(tool.open() && !tool.height() && !tool.button().valid() && batch.uiElements < initial.uiElements,
           "A batch render shows the tool");
    frame.batchMode = false;
    present();
    route(key(SDLK_m));
    expect(!tool.open(), "M did not close the tool");

    // The button keeps clear of its neighbours in every window.
    for (const Point size : {Point{320, 480}, Point{360, 640}, Point{480, 272}, Point{500, 200}, Point{500, 272},
                             Point{530, 240}, Point{640, 480}, Point{800, 480},
                             Point{1024, 600}, Point{1280, 800}, Point{1920, 1080}}) {
        frame.logical = size;
        ui.draw(frame, plan);
        const auto button = tool.button();
        const NavigationLayout box(size.x, true, true);
        expect(button.valid() && button.east - button.west >= 48 && button.north - button.south >= 48 &&
               button.west >= 0 && button.east <= size.x, "The ruler button is missing or too small");
        for (const auto& other : {Bounds{box.left, box.top, box.right, box.top + 70},              // GPS and compass.
                                  Bounds{box.right - 190, box.unitsTop(), box.right, box.unitsTop() + 36}, // Units.
                                  Bounds{10, 6, 10 + std::min(size.x - 20, 270.), 36},               // Scale.
                                  Bounds{0, size.y - ui.statusHeight() - ui.piano().height(), size.x, size.y}})
            expect(!button.intersects(other), "The ruler button covers another control");
    }

    // GPS details stay readable beside the button where they do not fit below it.
    ui.piano().setStack({}, {}, interaction.view().center);
    ui.vessel.state.position = navigation::Position{40, -70};
    for (const Point size : {Point{800, 240}, Point{800, 480}}) {
        frame.logical = size;
        ++ui.vessel.generation;
        const auto elements = [&] {
            for (int attempt = 0; attempt < 20; ++attempt) {
                frame.view = interaction.view();
                ui.draw(frame, plan);
                if (renderer.draw(interaction.view()) && !ui.presented()) return renderer.visibilityReport().uiElements;
                SDL_Delay(10);
            }
            throw std::runtime_error("GPS details did not settle");
        };
        const auto hidden = elements();
        const auto gps = Point{NavigationLayout(size.x, true, true).left + 43, 40};
        tap(gps);
        // Two rows, each a box and its text.
        expect(elements() == hidden + 4, "The GPS details are hidden");
        tap(gps);
    }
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

void testLayersOnPhoneInLandscape() {
    const Video video;
    constexpr chart::Point size{720, 324};
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Phone layers test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                         int(size.x), int(size.y), SDL_WINDOW_VULKAN), SDL_DestroyWindow);
    if (!window) throw std::runtime_error(SDL_GetError());
    chart::Renderer renderer(window.get(), {.samples = 1});
    const auto layers = overlayLayers();
    chart::LayerMenu menu;
    menu.setTouch(true);
    menu.setViewport(size);
    menu.setEntries(layers);
    menu.handle(key(SDLK_l, KMOD_SHIFT));
    presentMenu(menu, renderer);
    const auto drag = [&](chart::Point from, chart::Point to) {
        menu.handle(finger(SDL_FINGERDOWN, from, size));
        menu.handle(finger(SDL_FINGERMOTION, to, size));
        menu.handle(finger(SDL_FINGERUP, to, size));
        presentMenu(menu, renderer);
    };
    // Two columns of four layers. The second row of the right one is the sixth.
    drag({500, 130}, {500, 130});
    drag({500, 130}, {300, 134});
    drag({100, 82}, {100, 82});
    const chart::Point apply{647, 275};
    drag(apply, apply);
    expect(!menu.open(), "Apply was out of reach");
    const auto changes = menu.takeChanges();
    expect(changes.size() == 2 && changes[0].id == layers[5].id && changes[1].id == layers[8].id,
           "Fingers changed other layers than they touched");
}

// Geographic information adds one tile before Settings. The fixture has
// neither a vessel position nor an original raster sheet.
#ifdef CHART_API_HAS_FEATURE_DATABASE
constexpr int baseSettingsTile = 17;
#else
constexpr int baseSettingsTile = 16;
#endif
// Routes follows the ruler. Settings, Full screen, Man overboard and Exit end the grid.
#ifdef CHART_API_CHART_QUERIES
constexpr int routeTile = 3, magnificationTile = 4, settingsTile = baseSettingsTile + 1;
#else
constexpr int magnificationTile = 3, settingsTile = baseSettingsTile;
#endif
constexpr int menuTiles = settingsTile + 4;

void testViewerUiByTouch() {
    using namespace chart;
    using namespace chart::app;
    const Video video;
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Phone test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                         360, 720, SDL_WINDOW_VULKAN), SDL_DestroyWindow);
    if (!window) throw std::runtime_error(SDL_GetError());
    Renderer renderer(window.get(), {.samples = 1});
    SelectionInspector inspector(5, {});
    ViewerLayers layers;
    LayerMenuOptions options;
    options.offline = true;
    ViewerUi ui(renderer, inspector, false, layers, options, TouchMode::on);
    const Bounds bounds{-10000, -10000, 10000, 10000};
    Interaction interaction(window.get(), bounds, true, false, {}, 0, 0, false, {});
    UiFrame frame{.logical = windowSize(window.get()), .palette = ChartPalette::day};
    frame.view = interaction.view();
    const ActivePlan plan;
    const auto present = [&] {
        for (int attempt = 0; attempt < 10; ++attempt) {
            SDL_PumpEvents();
            ui.draw(frame, plan);
            if (renderer.draw(interaction.view())) {
                if (ui.presented()) continue;
                return;
            }
            SDL_Delay(10);
        }
        throw std::runtime_error("Phone controls did not settle");
    };
    // The viewer intercepts settings and routing shortcuts before ViewerUi.
    bool settingsRequested = false;
#ifdef CHART_API_CHART_QUERIES
    RoutePlanner planner;
    ui.planner = &planner;
#endif
    const auto tap = [&](Point at) {
        for (const auto type : {SDL_FINGERDOWN, SDL_FINGERUP}) {
            ui.handle(finger(type, at, frame.logical), frame.logical, interaction);
            while (const auto typed = ui.takeInput()) {
                if (typed->type == SDL_KEYDOWN && typed->key.keysym.sym == SDLK_F6) {
                    settingsRequested = true;
                    continue;
                }
#ifdef CHART_API_CHART_QUERIES
                const auto key=typed->key.keysym;
                if ((key.mod & KMOD_CTRL) && (key.mod & KMOD_ALT)) {
                    if (key.sym == SDLK_q) ui.openRoutes(interaction.engine());
                    continue;
                }
#endif
                ui.handle(*typed, frame.logical, interaction);
            }
        }
        present();
    };
    present();
    const Point menu{326, 720 - ui.statusHeight() - 32};
    // The phone grid compresses its rows to keep the 48 px header and
    // both margins on screen as additional tools become available.
    const auto tile = [&](int index, int count) {
        const auto bottom = frame.logical.y - ui.statusHeight();
        const auto available = bottom - 48. - 16.;
        const auto columns = (count + 1) / 2 * 60 > available ? 3 : 2;
        const auto rows = (count + columns - 1) / columns;
        const auto stride = std::min(60., available / rows);
        const auto top = bottom - 8 - stride * rows;
        return Point{(index % columns + .5) * frame.logical.x / columns, top + stride * (index / columns + .5)};
    };
    tap(menu);
    tap(tile(settingsTile, menuTiles));
    expect(settingsRequested && !ui.touchControls().menuOpen(), "Settings did not request setup by finger");
#ifdef CHART_API_CHART_QUERIES
    tap(menu);
    tap(tile(routeTile, menuTiles));
    expect(planner.open(), "Routes could not be opened by finger");
    tap({194, 94});
    tap({194, 94});
    tap({72, frame.logical.y-12});
    expect(planner.draft().points.empty(), "GPS or status tap edited the route");
    tap({130, 270});
    expect(planner.draft().points.size() == 1, "A chart tap did not add a point");
    tap({32, frame.logical.y - ui.statusHeight() - planner.height() + 24});
    expect(!planner.open(), "Could not close the route editor");
    tap(menu);
    tap(tile(0,menuTiles));
    expect(ui.menuOpen(),"Layers unavailable after route planning");
    ui.handle(key(SDLK_ESCAPE),frame.logical,interaction);
    present();
#endif
    tap(menu);
    tap(tile(0, menuTiles));
    expect(ui.menuOpen(), "Layers could not be opened by finger");
    ui.handle(key(SDLK_ESCAPE), frame.logical, interaction);
    present();
    tap(menu);
    tap(tile(1, menuTiles));
    expect(ui.menuOpen(), "Chart packs could not be opened by finger");
    ui.handle(key(SDLK_ESCAPE), frame.logical, interaction);
    present();
    tap(menu);
    tap(tile(2, menuTiles));
    expect(ui.measure().open(), "Measuring could not be started by finger");
    ui.handle(key(SDLK_ESCAPE), frame.logical, interaction);
    present();
    tap(menu);
    tap(tile(magnificationTile, menuTiles));
    expect(layers.magnification == Magnification{1.5}, "The menu tile does not change the magnification");

    ui.handle(key(SDLK_ESCAPE), frame.logical, interaction);
    for (const auto symbol : {SDLK_EQUALS, SDLK_KP_PLUS}) ui.handle(key(symbol, KMOD_LCTRL), frame.logical, interaction);
    expect(layers.magnification == Magnification{2}, "Ctrl and plus do not enlarge the viewer");
    ui.handle(key(SDLK_MINUS, KMOD_RCTRL), frame.logical, interaction);
    expect(layers.magnification == Magnification{1.75}, "Ctrl and minus do not reduce the viewer");
    ui.handle(key(SDLK_MINUS), frame.logical, interaction);
    expect(layers.magnification == Magnification{1.75}, "Zooming the chart out changed the magnification");
    ui.handle(key(SDLK_0, KMOD_LCTRL), frame.logical, interaction);
    expect(layers.magnification == Magnification{}, "Ctrl and zero do not reset the magnification");
}

// The button among the other controls, and the key under every panel that can cover it.
void testViewerUiManOverboard() {
    using namespace chart;
    using namespace chart::app;
    using Mob = ManOverboard::Action;
    const Video video;
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Man overboard test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                         360, 720, SDL_WINDOW_VULKAN), SDL_DestroyWindow);
    if (!window) throw std::runtime_error(SDL_GetError());
    Renderer renderer(window.get(), {.samples = 1});
    SelectionInspector inspector(5, {});
    ViewerLayers layers;
    ViewerUi ui(renderer, inspector, false, layers, {.offline = true}, TouchMode::on);
    const Bounds bounds{-10000, -10000, 10000, 10000};
    Interaction interaction(window.get(), bounds, true, false, {}, 0, 0, false, {});
    UiFrame frame{.logical = windowSize(window.get()), .palette = ChartPalette::day};
    frame.status.fields.push_back({StatusIcon::scale, "1:24000"});
    const ActivePlan plan;
    navigation::NavigationState feed;
    const auto sail = [&](GeoPoint at) {
        feed.update([&](navigation::State& state) { state.position = navigation::Position{at.latitude, at.longitude}; });
    };
    const auto present = [&] {
        bool moved{};
        // The viewer follows the boat and the mark once the panel is there.
        for (int attempt = 0, drawn = 0; attempt < 20; ++attempt) {
            SDL_PumpEvents();
            ui.tick(interaction, &feed, moved);
            frame.view = interaction.view();
            ui.draw(frame, plan);
            if (renderer.draw(interaction.view()) && !ui.presented() && ++drawn == 3) return;
            SDL_Delay(1);
        }
        throw std::runtime_error("Man overboard controls did not settle");
    };
    const auto press = [&](SDL_Keycode code, Uint16 modifiers = KMOD_NONE) {
        const auto action = ui.handle(key(code, modifiers), frame.logical, interaction);
        present();
        return action;
    };
    const auto tap = [&](Point at) {
        for (const auto type : {SDL_FINGERDOWN, SDL_FINGERUP}) {
            const auto event = finger(type, at, frame.logical);
            if (ui.handle(event, frame.logical, interaction) != ViewerUi::Action::none) continue;
            if (const auto action = interaction.handle(event); action == Interaction::Action::pick)
                ui.handlePick(action, interaction.pickPosition(), true);
        }
        present();
    };
    const auto end = [&] {
        tap(ui.manOverboard().control(Mob::end).center());
        tap(ui.manOverboard().control(Mob::remove).center());
        expect(!ui.manOverboard().active() && ui.manOverboard().button().valid(), "The mark could not be ended");
    };
    const auto& mob = ui.manOverboard();
    const GeoPoint boat{.03, .02};
    sail(boat);
    present();

    // One tap marks the boat and brings it into view, together with the way back.
    layers.follow = true;
    tap(mob.button().center());
    expect(mob.mark() && mob.mark()->position == boat && !layers.follow, "One tap did not mark the boat");
#ifdef CHART_API_CHART_QUERIES
    RoutePlanner planner;
    ui.planner = &planner;
    planner.show(interaction.engine());
    present();
    expect(press(SDLK_ESCAPE) == ViewerUi::Action::redraw && mob.control(Mob::remove).valid() && planner.open(),
           "Hidden route panel intercepted MOB confirmation");
    press(SDLK_ESCAPE);
    planner.hide(interaction.engine());
    ui.planner = nullptr;
#endif
    sail(geodesicDirect(boat, 40, 900));
    present();
    const auto inView = [&](GeoPoint other) {
        const ChartCoordinates camera(interaction.view(), frame.logical, frame.logical);
        for (const auto point : {boat, other}) {
            const auto at = camera.screenAtGeo(point);
            expect(at.x > 0 && at.x < frame.logical.x && at.y > 130 && at.y < mob.panel().south, "The boat or the mark is not in view");
        }
    };
    inView(geodesicDirect(boat, 40, 900));
    // The chart stays where the user moves it, until Show brings both back.
    const auto framed = interaction.view();
    interaction.handle(key(SDLK_LEFT));
    ui.releaseManOverboard();
    present();
    expect(interaction.view().center != framed.center, "The chart does not stay where the user moves it");
    tap(mob.control(Mob::show).center());
    expect(std::abs(interaction.view().center.x - framed.center.x) < 1, "Show did not bring the mark back");
    // Moving the mark holds the chart still. Giving that up follows the boat again.
    tap(mob.control(Mob::move).center());
    const auto still = interaction.view();
    sail(geodesicDirect(boat, 40, 9000));
    present();
    expect(mob.placing() && interaction.view() == still, "The chart slipped away while placing the mark");
    tap(mob.control(Mob::back).center());
    inView(geodesicDirect(boat, 40, 9000));
    // Esc asks to end. It must not close the viewer.
    expect(press(SDLK_ESCAPE) == ViewerUi::Action::redraw && mob.control(Mob::remove).valid(), "Esc closed the viewer");
    expect(press(SDLK_ESCAPE) == ViewerUi::Action::redraw && !mob.control(Mob::remove).valid(), "Esc did not go back");
    end();

    // The key works under every panel, and closes it.
    const auto openMenu = [&] { tap({326, frame.logical.y - ui.statusHeight() - 32}); };
    const std::vector<std::function<void()>> panels{
        [&] { press(SDLK_l, KMOD_SHIFT); }, [&] { press(SDLK_k, KMOD_CTRL); }, [&] { press(SDLK_F10); },
        openMenu, [&] { press(SDLK_m); }};
    for (std::size_t i = 0; i < panels.size(); ++i) {
        panels[i]();
        expect(ui.measure().open() || !mob.button().valid(), "Panel " + std::to_string(i) + " did not open");
        press(SDLK_SPACE, KMOD_LCTRL);
        expect(mob.active() && mob.panel().valid() && !ui.menuOpen() && !ui.measure().open(),
               "The key does not work under panel " + std::to_string(i));
        end();
    }

    // The keypad of the viewer goes away with the key. Nothing else asks for a second frame.
    frame.status.editor = "Safety contour (m) 5_";
    present();
    expect(ui.touchControls().keypadOpen() && !mob.button().valid(), "The keypad did not open");
    frame.status.editor.clear();
    bool ignored{};
    (void)ui.handle(key(SDLK_PAUSE), frame.logical, interaction);
    ui.tick(interaction, &feed, ignored);
    ui.draw(frame, plan);
    expect(mob.panel().valid(), "The panel waits for another frame after the keypad");
    present();
    end();

    // Without a position the next tap on the chart sets the mark, instead of inspecting there.
    feed.clear();
    present();
    tap(mob.button().center());
    expect(mob.placing(), "The panel does not ask for the position");
    const auto view = interaction.view();
    const Point spot{120, 260};
    tap(spot);
    expect(!mob.placing(), "The tap did not set the mark");
    const auto set = ChartCoordinates(view, frame.logical, frame.logical).screenAtGeo(*mob.mark()->position);
    expect(std::hypot(set.x - spot.x, set.y - spot.y) < 1, "The tap set the mark somewhere else");
    end();

    // The button never hides, never shrinks and covers no other control in any window.
    for (const Point size : {Point{320, 480}, Point{320, 568}, Point{360, 640}, Point{430, 932}, Point{480, 272}, Point{568, 320},
                             Point{640, 360}, Point{800, 480}, Point{1280, 800}, Point{1920, 1080}}) {
        frame.logical = size;
        for (const auto* open : {"", " while measuring", " beside a panel"}) {
            const bool measuring = std::string_view(open) == " while measuring";
            if (layers.measure != measuring) (void)ui.handle(key(SDLK_m), size, interaction);
            layers.geoPanel = std::string_view(open) == " beside a panel";
            ui.draw(frame, plan);
            ui.draw(frame, plan);
            const auto name = std::to_string(int(size.x)) + "x" + std::to_string(int(size.y)) + open;
            const auto button = mob.button();
            const NavigationLayout box(size.x, true, true);
            expect(button.valid() && button.east - button.west >= 48 && button.north - button.south >= 48 && button.west >= 0 &&
                   button.south >= 0 && button.east <= size.x, "The man overboard button is missing at " + name);
            for (const auto& other : {Bounds{box.left, box.top, box.right, box.top + 70}, ui.measure().button(), ui.measure().panel(),
                                      ui.touchControls().buttons(), ui.geographyPanel(size),
                                      Bounds{0, size.y - ui.statusHeight() - ui.piano().height(), size.x, size.y}})
                expect(!other.valid() || !button.intersects(other), "The man overboard button covers another control at " + name);
        }
    }
    layers.geoPanel = false;
    frame.batchMode = true;
    ui.draw(frame, plan);
    expect(!mob.button().valid(), "A batch render shows the button");
}

// A desktop without a touchscreen, or one Windows has not reported yet.
void testViewerUiByMouse() {
    using namespace chart;
    using namespace chart::app;
    const Video video;
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Desktop test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                         1000, 700, SDL_WINDOW_VULKAN), SDL_DestroyWindow);
    if (!window) throw std::runtime_error(SDL_GetError());
    Renderer renderer(window.get(), {.samples = 1});
    for (const auto mode : {TouchMode::automatic, TouchMode::off}) {
        SelectionInspector inspector(5, {});
        ViewerLayers layers;
        ViewerUi ui(renderer, inspector, false, layers, {.offline = true}, mode);
        Interaction interaction(window.get(), {-10000, -10000, 10000, 10000}, true, false, {}, 0, 0, false, {});
        UiFrame frame{.logical = windowSize(window.get()), .palette = ChartPalette::day};
        frame.view = interaction.view();
        const ActivePlan plan;
        const auto present = [&] {
            for (int attempt = 0; attempt < 10; ++attempt) {
                SDL_PumpEvents();
                ui.draw(frame, plan);
                if (renderer.draw(interaction.view())) {
                    if (ui.presented()) continue;
                    return;
                }
                SDL_Delay(10);
            }
            throw std::runtime_error("Desktop controls did not settle");
        };
        // The key that a click types.
        const auto click = [&](double x, double y) {
            for (const auto type : {SDL_MOUSEBUTTONDOWN, SDL_MOUSEBUTTONUP})
                ui.handle(mouseButton(type, int(x), int(y)), frame.logical, interaction);
            const auto typed = ui.takeInput();
            present();
            return typed ? typed->key.keysym.sym : SDLK_UNKNOWN;
        };
        present();
        const bool shown = mode == TouchMode::automatic;
        const auto x = frame.logical.x - 34, bottom = frame.logical.y - ui.statusHeight() - 32;
        expect(click(x, bottom - 112) == (shown ? SDLK_PLUS : SDLK_UNKNOWN), "Wrong zoom in button for a mouse");
        expect(click(x, bottom - 56) == (shown ? SDLK_MINUS : SDLK_UNKNOWN), "Wrong zoom out button for a mouse");
        // The first tile of the menu opens Layers.
        click(x, bottom);
        constexpr int columns = 4;
        const auto top = frame.logical.y - ui.statusHeight() - 8 - 60. * ((menuTiles + columns - 1) / columns);
        expect(click(200, top + 30) == (shown ? SDLK_l : SDLK_UNKNOWN), "Wrong menu button for a mouse");
        // Numbers come from the keyboard, so nothing may type into the editor.
        frame.status.editor = "Safety contour (m) 5_";
        present();
        expect(click(x, bottom - 112) == SDLK_UNKNOWN, "The zoom button typed into the editor");
    }
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--visual") {
            testPagingThroughRuntimeLayers();
            testNumericPointerAndKeyboard();
            testViewerUiPresentation();
            testViewerUiOverzoom();
            testEnlargedHome();
            testViewerUiMeasure();
            testLayersOnPhoneInLandscape();
            testViewerUiByTouch();
            testViewerUiManOverboard();
            testViewerUiByMouse();
            std::cout << "Layer menu paging, numeric controls, Apply, viewer UI presentation, overzoom, measuring, touch and mouse passed\n";
            return 0;
        }
        expect(argc == 1, "Usage: layer-menu-tests [--visual]");
        testLargeRuntimeList();
        testChangingRegistration();
        testCancelAndShowAll();
        testNumericStaging();
        testViewerLayers();
        testMeasureLayer();
        testMagnification();
        testMagnificationLayers();
        std::cout << "Layer menu registration, staged visibility and numeric controls passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
