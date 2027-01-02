// Exercise the SDL panel and worker without a Vulkan device or network.
#include "packs/noaa_agreement.hpp"
#include <chart_api/chart/palette.hpp>
#include <chart_api/chart/drawing.hpp>
#include <chart_api/chart/tools/pack_manager.hpp>
#include "ui/setup/world_map.hpp"

#include <SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <map>
#include <numbers>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using namespace chart;
std::map<std::string, Point> buttons;
std::vector<std::pair<std::string, Point>> textBoxes;
std::vector<DynamicOverlay> shapes;
std::vector<OverlayAnnotation> textLines;
std::atomic_int downloads{}, installs{}, onlineRequests{}, offlineRequests{};
std::atomic_bool checked{}, activated{}, settled{};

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
        japan.region="japan";
        japan.name="Japan and surrounding waters";
        japan.type="vector";
        japan.installedRevision=activated ? "2" : "1";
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
        depth.name = "Japan and surrounding waters 3D";
        depth.type = "terrain";
        depth.revision = "2";
        if (activated) depth.installedRevision = "2";
    } else if (args.action == install) {
        for (auto id : {"world-shapes", "osea-japan", "osea-japan-3d"})
            expect(std::ranges::find(args.ids, id) != args.ids.end(), "Lost cart item or automatic terrain");
        if (++downloads == 1) {
            args.onProgress({.packId="world-shapes", .stage=api::PackInstallStage::installed,
                             .overallFraction=1., .remaining={}, .message={}});
            args.onProgress({.packId="osea-japan", .stage=api::PackInstallStage::extracting,
                             .bytesExtracted=50, .bytesToExtract=100, .overallFraction=.25, .remaining={}, .message={}});
            // A slow card answers some time after the request to stop.
            while (!stop.stop_requested()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            for (int i = 0; i < 5000 && !settled; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return api::Error{api::ErrorCode::cancelled,"Cancelled"};
        }
        activated = true;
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

// A publisher with newer revisions of the basemap and of one chart. The first
// download breaks off.
std::set<std::string> renewed;
int updateRequests{};
api::Result<api::PackReport> updateProcess(const api::PackRequest& args, std::stop_token, std::ostream&) {
    using enum api::PackAction;
    api::PackReport result;
    result.availableBytes = 5000000000ULL;
    const auto add = [&](std::string id, std::string type, std::uint64_t size) {
        const std::string revision = renewed.contains(id) || id == "tides-currents" ? "2" : "1";
        if (args.preview && std::ranges::find(args.ids, id) == args.ids.end()) return;
        auto& p = result.packs.emplace_back();
        p.id = id;
        p.type = type;
        p.name = id == "osea-japan" ? "Japan and surrounding waters" : id;
        p.installedRevision = revision;
        p.revision = args.action == installed ? revision : "2";
        p.generatedUtc = p.revision == "1" ? "2026-11-02T03:04:05Z" : "2026-12-28T03:04:05Z";
        p.compressedBytes = size;
        p.remainingBytes = p.revision == revision ? 0 : size;
        p.installedBytes = size * 2;
    };
    if (args.action == available || args.action == installed || args.preview) {
        add("world-shapes", "shapes", 1200000000);
        add("osea-japan", "vector", 34000000);
        add("tides-currents", "hydro", 2000000);
        return result;
    }
    expect(args.action == install && args.pruneReplaced && args.ensurePortrayal, "Unexpected request during an update");
    if (++updateRequests == 1) return api::Error{api::ErrorCode::network, "Connection reset"};
    for (const auto& id : args.ids) {
        args.onProgress({.packId=id, .stage=api::PackInstallStage::installed,
                         .overallFraction=1., .remaining={}, .message={}});
        expect(renewed.insert(id).second, "Updated a current pack");
    }
    result.activated = args.ids;
    return result;
}

// Inspect the actual overlays submitted by the shared setup screens.
struct TestCanvas final : chart_api::chart::ScreenCanvas {
    chart::OverlayBatchResult applyUiBatch(chart::OverlayBatch batch) override;
};
chart::OverlayBatchResult TestCanvas::applyUiBatch(OverlayBatch batch) {
    buttons.clear();
    textBoxes.clear();
    shapes.clear();
    textLines.clear();
    for (const auto& d : batch.upsert) {
        if (auto p = std::get_if<OverlayAnnotation>(&d.geometry)) {
            buttons[p->text] = p->position;
            textBoxes.emplace_back(p->text, p->position);
            if (p->leftAligned && p->position.y > 60 && p->style == OverlayAnnotation::Style::plain) textLines.push_back(*p);
        } else shapes.push_back(d);
    }
    // A wrapped label still answers to its whole text.
    for (std::size_t i = 0; i < textBoxes.size(); ++i) {
        auto [text, at] = textBoxes[i];
        for (auto j = i + 1; j < std::min(i + 3, textBoxes.size()) && textBoxes[j].second.x == at.x; ++j)
            buttons.try_emplace(text += " " + textBoxes[j].first, at);
    }
    return {};
}

namespace {
// A place keeps its shape on a Mercator map, also across the date line.
void checkProjection() {
    using app::setup::WorldMap;
    const Bounds area{10, 20, 310, 220};
    const WorldMap map(area, {120, 20, 160, 50});
    const auto near = [](double a, double b, double by = 1e-6) { return std::abs(a - b) < by; };
    for (GeoPoint place : {GeoPoint{120, 20}, GeoPoint{160, 50}, GeoPoint{139.5, 35.25}}) {
        const auto p = map.at(place.longitude, place.latitude);
        const auto back = map.position(p);
        expect(near(back.longitude, place.longitude) && near(back.latitude, place.latitude), "Map does not invert");
        expect(p.x >= area.west - 1e-6 && p.x <= area.east + 1e-6 && p.y >= area.south - 1e-6 &&
               p.y <= area.north + 1e-6, "The region does not fit its map");
    }
    for (double latitude : {0., 35., 60.}) {
        const auto p = map.at(140, latitude), east = map.at(140.001, latitude), north = map.at(140, latitude + .001);
        const double stretch = (p.y - north.y) / (east.x - p.x) * std::cos(latitude * std::numbers::pi / 180);
        expect(near(stretch, 1, 1e-3), "Map stretches the land");
    }
    const WorldMap pacific(area, {170, -30, 200, 0});
    expect(pacific.visible(-175, -15) && !pacific.visible(0, -15) &&
           near(pacific.visible(-175, -15)->x, pacific.at(185, -15).x), "Lost the far side of the date line");
}

const std::vector<Point>& points(const DynamicOverlay& shape) {
    return std::get<OverlayScreenPath>(shape.geometry).points;
}

bool contains(const DynamicOverlay& shape, Point at) {
    bool inside = false;
    auto a = points(shape).back();
    for (const auto b : points(shape)) {
        if ((a.y > at.y) != (b.y > at.y) && at.x < a.x + (b.x - a.x) * (at.y - a.y) / (b.y - a.y)) inside = !inside;
        a = b;
    }
    return inside;
}

// The footprint means little without the land around it.
void checkMap() {
    const unsigned sea = widgets::SetupColors{}.sea, land = widgets::SetupColors{}.land;
    const auto map = std::ranges::find_if(shapes, [&](const auto& shape) {
        return points(shape).size() == 4 && shape.style.fill == sea && shape.style.lineWidthPixels == 0;
    });
    expect(map != shapes.end(), "Missing chart map");
    const Bounds area{points(*map)[0].x, points(*map)[0].y, points(*map)[2].x, points(*map)[2].y};
    api::PackInfo japan;
    japan.coverage = {{{{135, 30}, {142, 30}, {142, 40}, {135, 40}, {135, 30}}}};
    const app::setup::WorldMap view(area, app::setup::regionExtent("", {&japan}));
    const auto corner = view.at(135, 30);
    const auto footprint = std::ranges::find_if(shapes, [&](const auto& shape) {
        return shape.style.lineWidthPixels > 0 && points(shape).size() >= 4 &&
               std::hypot(points(shape)[0].x - corner.x, points(shape)[0].y - corner.y) < 1.5;
    });
    expect(footprint != shapes.end() && footprint->policy.zOrder > map->policy.zOrder + 1,
           "Land covers the pack footprint");
    const auto alpha = footprint->style.fill >> 24U;
    expect(alpha && alpha < 200 && contains(*footprint, view.at(138.5, 35)), "Footprint hides the land");
    std::vector<const DynamicOverlay*> outlines;
    for (const auto& shape : shapes) {
        if (shape.policy.zOrder != map->policy.zOrder + 1 || shape.style.lineWidthPixels != 0) continue;
        if (shape.style.fill != land && shape.style.fill != sea) continue;
        outlines.push_back(&shape);
        for (const auto p : points(shape))
            expect(p.x >= area.west - 0.01 && p.x <= area.east + 0.01 && p.y >= area.south - 0.01 &&
                   p.y <= area.north + 0.01, "Land leaves the pack map");
    }
    // The topmost shape decides whether a place looks like land.
    const auto isLand = [&](double longitude, double latitude) {
        bool dry = false;
        for (const auto* outline : outlines)
            if (contains(*outline, view.at(longitude, latitude))) dry = outline->style.fill == land;
        return dry;
    };
    expect(isLand(138.5, 36) && isLand(143, 43), "Missing land on the pack map");
    expect(!isLand(136, 31.5) && !isLand(135.5, 38) && !isLand(144, 36), "Water drawn as land on the pack map");
}

struct Session {
    app::PackManager panel;
    TestCanvas renderer;
    Point size{800, 480};

    explicit Session(app::setup::PackProcess handler = process, bool offline = false)
        : panel(offline, std::move(handler), chart_api::packs::noaaAgreement) {}
    void draw() { panel.draw(renderer, size, ChartPalette::day, {.center = toProjected({140, 35})}, {}); }
    void await(const std::string& text) {
        for (int i = 0; i < 500; ++i) {
            panel.tick();
            draw();
            if (buttons.contains(text)) return;
            SDL_Delay(4);
        }
        fail(text);
    }
    [[noreturn]] void fail(const std::string& text) const {
        for (auto& [label, _] : buttons) std::cerr << label << " | ";
        throw std::runtime_error("Missing control " + text);
    }
    void finger(Uint32 type, Point p) {
        SDL_Event e{};
        e.type = type;
        e.tfinger.touchId = 1;
        e.tfinger.fingerId = 2;
        e.tfinger.x = float(p.x / size.x);
        e.tfinger.y = float(p.y / size.y);
        expect(panel.handle(e, size), "A touch escaped the panel");
    }
    void touch(Point from, Point to) {
        finger(SDL_FINGERDOWN, from);
        if (from.x != to.x || from.y != to.y) finger(SDL_FINGERMOTION, to);
        finger(SDL_FINGERUP, to);
        draw();
    }
    void tap(const std::string& text) {
        if (!buttons.contains(text)) fail(text);
        touch(buttons.at(text), buttons.at(text));
    }
    bool press(SDL_Keycode symbol, Uint16 modifiers = 0) {
        SDL_Event e{};
        e.type = SDL_KEYDOWN;
        e.key.keysym.sym = symbol;
        e.key.keysym.mod = modifiers;
        return panel.handle(e, size);
    }
    bool toggle() { return press(SDLK_k, KMOD_CTRL); }
    void drop(const char* file) {
        SDL_Event e{};
        e.type = SDL_DROPFILE;
        e.drop.file = SDL_strdup(file);
        expect(panel.handle(e, size), "Drop unhandled");
        await("Install");
    }
    // Read every page, as a careful skipper would.
    void readTerms() {
        expect(buttons.contains("Read NOAA terms") && buttons.contains("USER AGREEMENT"), "Missing agreement heading");
        expect(!buttons.contains("I accept the NOAA ENC terms"), "Premature agreement");
        expect(std::ranges::any_of(textLines, [](const auto& line) {
            return line.text.find(chart_api::packs::noaaAgreementUrl) != std::string::npos;
        }), "Split NOAA agreement link");
        std::string shown;
        for (int page = 0; page < 100; ++page) {
            double previous{};
            for (const auto& line : textLines) {
                if (previous)
                    expect(line.position.y - previous >= 16 && line.position.y - previous <= 44,
                           "Agreement lines overlap or use button spacing");
                previous = line.position.y;
                expect(line.position.x + widgets::textWidth(line.text, 13) <= size.x, "Agreement leaves the screen");
                shown += line.text;
            }
            if (buttons.contains("I accept the NOAA ENC terms")) break;
            // A swipe turns the page like a key does.
            if (page % 2) press(SDLK_PAGEDOWN);
            else touch({size.x / 2, size.y * .7}, {size.x / 2, size.y * .4});
            draw();
        }
        const auto compact = [](std::string text) {
            std::erase_if(text, [](char c) { return c == ' ' || c == '\n'; });
            return text;
        };
        expect(compact(shown) == compact(std::string(chart_api::packs::noaaAgreement)),
               "Agreement pages lost, duplicated or changed text");
    }
};

void exercise() {
    int remembered = 0;
    Session s;
    s.panel.setAgreement(false, [&] { ++remembered; });
    const std::string japan = "Japan and surrounding waters", accept = "I accept the NOAA ENC terms";
    const auto& panel = s.panel;
    expect(s.toggle(), "Ctrl+K did not open charts");
    // Close before the first inventory response has been polled.
    expect(s.press(SDLK_ESCAPE) && !panel.open(), "Inventory lookup blocked Escape");
    s.toggle();
    s.await("Browse catalogue");
    s.tap("Browse catalogue");
    // Regions come first. A chart follows from a tap on its region.
    s.await("Selected charts");
    expect(buttons.contains("Japan") && buttons.contains("Other") && buttons.contains("Close"), "Missing chart region");
    s.tap("Japan");
    expect(buttons.contains(japan) && !buttons.contains("Other"), "Region page lost its chart");
    // Its number on the map picks the chart too. A slip of the finger does not.
    const auto marker = std::ranges::find_if(textBoxes, [](const auto& item) { return item.first == "1" && item.second.x < 400; });
    expect(marker != textBoxes.end(), "Missing chart number on the map");
    const auto place = marker->second;
    s.touch(place, {place.x, 40});
    expect(buttons.contains("Close"), "A slip of the finger picked a chart");
    s.touch(place, place);
    expect(buttons.contains("Download"), "Map did not pick the chart");
    s.tap(japan);
    expect(buttons.contains("Close"), "List did not remove the chart");
    s.tap("arrow-left-google");
    s.tap("Center");
    expect(!buttons.contains("Other") && buttons.contains(japan), "Center filter lost coverage");
    s.tap("info");
    checkMap();
    s.tap("Add");
    expect(!buttons.contains("Add") && buttons.contains("Download"), "Chart was not added");
    s.tap("arrow-left-google");
    s.tap("3D relief");
    s.await("3");
    s.tap("Selected charts");
    expect(buttons.contains(japan) && buttons.contains("World basemap"), "Selection lost a chart");
    s.tap("Download");
    // Nothing is left to ask once the charts are chosen.
    s.await("Installing");
    expect(buttons.contains("25%") && !buttons.contains("Pause"), "Wrong progress screen");
    s.tap("Hide");
    expect(!panel.open() && buttons.empty(), "Pack overlays leaked");
    s.toggle();
    s.await("Installing");
    s.toggle();
    expect(!panel.open(), "Ctrl+K did not hide a running install");
    s.toggle();
    s.await("Installing");
    expect(s.press(SDLK_ESCAPE) && !panel.open(), "Escape did not return to the chart");
    s.toggle();
    s.await("Installing");
    s.tap("Cancel");
    // The tap itself changes the page, however long the card takes.
    expect(buttons.contains("Stopping…") && !buttons.contains("Cancel") && !buttons.contains("Installing"),
           "Cancel gave no sign of life");
    s.tap("Hide");
    expect(!panel.open() && panel.waiting(), "Stopping blocked the way back to the chart");
    s.toggle();
    s.await("Stopping…");
    settled = true;
    s.await("Retry");
    s.tap("Retry");
    s.await("All set");
    expect(downloads == 2, "Retry lost selection or terrain");
    // The last page knows what has just been installed.
    for (const auto& name : {japan, "3D · " + japan}) {
        s.tap(name);
        expect(buttons.contains("Remove") && buttons.contains("Verify installation"), "New chart cannot be removed");
        expect(!buttons.contains("Add") && !buttons.contains("Download"), "Installed chart is offered again");
        s.tap("arrow-left-google");
    }
    s.tap("Close");
    expect(!panel.open(), "Close kept the panel");

    s.size = {360, 640};
    s.drop("東京.bbnpak");
    expect(installs == 0, "File installed without confirmation");
    s.tap("Install");
    s.await("76%");
    expect(buttons.contains("Installing"), "Missing mobile verification progress");
    checked = true;
    s.await("All set");
    s.tap("close-google");
    s.toggle();
    s.await("Browse catalogue");
    expect(installs == 1 && offlineRequests && onlineRequests == 1, "File import requested a network refresh");

    s.drop("east.bbnpak");
    s.tap("Install");
    s.readTerms();
    s.tap("close-google");
    s.tap("Install");
    s.readTerms();
    s.size = {800, 480};
    s.draw();
    expect(installs == 1 && !remembered, "Declined terms activated NOAA charts");
    while (!buttons.contains(accept)) {
        s.press(SDLK_PAGEDOWN);
        s.draw();
    }
    s.tap(accept);
    s.await("All set");
    expect(installs == 2 && onlineRequests == 1 && remembered == 1, "Consent lost the selected file");
    s.tap("Close");
    expect(!panel.open() && buttons.empty(), "Pack overlays leaked");

    // Accepted once, the same terms do not come back.
    s.drop("east.bbnpak");
    s.tap("Install");
    s.await("All set");
    expect(installs == 3 && remembered == 1, "Accepted terms were asked again");
    // From the last page of an installation, too, Back leads to the installed charts.
    s.panel.showImport();
    s.await("Home folder");
    s.tap("arrow-left-google");
    s.await("Import from files");
    s.tap("Close");
    s.panel.showViewport();
    s.await("Charts near this location");
    expect(buttons.contains(japan) && !buttons.contains("Other"), "Viewport prompt lost its filter");

    // The same holds for the next start of the viewer.
    Session later;
    later.panel.setAgreement(true, [] { throw std::runtime_error("Acceptance recorded twice"); });
    later.drop("east.bbnpak");
    later.tap("Install");
    later.await("All set");
    expect(installs == 4, "Remembered terms blocked an install");
}

// Installed charts follow the publisher without a trip through the catalogue.
void exerciseUpdates() {
    using Ids = std::set<std::string>;
    const std::string japan = "Japan and surrounding waters";
    for (const Point size : {Point{800, 480}, Point{360, 640}}) {
        renewed.clear();
        updateRequests = 0;
        Session s(updateProcess);
        s.size = size;
        s.toggle();
        s.await("Check for updates");
        expect(!buttons.contains("Update") && !buttons.contains("World basemap"), "Unknown updates are shown");
        s.tap(japan);
        expect(buttons.contains("2026-11-02") && !buttons.contains("Update"), "An unknown update is offered");
        s.press(SDLK_ESCAPE);
        s.draw();
        s.tap("Check for updates");
        s.await("Update all");
        expect(buttons.contains("Browse catalogue") && buttons.contains("Close"), "The check left the installed charts");
        expect(buttons.contains("1.2 GB") && buttons.contains("World basemap") && buttons.contains("Update"),
               "The updates are not marked");

        // One chart alone. The basemap and the cart do not come with it.
        s.tap(japan);
        // A phone has the date on the second page.
        expect(buttons.contains("Update") && buttons.contains("34 MB") &&
               (size.x < 400 || buttons.contains("2026-11-02 → 2026-12-28")), "The update is not described");
        s.tap("Update");
        s.await("Retry");
        expect(renewed.empty() && updateRequests == 1, "The first download did not fail");
        s.tap("Retry");
        s.await("Browse catalogue");
        expect(renewed == Ids{"osea-japan"} && buttons.contains("Installed"), "The retry updated something else");
        expect(buttons.contains("Update all") && buttons.contains("1.2 GB") && buttons.contains("World basemap"),
               "The other update is lost");
        s.tap(japan);
        expect(!buttons.contains("Update") && buttons.contains("Remove"), "The new revision is offered again");
        s.press(SDLK_ESCAPE);
        s.draw();

        // The catalogue has the same button.
        s.tap("Browse catalogue");
        s.await("chart-layers");
        s.tap("Update all");
        s.await("Installed");
        s.await("chart-layers");
        expect(renewed == Ids{"osea-japan", "world-shapes"} && updateRequests == 3, "Not everything was updated");
        expect(!buttons.contains("Update all") && buttons.contains("Close"), "An installed update is offered again");
        s.press(SDLK_ESCAPE);
        s.draw();
        s.tap("Check for updates");
        s.await("No updates available");
        expect(buttons.contains("Check for updates") && !buttons.contains("World basemap"), "Updates without an end");
    }

    renewed.clear();
    Session offline(updateProcess, true);
    offline.toggle();
    offline.await(japan);
    expect(!buttons.contains("Check for updates"), "The offline panel offers to use the network");
    // The host allows downloads, and takes that back with the catalogue on the screen.
    offline.tap("Close");
    offline.panel.setOffline(false);
    offline.toggle();
    offline.await("Check for updates");
    offline.tap("Browse catalogue");
    offline.await("chart-layers");
    offline.press(SDLK_k, KMOD_CTRL);
    offline.panel.setOffline(true);
    offline.toggle();
    offline.await(japan);
    expect(!buttons.contains("Check for updates") && !buttons.contains("chart-layers"), "The catalogue stays without a network");

    // Straight to the folders, from any page. Back leads to the installed charts.
    offline.tap(japan);
    offline.panel.hide();
    offline.panel.showImport();
    offline.await("Home folder");
    expect(!buttons.contains("Remove"), "The choice of folders opened behind another sheet");
    offline.tap("arrow-left-google");
    offline.await(japan);
    offline.panel.setOffline(false);
    offline.panel.show(); // Reads the charts again, for the changed network.
    offline.await("Check for updates");
    offline.tap("Browse catalogue");
    offline.await("chart-layers");
    offline.panel.showImport();
    offline.await("Home folder");
    offline.tap("arrow-left-google");
    offline.await(japan);
    expect(!buttons.contains("chart-layers"), "Back from the folders led to the catalogue");
    // One call from the host leads to the updates, also with a sheet still open.
    offline.panel.showUpdates();
    offline.await("Update all");
    offline.panel.hide();
    offline.panel.showUpdates();
    offline.panel.showUpdates(); // An impatient second tap
    offline.await("Update all");
    offline.panel.setOffline(true);
    offline.panel.showUpdates();
    offline.await(japan);
    expect(!buttons.contains("Update all"), "Updates are offered without a network");

    Session first(updateProcess, true);
    first.panel.showImport();
    first.await("Home folder");
}
}

int main() {
    try {
        SDL_SetMainReady();
        expect(SDL_Init(SDL_INIT_EVENTS) == 0, SDL_GetError());
        checkProjection();
        exercise();
        exerciseUpdates();
        SDL_Quit();
        std::cout << "Pack manager SDL event test passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
