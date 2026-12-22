/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "ui/status_bar.hpp"
#include "ui/chart_piano.hpp"
#include "ui/touch_crosshair.hpp"
#include "render/overlay_scene.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>

namespace {
using namespace chart;
using namespace chart::app;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

SDL_Event key(SDL_Keycode symbol, Uint16 mod = 0, bool repeat = false) {
    SDL_Event event{};
    event.type = SDL_KEYDOWN;
    event.key.keysym.sym = symbol;
    event.key.keysym.mod = mod;
    event.key.repeat = repeat;
    return event;
}

SDL_Event finger(Uint32 type, double y) {
    SDL_Event event{};
    event.type = type;
    event.tfinger.touchId = 1;
    event.tfinger.fingerId = 2;
    event.tfinger.x = .5;
    event.tfinger.y = y;
    return event;
}

bool contains(const OverlayBatch& batch, std::string_view value) {
    return std::ranges::any_of(batch.upsert, [&](const auto& item) {
        const auto* label = std::get_if<OverlayAnnotation>(&item.geometry);
        return label && label->text.find(value) != std::string::npos;
    });
}

void statusBar() {
    StatusBar bar;
    ChartPiano piano;
    OverlayScene scene;
    auto palette = ChartPalette::day;
    Point size{800, 480};
    StatusContent content;
    content.fields = {{StatusIcon::scale, "1:24000"}, {StatusIcon::chart, "US5PORT1"},
                      {StatusIcon::loading, "2/5", StatusPriority::activity, "Loading charts (2/5 complete)"}};
    content.progress = .4;
    const auto render = [&] {
        auto batch = bar.draw(size, palette, content);
        expect(batch.has_value(), "Missing status update");
        for (const auto& item : batch->upsert) {
            expect(!item.policy.pickable, "Status item became pickable");
            if (const auto* label = std::get_if<OverlayAnnotation>(&item.geometry)) {
                expect(label->position.x + label->maxWidthPixels <= size.x, "Status text outside the window");
            }
            if (const auto* path = std::get_if<OverlayScreenPath>(&item.geometry)) {
                for (const auto p : path->points) {
                    expect(p.x >= 0 && p.x <= size.x && p.y >= size.y - bar.height() && p.y <= size.y,
                           "Status path left its row");
                }
            }
        }
        expect(scene.apply(*batch).rejected.empty(), "Invalid status geometry");
        scene.project(ChartCoordinates({}, size, {size.x * 1.5, size.y * 1.5}), {}, size, {}, 0);
        scene.present();
        bar.presented(scene.resourceLimited());
        expect(scene.resourceLimited().empty(), "Missing text or icon at fractional DPI");
        return std::move(*batch);
    };
    const auto first = render();
    expect(bar.enabled() && bar.height() == 36 && contains(first, "1:24000") && contains(first, "2/5"),
           "Initial scale or loading progress missing");
    expect(!bar.draw(size, palette, content), "An unchanged row rebuilt its overlays");
    content.fields[1].text = "US5PORT2";
    const auto delta = render();
    expect(delta.upsert.size() == 1 && contains(delta, "US5PORT2") && delta.remove.empty(),
           "A single label change rebuilt unrelated icons or labels");
    expect(!bar.reject().remove.empty() && !bar.height(), "Rejected row left a dead strip");
    expect(contains(render(), "1:24000"), "Rejected row did not recover");
    expect(!bar.handle(key(SDLK_s)) && !bar.handle(key(SDLK_s, KMOD_CTRL | KMOD_SHIFT)),
           "Status shortcut took a different key combination");
    expect(bar.handle(key(SDLK_s, KMOD_CTRL, true)) && bar.enabled(), "Key repeat changed the status bar");
    expect(!bar.handle(finger(SDL_FINGERDOWN, .5)), "The bar blocked a map gesture");

    piano.setStack({{"US5PORT1", 24000, 5, {-1,-1,1,1}}}, {});
    const auto layout = [&] {
        piano.layout(size, bar.height(), palette, true);
        const auto batch = piano.draw();
        expect(batch && !batch->ui.upsert.empty(), "Piano failed to follow the bar");
        const auto& strip = std::get<OverlayScreenPath>(batch->ui.upsert.front().geometry);
        const auto bottom = std::ranges::max_element(strip.points, {}, &Point::y)->y;
        expect(bottom == size.y - bar.height(), "Piano overlaps the bar or left a gap");
    };
    layout();
    const auto tap = [&] {
        expect(bar.handle(finger(SDL_FINGERDOWN, .98)) && bar.handle(finger(SDL_FINGERUP, .98)),
               "Tap leaked through the status bar");
    };
    tap();
    expect(bar.expanded() && contains(render(), "Loading charts (2/5 complete)"), "Full status missing");
    layout();
    expect(bar.handle(key(SDLK_ESCAPE)) && !bar.expanded(), "Escape left the status panel open");
    render();
    tap();
    expect(contains(render(), "Packs"), "Expanded status lacks the touch pack entry");
    auto packs = finger(SDL_FINGERDOWN, .98);
    packs.tfinger.x = .9f;
    expect(bar.handle(packs), "Pack control failed to capture initial touch");
    packs.type = SDL_FINGERUP;
    expect(bar.handle(packs) && bar.takePackRequest() && !bar.takePackRequest() && !bar.expanded(),
           "Pack button failed to issue exactly one request");
    render();
    expect(bar.handle(key(SDLK_s, KMOD_CTRL)) && !bar.enabled(), "Ctrl+S did not hide the bar");
    const auto hidden = render();
    expect(!bar.height() && hidden.upsert.empty() && !hidden.remove.empty() &&
           !bar.handle(finger(SDL_FINGERDOWN, .98)), "Hidden bar left geometry or active hit areas");
    layout();

    content.editor = "Safety contour (m) 12_";
    content.validation = "Invalid contour";
    const auto editor = render();
    expect(contains(editor, "12_") && contains(editor, "Invalid contour"), "Opt-out hid safety entry");
    size = {160,160};
    content.validation = "Safety contour requires a depth between 0 and 10000000 metres";
    expect(contains(render(), "metres") && bar.height() <= size.y, "Narrow editor cut the validation message");
    content.editor.clear();
    content.validation.clear();
    render();
    expect(!bar.height() && !bar.enabled(), "Closing safety entry re-enabled the bar");

    bar.handle(key(SDLK_s, KMOD_CTRL));
    size = {160,160};
    palette = ChartPalette::night;
    content.fields = {{StatusIcon::center, "42.33450°N  71.00350°W"}, {StatusIcon::scale, "1:24000"}};
    const auto narrow = render();
    expect(!contains(narrow, "42.33") && contains(narrow, "1:24000"), "Position cut in half");
    expect(bar.handle(finger(SDL_FINGERDOWN, .98)) && bar.handle(finger(SDL_FINGERMOTION, .5)) &&
           bar.handle(finger(SDL_FINGERUP, .98)) && !bar.expanded(), "A drag activated the bar");
    content.fields.push_back({StatusIcon::warning, "No contour", StatusPriority::safety});
    content.fields.push_back({StatusIcon::selection, "航路 Österreich · Δοκιμή", StatusPriority::selection});
    expect(contains(render(), "No contour"), "Urgent information lost on small screens");
    expect(bar.handle(key(SDLK_F10)) && bar.expanded(), "No keyboard access to details");
    bool found = false;
    for (int i = 0; i < 20 && bar.expanded(); ++i) {
        found |= contains(render(), "航路");
        tap();
    }
    expect(found && !bar.expanded(), "Detailed paging dropped UTF-8 or never closed");
    render();
    content = {};
    expect(render().upsert.empty() && !bar.height(), "Batch mode left a status bar");
}

} // namespace

int main() {
    try {
        statusBar();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
