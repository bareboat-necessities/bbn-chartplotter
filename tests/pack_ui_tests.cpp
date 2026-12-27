// Exercise the SDL panel and worker without a Vulkan device or network.
#include "packs/noaa_agreement.hpp"
#include "portrayal/palette.hpp"
#include <bbn/chart/drawing.hpp>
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

namespace api = bbn::chart;
api::Result<api::PackReport> process(const api::PackRequest& args, std::stop_token stop, std::ostream& out) {
    using enum api::PackAction;
    expect(stop.stop_possible(), "Missing cancellation flag");
    api::PackReport result;
    if (args.action == available || args.action == installed) {
        if (args.action == available) ++onlineRequests;
        else ++offlineRequests;
        result.availableBytes = 5000000000ULL;
        auto& japan = result.packs.emplace_back();
        japan.id="osea-japan";
        japan.name="Japan";
        japan.type="vector";
        japan.installedRevision="1";
        japan.revision="2";
        japan.terrain="osea-japan-3d";
        japan.coverage={{{{135,30},{142,30},{142,40},{135,40},{135,30}}}};
        auto& other=result.packs.emplace_back();
        other.id="other";
        other.name="Other";
        other.type="vector";
        other.installedRevision=other.revision="1";
    } else if (args.action == install && args.ids.at(0)=="osea-japan" && args.matchingTerrain) {
        if (++downloads == 1) {
            while (!stop.stop_requested()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return api::Error{api::ErrorCode::cancelled,"Cancelled"};
        }
    } else if (args.action == installMedia && args.media.at(0).u8string()==u8"東京.bbnpak") {
        out << "1/2 bytes\n2/2 bytes\nChecking osea-japan\n" << std::flush;
        while (!checked && !stop.stop_requested()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ++installs;
    } else if (args.action==installMedia && args.media.at(0)=="east.bbnpak") {
        if (!args.acceptNoaaAgreement) return api::Error{api::ErrorCode::agreementRequired,"Consent required"};
        ++installs;
    } else throw std::runtime_error("Unexpected pack operation");
    return result;
}

// This target links only the panel and coordinate transforms.
struct TestCanvas final : bbn::chart::ScreenCanvas {
    chart::OverlayBatchResult applyUiBatch(chart::OverlayBatch batch) override;
};
chart::OverlayBatchResult TestCanvas::applyUiBatch(OverlayBatch batch) {
    buttons.clear();
    for (const auto& d : batch.upsert)
        if (auto p = std::get_if<OverlayAnnotation>(&d.geometry)) buttons[p->text] = p->position;
    return {};
}

namespace {
void exercise() {
    app::PackManager panel(false,process,bbn::packs::noaaAgreement);
    TestCanvas renderer;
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
