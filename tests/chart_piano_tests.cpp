#include "charts/chart_plan.hpp"
/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "ui/chart_piano.hpp"
#include <chart_api/chart/language.hpp>
#include "render/overlay_scene.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>

namespace {
using namespace chart;

void expect(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

SDL_Event finger(Uint32 type, Point p, Point size, Uint32 time, SDL_FingerID id = 1) {
    SDL_Event e{};
    e.type = type;
    e.tfinger.touchId = 1;
    e.tfinger.fingerId = id;
    e.tfinger.timestamp = time;
    e.tfinger.x = p.x / size.x;
    e.tfinger.y = p.y / size.y;
    return e;
}

const OverlayAnnotation* label(const OverlayBatch& batch, std::string_view name) {
    for (const auto& item : batch.upsert) {
        const auto* text = std::get_if<OverlayAnnotation>(&item.geometry);
        if (text && text->text == name) return text;
    }
    return nullptr;
}

Point position(const OverlayBatch& batch, std::string_view name) {
    const auto* text = label(batch, name);
    if (!text) throw std::runtime_error("Missing chart piano label " + std::string(name));
    return text->position;
}

void controls() {
    ChartPiano piano;
    const Point size{800, 480};
    const Bounds bounds{-1,-1,1,1};
    const std::vector<ChartStackEntry> stack{{"US3BASE1", 100000, 3, bounds}, {"peru:112", 100000, 3, bounds},
        {"US5PORT1", 10000, 5, bounds}, {"openseamap:b5_0_500000000", 20000, 5, bounds}};
    Chart active;
    active.name = "US5PORT1";
    ActivePlan plan;
    plan.charts.push_back({&active});
    piano.setStack(stack, plan);
    piano.layout(size, 0, ChartPalette::day, true);
    OverlayScene scene;
    const auto render = [&] {
        auto batch = piano.draw();
        expect(batch.has_value(), "Piano did not redraw");
        expect(scene.apply(batch->ui).rejected.empty(), "Invalid overlay");
        scene.project(ChartCoordinates({}, size, {1200,720}), {}, size, {}, 0);
        scene.present();
        piano.presented(scene.resourceLimited());
        return std::move(batch->ui);
    };
    auto batch = render();
    expect(!piano.draw(), "Stationary keys should reuse their overlays");
    const auto port = position(batch, "US5PORT1");
    const auto base = position(batch, "US3BASE1");
    const auto sheet = position(batch, "peru:112");
    expect(port.x < position(batch, "OSEA B5").x && base.x < sheet.x && port.x < base.x,
           "Chart keys lost scale order or merged equal scales");
    const auto keyColor = [&](Point p) {
        for (const auto& item : batch.upsert) {
            const auto* path = std::get_if<OverlayScreenPath>(&item.geometry);
            if (!path || !path->closed) continue;
            Bounds box;
            for (auto point : path->points) box.include(point);
            if (box.center().x != p.x || !box.contains({p.x, p.y, p.x, p.y})) continue;
            expect(path->cornerRadius > 0, "Chart key lost its smooth rounded corners");
            expect(box.east - box.west >= 44 && box.north - box.south >= 44, "Chart touch target too small");
            const auto fill = item.style.fill;
            return std::array{fill & 255U, (fill >> 8) & 255U, (fill >> 16) & 255U};
        }
        throw std::runtime_error("Missing key background");
    };
    const auto [vr, vg, vb] = keyColor(port);
    const auto [rr, rg, rb] = keyColor(sheet);
    const auto [cr, cg, cb] = keyColor(position(batch, "OSEA B5"));
    expect(vg > vb && vg > vr && rb > rg && rg > rr && cb > cr && cr > cg,
           "Expected green vector, blue raster and violet OSEA keys");
    expect(scene.pickPresented(port, 3).empty(), "Piano appeared in geographic object picks");
    expect(!piano.handle(finger(SDL_FINGERDOWN, {20,20}, size, 1)).consumed, "Map pan was blocked");
    const auto tap = [&](Point p, Uint32 hold = 10) {
        expect(piano.handle(finger(SDL_FINGERDOWN, p, size, 100)).consumed, "Key press leaked");
        auto result = piano.handle(finger(SDL_FINGERUP, p, size, 100 + hold));
        expect(result.consumed, "Key release leaked");
        return result.scale;
    };
    expect(tap(position(batch, "OSEA B5")) == 20000 && piano.quilt()->reference == "openseamap:b5_0_500000000",
           "OSEA band label lost its tile identity or scale");
    piano.releaseReference();
    batch = render();
    const auto initial = piano.quilt();
    expect(tap(base) == 100000 && piano.quilt()->reference == "US3BASE1" && initial->reference.empty(),
           "Tap did not publish the requested scale and immutable identity");
    batch = render();
    expect(tap(port, 550) == 0, "A hold zoomed the map");
    batch = render();
    expect(label(batch, "Quilt") && label(batch, "Only") && label(batch, "Hide"), "Missing touch menu");
    tap(position(batch, "Hide"));
    batch = render();
    expect(piano.quilt()->hidden.contains("US5PORT1") && label(batch, "Hidden"), "Hidden key lost");
    expect(std::ranges::count_if(batch.upsert, [](const DynamicOverlay& item) {
        const auto* path = std::get_if<OverlayScreenPath>(&item.geometry);
        return path && path->cornerMark > 0 && path->cornerRadius > 0;
    }) == 1, "Hidden key lost its rounded corner mark");
    expect(!tap(port) && piano.quilt()->hidden.empty(), "Hidden key cannot be restored");
    batch = render();
    SDL_Event mouse{};
    mouse.button.button = SDL_BUTTON_RIGHT;
    mouse.button.x = sheet.x;
    mouse.button.y = sheet.y;
    mouse.type = SDL_MOUSEBUTTONDOWN;
    expect(piano.handle(mouse).consumed, "Right press leaked");
    mouse.type = SDL_MOUSEBUTTONUP;
    expect(piano.handle(mouse).consumed, "Right release leaked");
    batch = render();
    tap(position(batch, "Only"));
    batch = render();
    expect(piano.quilt()->single && piano.quilt()->reference == "peru:112", "Single chart action failed");

    auto interrupted = stack;
    interrupted[1].available = false;
    piano.setStack(interrupted, {});
    batch = render();
    expect(label(batch, "Unavailable") && tap(sheet) == 0 && piano.quilt()->single,
           "An interrupted sheet lost its manual choice or accepted a new selection");
    piano.setStack(stack, {});
    batch = render();
    expect(!label(batch, "Unavailable") && piano.quilt()->single && piano.quilt()->reference == "peru:112",
           "An available sheet did not recover its selection");

    SDL_Event key{};
    key.type = SDL_KEYDOWN;
    key.key.keysym.sym = SDLK_b;
    expect(!piano.handle(key).consumed, "Bare B toggled the bar");
    key.key.keysym.mod = KMOD_CTRL;
    expect(piano.handle(key).consumed && !piano.enabled(), "Ctrl+B did not hide the bar");
    key.key.repeat = 1;
    piano.handle(key);
    piano.layout(size, 0, ChartPalette::day, true);
    batch = render();
    expect(batch.upsert.empty() && !batch.remove.empty() && piano.quilt()->single &&
           !piano.handle(finger(SDL_FINGERDOWN, sheet, size, 10)).consumed, "Invisible bar changed selection or took touch");
    key.key.repeat = 0;
    piano.handle(key);
    piano.layout(size, 96, ChartPalette::night, true);
    batch = render();
    expect(position(batch, "peru:112").y < size.y - 96, "Piano obstructed the center cursor toolbar");
    tap(position(batch, "Reset"));
    expect(!piano.quilt()->single && piano.quilt()->reference.empty(), "Reset did not restore automatic mode");
    piano.layout(size, 0, ChartPalette::day, false);
    expect(render().upsert.empty(), "A suppressed piano remained on screen");
    const Point small{160, 160};
    piano.layout(small, 36, ChartPalette::day, true);
    const auto compact = position(render(), "US5PORT1");
    expect(compact.y < small.y - 36, "Short window lost the piano above the status bar");
    piano.handle(finger(SDL_FINGERDOWN, compact, small, 100));
    piano.handle(finger(SDL_FINGERUP, compact, small, 650));
    const auto only = position(render(), "Only");
    expect(only.y >= 24 && only.y + 24 < small.y - 36 - piano.height(),
           "Compact piano menu escaped the window or covered its keys");
}

// The keys of a cell in two standards name them, and a tap changes the chart in use.
void editions() {
    const Point size{800, 480};
    ChartPiano piano;
    std::vector<ChartStackEntry> keys{{"FR571260", 10000, 5, {-1, -1, 1, 1}}, {"101FR00571260", 10000, 5, {-1, -1, 1, 1}}};
    for (auto& key : keys) key.sharedCell = "FR571260";
    keys[1].s101 = true;
    const auto choose = [&](std::size_t replaced) {
        keys[0].replaced = replaced == 0;
        keys[1].replaced = replaced == 1;
        piano.setStack(keys, {});
        piano.layout(size, 0, ChartPalette::day, true);
        auto drawing = piano.draw();
        expect(drawing.has_value(), "A new edition choice left the old keys on screen");
        piano.presented({});
        expect(label(drawing->ui, replaced ? "S-101 · Replaced" : "S-57 · Replaced") &&
               label(drawing->ui, replaced ? "S-57 · 1:10000" : "S-101 · 1:10000"), "The keys do not name the chart in use");
        const auto key = position(drawing->ui, keys[replaced].id);
        piano.handle(finger(SDL_FINGERDOWN, key, size, 100));
        piano.handle(finger(SDL_FINGERUP, key, size, 110));
        expect(piano.quilt()->editions == std::set<std::string, std::less<>>{keys[replaced].id}, "A tap did not choose the replaced chart");
    };
    choose(0);
    choose(1);
}

void movingView() {
    const Point size{800, 480};
    const Point moved{700, 200};
    ChartPiano piano;
    Chart cell;
    cell.name = "US5PORT1";
    ActivePlan plan;
    plan.charts.push_back({&cell});
    std::vector<ChartStackEntry> keys{{cell.id(), 10000, 5, {-1, -1, 1, 1}}};
    piano.setStack(keys, plan);
    piano.layout(size, 0, ChartPalette::day, true);
    const auto first = piano.draw();
    const auto key = position(first->ui, cell.id());
    piano.presented({});

    // The previous row stays painted when the camera outruns the loader.
    expect(!piano.current(moved) && piano.handle(finger(SDL_FINGERDOWN, key, size, 10), moved).consumed,
           "An outdated piano press reached the chart");
    piano.layout(size, 0, ChartPalette::day, true);
    expect(!piano.draw() && piano.height() == 56, "A pan removed the last complete row");
    keys.front().bounds.west = -.7;
    ActivePlan loading;
    loading.pending.push_back(cell.id());
    piano.setStack(keys, loading, moved);
    piano.handle(finger(SDL_FINGERUP, key, size, 100), moved);
    expect(piano.current(moved) && !piano.draw() && piano.quilt()->reference.empty(),
           "New coverage changed button artwork or accepted an outdated press");

    piano.setStack(keys, plan, moved);
    expect(!piano.draw(), "Page replacement flashed the active chart indicator");
    piano.handle(finger(SDL_FINGERDOWN, key, size, 200), moved);
    const auto press = piano.draw();
    expect(press && press->coverage.upsert.size() == 1 &&
           std::get<OverlayPolygon>(press->coverage.upsert.front().geometry).rings.front().front().longitude == -.7,
           "Coverage preview did not use the latest clipped footprint");
    for (const auto& item : press->ui.upsert) {
        expect(std::holds_alternative<OverlayAnnotation>(item.geometry) ||
               std::holds_alternative<OverlayScreenPath>(item.geometry), "World geometry leaked into UI");
    }
    piano.presented({});
    piano.cancel();
    const auto cancel = piano.draw();
    expect(cancel && cancel->coverage.remove.size() == 1, "Piano left a stale coverage highlight");
    piano.setStack({}, {}, moved);
    piano.layout(size, 0, ChartPalette::day, true);
    const auto empty = piano.draw();
    expect(empty && empty->ui.upsert.empty() && !empty->ui.remove.empty() && !piano.height(),
           "A confirmed empty stack left stale keys visible");
}

void gestures() {
    const Point size{320, 240};
    ChartPiano piano;
    std::vector<ChartStackEntry> many;
    for (int i = 0; i < 12; ++i) many.push_back({"cell" + std::to_string(i), unsigned(1000 + i), 5, {-1,-1,1,1}});
    piano.setStack(many, {});
    piano.layout(size, 0, ChartPalette::day, true);
    const auto p = position(piano.draw()->ui, "cell0");
    const auto send = [&](Uint32 type, Point pos, int id = 1) {
        return piano.handle(finger(type, pos, size, 5, id));
    };
    send(SDL_FINGERDOWN, p);
    send(SDL_FINGERUP, p);
    expect(piano.quilt()->reference.empty(), "Unpresented control was active");
    piano.presented({});
    send(SDL_FINGERDOWN, p);
    send(SDL_FINGERMOTION, {p.x - 65, p.y});
    send(SDL_FINGERUP, {p.x - 65, p.y});
    auto batch = piano.draw();
    expect(label(batch->ui, "cell1") && !label(batch->ui, "cell0") && piano.quilt()->reference.empty(),
           "Swipe activated a key instead of advancing the page");
    piano.presented({});
    send(SDL_FINGERDOWN, p);
    send(SDL_FINGERDOWN, p, 2);
    send(SDL_FINGERUP, p);
    send(SDL_FINGERUP, p, 2);
    expect(piano.quilt()->reference.empty(), "Multitouch activated a chart");
    send(SDL_FINGERDOWN, p);
    many.erase(many.begin());
    piano.setStack(many, {});
    batch = piano.draw();
    piano.presented({});
    send(SDL_FINGERUP, p);
    expect(piano.quilt()->reference.empty(), "A streamed replacement stole a tap");
    send(SDL_FINGERDOWN, p);
    send(SDL_FINGERMOTION, {p.x, p.y - 60});
    send(SDL_FINGERUP, p);
    expect(piano.quilt()->reference.empty(), "A drag out and back activated a key");
    piano.layout({160,160}, 0, ChartPalette::day, true);
    batch = piano.draw();
    for (const auto& item : batch->ui.upsert) {
        if (auto* path = std::get_if<OverlayScreenPath>(&item.geometry)) {
            for (const auto point : path->points) {
                expect(point.x >= 0 && point.x <= 160 && point.y >= 0 && point.y <= 160,
                       "Control escaped the minimum-size display");
            }
        }
    }
}

} // namespace

int main() {
    try {
        controls();
        editions();
        movingView();
        gestures();
        ui::selectLanguage("ja");
        ChartPiano localized;
        localized.setStack({{"Layers", 10000, 5, {-1,-1,1,1}}}, {});
        localized.layout({800, 480}, 0, ChartPalette::day, true);
        const auto drawing = localized.draw();
        expect(drawing && label(drawing->ui, "自動") && label(drawing->ui, "Layers"),
               "Translate the piano controls while preserving chart identifiers");
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
