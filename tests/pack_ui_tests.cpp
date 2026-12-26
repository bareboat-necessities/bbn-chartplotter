// Exercise the SDL panel and worker without a Vulkan device or network.
#include "packs/manager.hpp"
#include "packs/noaa_agreement.hpp"
#include "portrayal/palette.hpp"
#include "render/renderer.hpp"
#include "ui/pack_manager.hpp"

#include <SDL.h>

#include <atomic>
#include <chrono>
#include <iostream>
#include <map>
#include <stdexcept>
#include <thread>

namespace {
using namespace chart;
std::map<std::string, Point> buttons;
std::atomic_int downloads{}, installs{}, onlineRequests{}, offlineRequests{};
std::atomic_bool checked{};

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
} // namespace

int bbn::packs::run(const std::vector<std::string>& args, std::ostream& out, const std::atomic_bool* cancel,
                    const Console&) {
    expect(cancel, "Missing cancellation flag");
    if (args.front() == "--list-packs" || args.front() == "--list-installed-packs") {
        if (args.front() == "--list-packs") ++onlineRequests;
        else if (args.back() == "--offline") ++offlineRequests;
        out << R"({"available_space":5000000000,"packs":[
            {"id":"osea-japan","name":"Japan","type":"vector","installed_revision":"1",
             "revision":"2","terrain":"osea-japan-3d","coverage":{"type":"MultiPolygon",
             "coordinates":[[[[135,30],[142,30],[142,40],[135,40],[135,30]]]]}},
            {"id":"other","name":"Other","type":"vector","revision":"1","installed_revision":"1"}
        ]})";
    } else if (args == std::vector<std::string>{"--download-pack", "osea-japan", "--with-3d"}) {
        if (++downloads == 1) {
            while (!cancel->load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return 1;
        }
    } else if (args == std::vector<std::string>{"--install-pack", "東京.bbnpak"}) {
        out << "1/2 bytes\n2/2 bytes\nChecking osea-japan\n" << std::flush;
        while (!checked && !cancel->load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ++installs;
    } else if (args == std::vector<std::string>{"--install-pack","east.bbnpak"}) return agreementRequired;
    else if (args == std::vector<std::string>{"--install-pack","east.bbnpak","--accept-noaa-enc"}) ++installs;
    else throw std::runtime_error("Unexpected pack operation");
    return 0;
}

// This target links only the panel and coordinate transforms.
class chart::Renderer::Impl {};
chart::Renderer::Renderer(SDL_Window*, RendererOptions) {}
chart::Renderer::~Renderer() = default;
chart::OverlayBatchResult chart::Renderer::applyUiBatch(OverlayBatch batch) {
    buttons.clear();
    for (const auto& d : batch.upsert)
        if (auto p = std::get_if<OverlayAnnotation>(&d.geometry)) buttons[p->text] = p->position;
    return {};
}

namespace {
void exercise() {
    app::PackManager panel(false);
    Renderer renderer(nullptr);
    const Point size{800, 480};
    auto draw = [&] {
        panel.draw(renderer, size, ChartPalette::day, {.center = toProjected({140,35})}, {});
    };
    auto pump = [&] {
        SDL_Event e{};
        expect(SDL_WaitEventTimeout(&e, 3000), "Pack worker did not notify the viewer");
        expect(panel.handle(e, size), "Worker event escaped to the chart");
        draw();
    };
    // One update can deliver the news of several events. Wait for the state.
    auto await = [&](const char* text) {
        while (!buttons.contains(text)) pump();
    };
    const auto done = "Done. Reopen the viewer to refresh chart coverage.";
    auto tap = [&](std::string s) {
        if (!buttons.contains(s)) throw std::runtime_error("Missing control " + s);
        auto p = buttons.at(s);
        SDL_Event e{};
        e.tfinger.touchId = 1;
        e.tfinger.fingerId = 2;
        e.tfinger.x = float(p.x/size.x);
        e.tfinger.y = float(p.y/size.y);
        e.type = SDL_FINGERDOWN;
        expect(panel.handle(e, size), "Finger down escaped");
        e.type = SDL_FINGERUP;
        expect(panel.handle(e, size), "Finger up escaped");
        draw();
    };
    panel.show();
    pump();
    expect(buttons.contains("Other · Saved"), "Initial catalogue lacks installed item");
    tap("Center");
    expect(!buttons.contains("Other · Saved"), "Center selection included an unrelated region");
    tap("Japan · Update");
    tap("Charts + 3D");
    tap("Pause");
    pump();
    tap("Resume");
    pump();
    expect(downloads == 2, "Resume lost selection or terrain");
    tap("Back");
    tap("Close");
    SDL_Event e{};
    e.type = SDL_DROPFILE;
    e.drop.file = SDL_strdup("東京.bbnpak");
    expect(panel.handle(e, size), "Drop unhandled");
    draw();
    expect(installs == 0, "File installed without confirmation");
    tap("Install");
    // A long step stays visible although it follows the last byte count at once.
    await("Checking osea-japan");
    checked = true;
    await(done);
    expect(installs == 1 && offlineRequests == 1 && onlineRequests == 2, "USB install requested a network refresh");
    auto dropEast = [&] {
        e.drop.file = SDL_strdup("east.bbnpak");
        expect(panel.handle(e,size),"Drop unhandled");
        draw();
        tap("Install");
        await("Decline");
        expect(!buttons.contains("I agree"),"Premature agreement");
    };
    dropEast();
    tap("Decline");
    expect(installs==1,"Decline activated NOAA");
    dropEast();
    tap("Next");
    tap("Previous");
    for (int i=0; buttons.contains("Next") && i<100; ++i) tap("Next");
    tap("I agree");
    await(done);
    expect(installs==2 && offlineRequests==2,"Consent lost the selected USB pack");
    tap("Close");
    expect(!panel.open() && buttons.empty(), "Pack overlays leaked");
}
}

int main() {
    try {
        SDL_SetMainReady();
        expect(SDL_Init(SDL_INIT_EVENTS) == 0, SDL_GetError());
        exercise();
        SDL_Quit();
        std::cout << "Pack manager SDL event test passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
