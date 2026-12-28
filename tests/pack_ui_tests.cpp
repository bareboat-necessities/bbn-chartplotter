// Exercise the SDL panel and worker without a Vulkan device or network.
#include "packs/noaa_agreement.hpp"
#include <chart_api/chart/palette.hpp>
#include <chart_api/chart/drawing.hpp>
#include "ui/pack_manager.hpp"

#include <SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <map>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using namespace chart;
std::map<std::string, Point> buttons;
std::vector<DynamicOverlay> shapes;
std::vector<OverlayAnnotation> textLines;
std::atomic_int downloads{}, installs{}, onlineRequests{}, offlineRequests{};
std::atomic_bool checked{};

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
} // namespace

namespace api = chart_api::chart;
api::Result<api::PackReport> process(const api::PackRequest& args, std::stop_token stop, std::ostream&) {
    using enum api::PackAction;
    expect(stop.stop_possible(), "Missing cancellation flag");
    api::PackReport result;
    if (args.action == available || args.action == installed || args.preview) {
        auto& base = result.packs.emplace_back();
        base.id = "world-shapes";
        base.type = "shapes";
        base.installedRevision = base.revision = "1";
        result.requiresNoaaAgreement = args.action == installMedia && args.media.at(0) == "east.bbnpak";
        if (args.action == available) ++onlineRequests;
        if (args.action == installed) ++offlineRequests;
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
        auto& depth = result.packs.emplace_back();
        depth.id = "osea-japan-3d";
        depth.type = "terrain";
        depth.revision = "2";
    } else if (args.action == install) {
        for (auto id : {"world-shapes", "osea-japan", "osea-japan-3d"})
            expect(std::ranges::find(args.ids, id) != args.ids.end(), "Lost cart item or automatic terrain");
        if (++downloads == 1) {
            args.onProgress({.packId="world-shapes", .stage=api::PackInstallStage::installed,
                             .overallFraction=1., .remaining={}, .message={}});
            args.onProgress({.packId="osea-japan", .stage=api::PackInstallStage::extracting,
                             .bytesExtracted=50, .bytesToExtract=100, .overallFraction=.25, .remaining={}, .message={}});
            while (!stop.stop_requested()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return api::Error{api::ErrorCode::cancelled,"Cancelled"};
        }
    } else if (args.action == installMedia && args.media.at(0).u8string()==u8"東京.bbnpak") {
        args.onProgress({.packId="osea-japan", .stage=api::PackInstallStage::validating,
                         .bytesExtracted=100, .bytesToExtract=100, .overallFraction=.76, .remaining={}, .message={}});
        while (!checked && !stop.stop_requested()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ++installs;
    } else if (args.action==installMedia && args.media.at(0)=="east.bbnpak") {
        expect(args.acceptNoaaAgreement, "Consent missing");
        ++installs;
    } else throw std::runtime_error("Unexpected pack operation");
    return result;
}

// Inspect the actual overlays submitted by the shared setup screens.
struct TestCanvas final : chart_api::chart::ScreenCanvas {
    chart::OverlayBatchResult applyUiBatch(chart::OverlayBatch batch) override;
};
chart::OverlayBatchResult TestCanvas::applyUiBatch(OverlayBatch batch) {
    buttons.clear();
    shapes.clear();
    textLines.clear();
    for (const auto& d : batch.upsert) {
        if (auto p = std::get_if<OverlayAnnotation>(&d.geometry)) {
            buttons[p->text] = p->position;
            if (p->leftAligned && p->position.y > 60) textLines.push_back(*p);
        } else shapes.push_back(d);
    }
    return {};
}

namespace {
// The footprint means little without the land around it.
void checkMap() {
    const auto points = [](const DynamicOverlay& shape) -> const std::vector<Point>& {
        return std::get<OverlayScreenPath>(shape.geometry).points;
    };
    const auto contains = [&](const DynamicOverlay& shape, Point at) {
        bool inside = false;
        auto a = points(shape).back();
        for (const auto b : points(shape)) {
            if ((a.y > at.y) != (b.y > at.y) && at.x < a.x + (b.x - a.x) * (at.y - a.y) / (b.y - a.y)) inside = !inside;
            a = b;
        }
        return inside;
    };
    const auto footprint = std::ranges::find_if(shapes, [&](const auto& shape) {
        return !(shape.style.fill >> 24U) && points(shape).size() == 5;
    });
    expect(footprint != shapes.end(), "Missing pack footprint");
    // The Japan fixture spans 135 to 142 east and 30 to 40 north.
    const auto& corners = points(*footprint);
    const double scale = (corners[1].x - corners[0].x) / 7;
    const auto at = [&](double longitude, double latitude) {
        return Point{corners[0].x + (longitude - 135) * scale, corners[0].y - (latitude - 30) * scale};
    };
    const auto northWest = at(-180, 90), southEast = at(180, -90);
    const DynamicOverlay* map{};
    std::vector<const DynamicOverlay*> outlines;
    for (const auto& shape : shapes) {
        if (!(shape.style.fill >> 24U)) continue;
        const auto& path = points(shape);
        if (path.size() == 4 && std::abs(path[0].x - northWest.x) < 0.01 && std::abs(path[2].x - southEast.x) < 0.01) {
            map = &shape;
        } else if (map && shape.policy.zOrder == map->policy.zOrder + 1 && shape.style.lineWidthPixels == 0) {
            outlines.push_back(&shape);
            for (const auto p : path) {
                expect(p.x >= northWest.x - 0.01 && p.x <= southEast.x + 0.01 &&
                       p.y >= northWest.y - 0.01 && p.y <= southEast.y + 0.01, "Land leaves the pack map");
            }
        }
    }
    expect(map && footprint->policy.zOrder > map->policy.zOrder, "Land covers the pack footprint");
    // The topmost shape decides whether a place looks like land.
    const auto isLand = [&](double longitude, double latitude) {
        bool land = false;
        for (const auto* outline : outlines) {
            if (contains(*outline, at(longitude, latitude))) land = outline->style.fill != map->style.fill;
        }
        return land;
    };
    expect(isLand(138.5, 36) && isLand(-100, 40) && isLand(134, -25) && isLand(20, 5) && isLand(0, -85),
           "Missing land on the pack map");
    expect(!isLand(-30, 30) && !isLand(-150, 0) && !isLand(80, -30) && !isLand(51, 41),
           "Water drawn as land on the pack map");
}

void exercise() {
    app::PackManager panel(false,process,chart_api::packs::noaaAgreement);
    TestCanvas renderer;
    Point size{800, 480};
    auto draw = [&] {
        panel.draw(renderer, size, ChartPalette::day, {.center = toProjected({140,35})}, {});
    };
    auto await = [&](std::string text) {
        for (int i = 0; i < 500; ++i) {
            panel.tick();
            draw();
            if (buttons.contains(text) && (!buttons.contains("Working…") || !panel.waiting())) return;
            SDL_Delay(4);
        }
        for (auto &[label, _] : buttons) std::cerr << label << " | ";
        throw std::runtime_error("Missing control " + text);
    };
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
    SDL_Event key{};
    key.type = SDL_KEYDOWN;
    key.key.keysym.sym = SDLK_k;
    key.key.keysym.mod = KMOD_CTRL;
    expect(panel.handle(key, size), "Ctrl+K did not open charts");
    // Close before the first inventory response has been polled.
    SDL_Event escape{};
    escape.type = SDL_KEYDOWN;
    escape.key.keysym.sym = SDLK_ESCAPE;
    expect(panel.handle(escape, size) && !panel.open(), "Inventory lookup blocked Escape");
    panel.handle(key, size);
    await("Browse catalogue");
    tap("Browse catalogue");
    await("Your cart (1)");
    tap("Center");
    expect(!buttons.contains("Other") && buttons.contains("Japan"), "Center filter lost coverage");
    tap("i");
    checkMap();
    tap("Add to cart");
    tap("Back");
    tap("Include 3D relief");
    await("Your cart (3)");
    tap("Review cart");
    tap("Review");
    await("Check your charts");
    tap("Install");
    await("Unpacking");
    expect(buttons.contains("25%") && !buttons.contains("Pause"), "Wrong progress screen");
    tap("Hide");
    expect(!panel.open() && buttons.empty(), "Pack overlays leaked");
    panel.handle(key, size);
    await("Unpacking");
    panel.handle(key, size);
    expect(!panel.open(), "Ctrl+K did not hide a running install");
    panel.handle(key, size);
    await("Unpacking");
    expect(panel.handle(escape, size) && !panel.open(), "Escape did not return to the chart");
    panel.handle(key, size);
    await("Unpacking");
    tap("Cancel");
    await("Retry");
    tap("Retry");
    await("Check your charts");
    tap("Install");
    await("Review and finish");
    expect(downloads == 2, "Retry lost selection or terrain");
    tap("Close");

    size = {360, 640};
    SDL_Event e{};
    e.type = SDL_DROPFILE;
    e.drop.file = SDL_strdup("東京.bbnpak");
    expect(panel.handle(e, size), "Drop unhandled");
    await("Check your charts");
    expect(installs == 0, "File installed without confirmation");
    tap("Install");
    await("Validating");
    expect(buttons.contains("76%"), "Missing mobile verification progress");
    checked = true;
    await("Review and finish");
    tap("Back");
    await("Browse catalogue");
    expect(installs == 1 && offlineRequests && onlineRequests == 1, "File import requested a network refresh");
    size = {800, 480};
    auto dropEast = [&] {
        e.drop.file = SDL_strdup("east.bbnpak");
        expect(panel.handle(e,size),"Drop unhandled");
        await("Read NOAA terms");
        tap("Read NOAA terms");
        expect(!buttons.contains("I accept the NOAA ENC terms"),"Premature agreement");
    };
    const auto readTerms = [&] {
        dropEast();
        expect(buttons.contains("USER AGREEMENT"), "Missing agreement heading");
        expect(std::ranges::any_of(textLines, [](const auto &line) {
            return line.text.find(chart_api::packs::noaaAgreementUrl) != std::string::npos;
        }), "Split NOAA agreement link");
        SDL_Event next{};
        next.type = SDL_KEYDOWN;
        next.key.keysym.sym = SDLK_PAGEDOWN;
        std::string shown;
        for (int page = 0; page < 100; ++page) {
            double previous{};
            for (const auto &line : textLines) {
                if (previous)
                    expect(line.position.y - previous >= 18 && line.position.y - previous <= 34,
                           "Agreement lines overlap or use button spacing");
                previous = line.position.y;
                shown += line.text;
            }
            if (buttons.contains("I accept the NOAA ENC terms")) break;
            panel.handle(next, size);
            draw();
        }
        const auto compact = [](std::string text) {
            std::erase_if(text, [](char c) { return c == ' ' || c == '\n'; });
            return text;
        };
        expect(compact(shown) == compact(std::string(chart_api::packs::noaaAgreement)),
               "Agreement pages lost, duplicated or changed text");
    };
    size = {360, 640};
    readTerms();
    tap("Back");
    expect(installs == 1,"Decline activated NOAA");
    size = {800, 480};
    readTerms();
    tap("I accept the NOAA ENC terms");
    tap("Install");
    await("Review and finish");
    expect(installs == 2 && onlineRequests == 1,"Consent lost the selected file");
    tap("Close");
    expect(!panel.open() && buttons.empty(), "Pack overlays leaked");
    panel.showViewport();
    await("Charts near this location");
    expect(buttons.contains("Japan") && !buttons.contains("Other"), "Viewport prompt lost its filter");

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
