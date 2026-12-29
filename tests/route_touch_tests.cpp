#include "../src/ui/route/planner.hpp"
#include "../src/charts/feature_store.hpp"
#include "../src/sqlite/sqlite.hpp"
#include <filesystem>
#include <iostream>
#include <ogr_geometry.h>
#include <thread>

namespace {
using namespace chart;
namespace api = chart_api::chart;
struct Surface : api::Presentation {
    OverlayBatch batch;
    api::OverlayBatchResult applyUiBatch(OverlayBatch b) override {
        batch = std::move(b);
        return {};
    }
    api::OverlayBatchResult applyOverlayBatch(OverlayBatch) override { return {}; }
    std::span<const OverlayId> unavailableUi() const override { return {}; }
    void displayLayers(unsigned, bool, api::Units, api::Density, float, float) override {}
    void grid(std::optional<api::Palette>, double, bool) override {}
    void setNightShadow(std::optional<GeoPoint>) override {}
    Point find(std::string name) const {
        for (auto &item : batch.upsert)
            if (auto label = std::get_if<OverlayAnnotation>(&item.geometry); label && label->text == name)
                return label->position;
        throw std::runtime_error("Missing label " + name);
    }
    bool shows(std::string_view name) const {
        return std::ranges::any_of(batch.upsert, [&](auto &item) {
            auto label = std::get_if<OverlayAnnotation>(&item.geometry);
            return label && label->text == name;
        });
    }
    bool mentions(std::string_view words) const {
        return std::ranges::any_of(batch.upsert, [&](auto &item) {
            auto label = std::get_if<OverlayAnnotation>(&item.geometry);
            return label && label->text.find(words) != std::string::npos;
        });
    }
};
void require(bool ok, const char *reason) {
    if (!ok)
        throw std::runtime_error(reason);
}

// Someone who opens the editor for the first time, with a finger on a real library.
struct Skipper {
    api::Engine &engine;
    Point size;
    Surface surface;
    app::RoutePlanner planner;
    MeasureTool::Frame frame{
        .size = size, .view = {{0, 0}, 10, 0, 0}, .bottom = size.y - 48, .allow = true, .routes = true};

    void draw() { planner.layout(surface, frame); }
    void show() {
        planner.show(engine);
        draw();
    }
    void hide() {
        planner.hide(engine);
        draw();
    }
    void tap(Point p) {
        for (auto type : {SDL_FINGERDOWN, SDL_FINGERUP}) {
            SDL_Event event{};
            event.type = type;
            event.tfinger.touchId = event.tfinger.fingerId = 1;
            event.tfinger.x = float(p.x / size.x);
            event.tfinger.y = float(p.y / size.y);
            if (!planner.handle(engine, event, size, false))
                planner.chartTap(event, size, false);
            draw();
        }
    }
    void tap(const char *label) { tap(surface.find(label)); }
    void press(SDL_Keycode key) {
        SDL_Event event{};
        event.type = SDL_KEYDOWN;
        event.key.keysym.sym = key;
        planner.handle(engine, event, size, false);
        draw();
    }
    void wait() {
        for (int i = 0; i < 2000 && planner.pending(); ++i) {
            engine.processEvents();
            planner.finish(engine);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        require(!planner.pending(), "The calculation did not end");
        draw();
    }
    std::size_t points() const { return planner.draft().points.size(); }
};

void estimates() {
    using namespace route;
    // Length, beam, draft and air draft of typical boats, in metres. The estimates lean high.
    struct Boat {
        Hull hull;
        double length, beam, draft, airDraft;
    };
    for (auto &b : {Boat{Hull::sail, 9.45, 3.23, 1.87, 14.5}, Boat{Hull::sail, 12.35, 3.99, 2.1, 18.7},
                    Boat{Hull::sail, 14.6, 4.5, 2.35, 21.}, Boat{Hull::motor, 7.4, 2.55, .9, 2.8},
                    Boat{Hull::motor, 12.9, 4.1, 1.1, 5.4}, Boat{Hull::catamaran, 11.74, 6.42, 1.2, 18.}}) {
        auto near = [&](BoatField field, double real, double share) {
            auto guess = estimate(b.hull, b.length, field);
            return guess && std::abs(*guess - real) <= share * real;
        };
        require(near(beam, b.beam, .15) && near(draft, b.draft, .5) && near(airDraft, b.airDraft, .45),
                "An estimate is far from real boats of this length");
        require(*estimate(b.hull, b.length, airDraft) >= b.airDraft, "The mast is taller than estimated");
    }
    require(!estimate(Hull::sail, {}, beam) && !estimate(Hull::sail, 0, beam) && !estimate(Hull::sail, 12, length),
            "A dimension came from nowhere");
    for (auto field : {underKeel, overhead, position, crossTrack})
        require(*estimate(Hull::motor, {}, field) > 0, "A new boat has no margin");
    BoatValues values{};
    values[length] = 11;
    for (auto field : {beam, draft, airDraft})
        values[field] = estimate(Hull::catamaran, 11, field);
    require(likelyHull(values) == Hull::catamaran, "A saved catamaran came back as something else");
}

// A route that only the keyboard saved is within reach of a finger.
void viewerRoute(api::Engine &engine) {
    api::RouteCandidate route;
    route.waypoints = {{0, -.01}, {0, .01}};
    require(engine.routing().drafts().value().empty() && engine.routing().saveRoute("viewer", route),
            "Cannot prepare the saved route");
    Skipper user{engine, {800, 480}};
    user.show();
    user.tap("Saved");
    user.tap("Viewer");
    require(user.points() == 2, "The saved route did not open");
    user.hide();
}

// What setup knows about a boat is offered next to the saved ones.
void setupBoat(api::Engine &engine) {
    using namespace route;
    api::RoutingProfile dinghy{.lengthMeters = 3, .beamMeters = 1.5, .draftMeters = .3, .airDraftMeters = 1};
    require(bool(engine.routing().saveProfile("Dinghy", dinghy)), "Cannot prepare a saved boat");
    Skipper user{engine, {800, 480}};
    user.planner.useBoat({.lengthMeters = 9.2, .beamMeters = 3.3}, false, Hull::motor, false);
    user.show();
    user.tap("Boat");
    user.tap("My boat");
    require(user.surface.shows("9.2 m") && user.surface.shows("3.3 m") &&
                user.surface.shows(std::format("≈ {:.1f} m", *estimate(Hull::motor, 9.2, draft))),
            "The form lost the dimensions from setup");
    user.hide();
    require(bool(engine.routing().deleteProfile("Dinghy")), "Cannot reset the boat");
}

// A full disk or a busy library costs no route.
void failingLibrary(api::Engine &engine, const std::filesystem::path &file) {
    const auto before = engine.routing().drafts().value().size();
    Skipper user{engine, {800, 480}};
    user.show();
    user.tap({80, 100});
    user.tap({280, 100});
    const auto old = user.planner.draft().points;
    {
        const auto other = sqlite::open(file.string().c_str(), SQLITE_OPEN_READWRITE);
        sqlite::execute(other.get(), "BEGIN IMMEDIATE");
        user.hide();
        user.show();
        user.tap("New");
        require(!user.points() && user.surface.mentions("locked"), "Nobody heard that the route was not saved");
        user.hide();
        user.show();
        user.tap("undo-iec");
        require(user.planner.draft().points == old, "Closing the editor lost the only copy of a route");
        user.hide();
        user.show();
        user.tap("New");
        require(engine.routing().drafts().value().size() == before, "The library was not locked");
    }
    user.hide();
    user.show();
    const auto names = engine.routing().drafts().value();
    require(names.size() == before + 1 && engine.routing().draft(names.back()).value().draft.points == old,
            "The library did not get the route later");
    require(bool(engine.routing().deleteDraft(names.back(), engine.routing().draft(names.back()).value().revision)),
            "Cannot reset the library");
    user.hide();
}

// A new route never joins an earlier one, which goes to the library.
void newRoute(api::Engine &engine, Point size) {
    const auto before = engine.routing().drafts().value().size();
    Skipper user{engine, size};
    user.show();
    user.tap({80, 100});
    user.tap({280, 100});
    require(user.points() == 2, "Cannot place two points at once");
    user.tap({280, 100}); // The last point again ends the route.
    require(user.points() == 2 && user.surface.shows("Auto route") && user.surface.shows("More"),
            "Tapping the last point did not finish the route");
    user.tap({180, 220});
    require(user.points() == 2, "A finished route still grows");
    const auto old = user.planner.draft();
    user.hide();
    user.show();
    require(user.surface.shows("New") && user.surface.shows("Draft"), "The choice between new and old is missing");
    user.tap({180, 220});
    require(user.planner.draft() == old, "A tap changed the old route before anything was chosen");
    user.tap("New");
    require(!user.points(), "A new route started with old points");
    user.tap({180, 220});
    require(user.points() == 1, "The first point of a new route joined the old route");
    auto saved = engine.routing().drafts().value();
    require(saved.size() == before + 1, "The old route is lost");
    require(engine.routing().draft(saved.back()).value().draft.points == old.points, "The old route changed");

    user.hide();
    user.planner.mark(engine, {.001, .001}, true);
    user.draw();
    require(user.points() == 1 && user.planner.draft().points.front().position.latitude == .001,
            "A shortcut added to a route that was not in view");
    user.tap({80, 140});
    user.press(SDLK_RETURN);
    require(user.surface.shows("Auto route") && user.planner.open(), "Enter did not finish the route");

    // An untouched route from the library is not stored twice.
    const auto stored = engine.routing().drafts().value();
    user.hide();
    user.show();
    user.tap("Saved");
    user.tap(saved.back().c_str());
    user.tap("Use route");
    require(user.planner.draft().points == old.points, "The library opened another route");
    const auto count = engine.routing().drafts().value().size();
    user.hide();
    user.show();
    user.tap("New");
    require(engine.routing().drafts().value().size() == count && count == stored.size() + 1,
            "The library filled up with copies");
    user.hide();
}

// One number is enough, and the calculation that asked for the boat goes on.
void newBoat(api::Engine &engine, Point size) {
    using namespace route;
    Skipper user{engine, size};
    user.show();
    user.tap({80, 100});
    user.tap({280, 100});
    user.tap("Auto route");
    require(user.surface.shows("Length") && user.surface.shows("Catamaran") && !user.surface.shows("Beam") &&
                !user.surface.shows("Save") && !user.planner.pending(),
            "The boat form asks for more than type and length");
    user.tap("Length");
    user.tap("4");
    user.tap("0");
    user.tap("ft"); // What was typed is in feet.
    user.tap("check-google");
    require(user.surface.shows("40.0 ft") && user.surface.shows("Beam") && user.surface.shows("Save"),
            "The length was lost");
    const double length = 40 * .3048;
    auto feet = [](double metres) { return std::format("≈ {:.1f} ft", metres / .3048); };
    require(user.surface.shows(feet(*estimate(Hull::sail, length, draft))), "The draft was not estimated");
    user.tap("Motorboat");
    require(user.surface.shows(feet(*estimate(Hull::motor, length, draft))), "The estimate ignored the type of boat");

    user.tap("Boat draft");
    user.tap("check-google");
    require(user.surface.shows(feet(*estimate(Hull::motor, length, draft))), "Looking at an estimate confirmed it");
    // Without a number the estimate stands in, in whichever unit is shown.
    user.tap("Boat draft");
    user.tap("backspace-google");
    user.tap("m");
    user.tap("+");
    user.tap("check-google");
    require(user.surface.shows(std::format("{:.1f} m", *estimate(Hull::motor, length, draft) + .1)),
            "The estimate kept its number in another unit");
    user.tap("Boat draft");
    user.tap("m");
    for (auto key : {"1", ".", "2"})
        user.tap(key);
    user.tap("check-google");
    require(user.surface.shows("1.2 m"), "The first digit did not replace the estimate");
    user.tap("Air draft");
    user.tap("+");
    user.tap("check-google");
    require(user.surface.shows(std::format("{:.1f} m", *estimate(Hull::motor, length, airDraft) + .1)),
            "A step did not change the number");
    user.tap("Save");
    require(user.planner.pending() && user.points() == 2, "The auto route did not continue with the new boat");
    auto boat = engine.routing().effectiveProfile().value();
    require(std::abs(*boat.lengthMeters - length) < 1e-9 && boat.draftMeters == 1.2 &&
                boat.beamMeters == estimate(Hull::motor, length, beam) && boat.minimumUnderKeelClearanceMeters > 0 &&
                boat.crossTrackLimitMeters > 0 && boat.minimumTurningRadiusMeters == 0 && boat.name == "My boat",
            "The saved boat differs from the form");
    user.tap("Cancel");
    require(!user.planner.pending() && user.points() == 2, "Cancelling lost the route");
    user.hide();

    // The next route uses the boat without asking again. Its estimates still follow the length.
    user.show();
    user.tap("Boat");
    user.tap("Edit");
    require(user.surface.shows("1.2 m") && user.surface.shows("12.2 m") &&
                user.surface.shows(std::format("≈ {:.1f} m", *estimate(Hull::motor, length, beam))),
            "A saved boat forgot what was estimated");
    user.tap("Clearance");
    require(user.surface.shows("Squat") && user.surface.mentions("Each side"), "The margins are out of reach");
    user.tap("Set XTE");
    require(user.surface.mentions("XTE ± 3.0 m") && engine.routing().effectiveProfile().value() == boat,
            "Changing the steering tolerance did not update the form or saved it before confirmation");
    user.tap("chevron-left-google");
    require(user.surface.shows("Save"), "Back left the boat form");
    user.press(SDLK_ESCAPE);
    user.press(SDLK_ESCAPE);
    require(user.surface.shows("New"), "Escape did not go back one page at a time");

    // A number that someone entered stays, even if it was the estimate.
    const auto edit = [&] {
        user.tap("Boat");
        user.tap("Edit");
    };
    edit();
    user.tap("Boat draft");
    const auto typed = std::format("{:.1f}", *estimate(Hull::motor, length, draft));
    for (auto digit : typed)
        user.tap(std::string(1, digit).c_str());
    user.tap("check-google");
    user.tap("Save");
    edit();
    user.tap("Sailing yacht");
    require(user.surface.shows(typed + " m") &&
                user.surface.shows(std::format("≈ {:.1f} m", *estimate(Hull::sail, length, beam))),
            "Another type of boat replaced a measured draft");
    user.hide();
    require(bool(engine.routing().deleteProfile("My boat")), "Cannot reset the boat");
}

ChartFeature area(const char *type, std::vector<double> box, std::vector<FeatureAttribute> attributes) {
    OGRLinearRing ring;
    for (auto [x, y] : {std::pair{0, 1}, {0, 3}, {2, 3}, {2, 1}, {0, 1}})
        ring.addPoint(box[x], box[y]);
    OGRPolygon shape;
    shape.addRing(&ring);
    ChartFeature feature;
    feature.sourceId = feature.type = feature.sourceType = type;
    feature.geometry.resize(shape.WkbSize());
    require(static_cast<const OGRGeometry &>(shape).exportToWkb(wkbNDR, feature.geometry.data(), wkbVariantIso) == OGRERR_NONE, "Bad test geometry");
    feature.bounds = FeatureBounds{box[0], box[1], box[2], box[3]};
    feature.sourceAttributes = std::move(attributes);
    feature.scaleMinimum = 1;
    return feature;
}
// A checked route comes with the rules of the chart, and a start in a
// marina can move to the water in front of it.
void chartedRoute(const std::filesystem::path &folder, Point size) {
    const std::vector sea{-.1, -.1, .1, .1};
    ChartDataset chart;
    chart.metadata.cell = "HARBOUR";
    chart.metadata.producer = "TEST";
    chart.metadata.edition = "1";
    chart.metadata.update = "0";
    chart.metadata.compilationScale = 12000;
    chart.metadata.depthDatum = "MLLW";
    chart.metadata.depthUnits = "m";
    chart.features = {area("M_COVR", sea, {{"CATCOV", std::int64_t{1}}}),
                      area("DEPARE", sea, {{"DRVAL1", 9.}, {"DRVAL2", 20.}}),
                      area("RESARE", sea, {{"RESTRN", std::vector<std::int64_t>{16}},
                                           {"INFORM", std::string("The discharge of treated and untreated sewage from "
                                                                  "vessels is prohibited here. Ask the harbour master "
                                                                  "about the nearest station for your holding tank")}})};
    const auto database = folder / "features.sqlite";
    api::EngineOptions options;
    options.network.offline = true;
    options.storage.cacheDirectory = folder / "cache";
    options.storage.navigationDatabase = folder / "navigation.sqlite";
    options.storage.featureDatabase = database;
    FeatureStore store(database);
    store.replace("local", "harbour.000", "one", chart);
    auto engine = api::Engine::create(options).value();
    engine->start().value();
    api::RoutingProfile boat{.lengthMeters = 10, .beamMeters = 3, .draftMeters = 2, .airDraftMeters = 14};
    boat.name = "Boat";
    engine->routing().setActiveProfile(boat).value();
    Skipper user{*engine, size};
    user.show();
    user.tap({80, 100});
    user.tap({280, 100});
    user.tap("Auto route");
    user.wait();
    require(user.surface.shows("Use route") && user.surface.shows("Cautions"), "A route hides the rules along it");
    user.tap("Cautions");
    require(user.surface.mentions("No-discharge zone") && user.surface.mentions("The discharge of treated") &&
                user.surface.mentions("holding tank") && user.surface.mentions("HARBOUR"),
            "The charted note is cut off");
    user.planner.locate.reset();
    user.tap("Show");
    require(user.planner.locate.has_value(), "The rule has no place on the chart");
    user.tap("chevron-left-google");
    user.tap("Use route");
    require(user.surface.shows("Cautions") && user.surface.shows("Start guidance"), "The rules are gone after a check");
    // A note that is longer than the page continues on the next one.
    const auto rules = chart.features.back();
    std::string words = "First words.";
    for (int i = 0; i < 90; ++i)
        words += " Vessels must keep clear of the cables and follow the directions of the patrol.";
    chart.features.back().sourceAttributes.back() = {"INFORM", words + " Last words"};
    store.replace("local", "harbour.000", "long", chart);
    engine->processEvents();
    user.planner.edit(*engine, app::RoutePlanner::Edit::removeLast);
    user.draw();
    user.tap({280, 100});
    user.tap("Auto route");
    user.wait();
    user.tap("Cautions");
    require(user.surface.mentions("First words") && !user.surface.mentions("Last words"), "The test note is too short");
    int pages = 1;
    for (; pages < 20 && !user.surface.mentions("Last words"); ++pages)
        user.tap("Next");
    require(pages > 1 && pages < 20 && !user.surface.mentions("First words"), "The end of a long note is out of reach");
    user.tap("Next");
    require(user.surface.mentions("First words"), "A long note does not start over");
    user.tap("chevron-left-google");
    // An unresolved rule is different from missing chart coverage.
    chart.features.back().sourceAttributes.clear();
    store.replace("local", "harbour.000", "unknown", chart);
    engine->processEvents();
    user.planner.edit(*engine, app::RoutePlanner::Edit::validate);
    user.wait();
    require(user.surface.mentions("Check first") && user.surface.mentions("RESARE") &&
                user.surface.mentions("HARBOUR") && !user.surface.mentions("Incomplete data"),
            "Unresolved rule looks like a missing chart");
    user.tap("chevron-left-google");
    chart.features.back() = rules;
    store.replace("local", "harbour.000", "short", chart);
    engine->processEvents();

    // The same trip from a berth on a shoal, about 220 m from deep water.
    const auto berth = user.planner.draft().points.front().position;
    chart.features.push_back(area("DEPARE",
                                  {berth.longitude - .002, berth.latitude - .002, berth.longitude + .002,
                                   berth.latitude + .002},
                                  {{"DRVAL1", 0.}, {"DRVAL2", 1.8}}));
    store.replace("local", "harbour.000", "two", chart);
    engine->processEvents();
    user.planner.edit(*engine, app::RoutePlanner::Edit::removeLast);
    user.draw();
    user.tap({280, 100});
    user.tap("Auto route");
    user.wait();
    require(user.surface.mentions("Departure") && user.surface.mentions("Depth 0.00 m") &&
                user.surface.mentions("Required 2.00 m") && user.surface.mentions("Distance") &&
                user.surface.shows("Move to water") &&
                user.planner.draft().points.front().position == berth,
            "A berth in shoal water leads nowhere");
    const auto bottom = user.frame.bottom;
    user.frame.bottom = 144;
    user.draw();
    bool required = false, distance = false;
    for (int i = 0; i < 8 && user.surface.shows("Next"); ++i) {
        user.tap("Next");
        required |= user.surface.mentions("Required");
        distance |= user.surface.mentions("Distance");
    }
    require(required && distance, "A short screen hid the required depth or move distance");
    user.frame.bottom = bottom;
    user.draw();
    user.tap("Move to water");
    const auto moved = user.planner.draft().points.front().position;
    require(user.planner.pending() && user.points() == 2 && moved != berth &&
                std::abs(moved.latitude - berth.latitude) < .004 && std::abs(moved.longitude - berth.longitude) < .004,
            "The start did not move to the water near the berth");
    user.wait();
    require(user.surface.shows("Use route"), "The route from the moved start failed");
    user.planner.edit(*engine, app::RoutePlanner::Edit::undo);
    require(user.planner.draft().points.front().position == berth, "Undo did not bring the berth back");

    // A turn of an earlier calculation can lie there as well. Once moved, it stays.
    const auto east = user.planner.draft().points.back().position;
    engine->routing().saveDraft({"Turns", {{{east.latitude - .05, berth.longitude}, 1, "South"},
                                           {.position = berth, .id = 2, .generated = true}, {east, 3, "East"}}}).value();
    user.hide();
    user.show();
    user.tap("Saved");
    user.tap("Turns");
    user.tap("Use route");
    require(user.points() == 3 && user.planner.draft().points[1].generated, "The saved turn is missing");
    user.tap({180, 100});
    user.tap("Auto route");
    user.wait();
    user.tap("Move to water");
    require(!user.planner.draft().points[1].generated && user.planner.draft().points[1].position != berth,
            "The next calculation can drop a turn that someone moved");
    user.hide();
    engine->shutdown();
}
} // namespace
int main() try {
    estimates();
    require(MeasureTool::pointName(701) == "ZZ" && MeasureTool::pointName(702) == "AAA",
            "Waypoint labels repeated in a long route");
    const struct Folder {
        std::filesystem::path path = std::filesystem::temp_directory_path() / "bbn-route-touch-tests";
        Folder() {
            std::filesystem::remove_all(path);
            std::filesystem::create_directories(path);
        }
        ~Folder() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } folder;
    api::EngineOptions options;
    options.network.offline = true;
    options.storage.cacheDirectory = folder.path / "cache";
    options.storage.navigationDatabase = folder.path / "navigation.sqlite";
    auto engine = api::Engine::create(options).value();
    engine->start().value();
    viewerRoute(*engine);
    setupBoat(*engine);
    failingLibrary(*engine, options.storage.navigationDatabase);
    for (auto size : {Point{800, 480}, Point{360, 640}, Point{320, 568}, Point{844, 390}}) {
        newRoute(*engine, size);
        newBoat(*engine, size);
    }
    for (auto size : {Point{800, 480}, Point{360, 640}}) {
        const auto charts = folder.path / std::format("charts-{}", size.x);
        std::filesystem::create_directories(charts);
        chartedRoute(charts, size);
        Surface surface;
        app::RoutePlanner planner;
        MeasureTool::Frame frame{
            .size = size, .view = {{0, 0}, 10, 0, 0}, .bottom = size.y - 48, .allow = true, .routes = true};
        auto finger = [&](Uint32 kind, Point p, int id = 1, bool busy = false) {
            SDL_Event event{};
            event.type = kind;
            event.tfinger.touchId = 1;
            event.tfinger.fingerId = id;
            event.tfinger.x = float(p.x / size.x);
            event.tfinger.y = float(p.y / size.y);
            if (!planner.handle(*engine, event, size, busy))
                planner.chartTap(event, size, busy);
            planner.layout(surface, frame);
        };
        auto tap = [&](Point p) {
            finger(SDL_FINGERDOWN, p);
            finger(SDL_FINGERUP, p);
        };
        planner.show(*engine);
        planner.layout(surface, frame);
        finger(SDL_FINGERDOWN, {30, 80});
        finger(SDL_FINGERMOTION, {150, 140});
        finger(SDL_FINGERUP, {30, 80});
        finger(SDL_FINGERDOWN, {30, 80});
        finger(SDL_FINGERDOWN, {150, 80}, 2, true);
        finger(SDL_FINGERUP, {150, 80}, 2);
        finger(SDL_FINGERUP, {30, 80});
        require(planner.draft().points.empty(), "Pan or pinch added a point");
        tap({70, 100});
        tap({280, 100});
        require(planner.draft().points.size() == 2, "Tap release lost");
        tap(surface.find("check-google"));
        tap({70, 100});
        auto old = planner.draft();
        Point grip{70, 154};
        finger(SDL_FINGERDOWN, grip);
        finger(SDL_FINGERMOTION, {120, 160});
        planner.cancel();
        finger(SDL_FINGERUP, {120, 160});
        require(planner.draft() == old, "Interrupted drag changed draft");
        finger(SDL_FINGERDOWN, grip);
        finger(SDL_FINGERMOTION, {100, 160});
        finger(SDL_FINGERMOTION, {130, 160});
        finger(SDL_FINGERUP, {130, 160});
        require(planner.draft() != old, "Drag lost");
        tap(surface.find("undo-iec"));
        require(planner.draft() == old, "Drag required multiple undo steps");
        tap({280, 100});
        finger(SDL_FINGERDOWN, {280,154});
        finger(SDL_FINGERMOTION, {230,160});
        planner.edit(*engine, app::RoutePlanner::Edit::removeLast);
        finger(SDL_FINGERUP, {230,160});
        require(planner.draft().points.size()==1 && planner.draft().points.front()==old.points.front(),
                "Drag moved the surviving point after keyboard deletion");
        tap({70,100});
        tap(surface.find("Details"));
        tap(surface.find("Name"));
        require(!surface.shows("Details") && surface.shows("Q") && surface.shows("shift"), "No typewriter keys");
        for (const char *word : {"Undo", "Apply", "Cancel"}) {
            SDL_Event text{};
            text.type = SDL_TEXTINPUT;
            SDL_strlcpy(text.text.text, word, sizeof text.text.text);
            require(planner.handle(*engine, text, size, false) && planner.typing(), "Text executed a command");
        }
        SDL_Event enter{};
        enter.type = SDL_KEYDOWN;
        enter.key.keysym.sym = SDLK_RETURN;
        planner.handle(*engine, enter, size, false);
        require(planner.draft().points.front().name == "UndoApplyCancel", "Input was not literal");
        MeasureTool ruler;
        ruler.setOpen(true);
        ruler.layout(frame);
        auto drawing = ruler.draw();
        ruler.presented({});
        auto button = ruler.control(MeasureTool::Action::makeRoute);
        require(button.east - button.west >= 48 && button.north - button.south >= 48, "Small Make route control");
        for (auto type : {SDL_FINGERDOWN, SDL_FINGERUP}) {
            SDL_Event event{};
            event.type = type;
            event.tfinger.touchId = 2;
            event.tfinger.x = float(button.center().x / size.x);
            event.tfinger.y = float(button.center().y / size.y);
            require(ruler.handle(event, frame.view), "Ruler leaked tap");
        }
        require(ruler.takeRoute() && !ruler.open(), "Make route lost");
        planner.convert(*engine, ruler.points());
        GeodesicView paths;
        paths.update(frame.view, size);
        const auto &points = planner.draft().points;
        require(paths.route(std::array{points[0].position, points[1].position}) ==
                    std::get<OverlayPaths>(drawing->chart.upsert.front().geometry),
                "Make route changed the ruler path");
        planner.edit(*engine, app::RoutePlanner::Edit::removeLast);
        require(planner.draft().points.size() + 1 == ruler.points().size(), "Edited ruler in place");

        // The shortest path between these equal-latitude points bends well north of the chord.
        const GeoPoint west{-50, 60}, east{50, 60};
        frame.view = {toProjected({0, 60}), 14'000'000 / size.x, 0, 0};
        planner.convert(*engine, std::array{west, east});
        planner.layout(surface, frame);
        const ChartCoordinates camera(frame.view, size, size);
        auto leg = geodesicInverse(west, east);
        auto middle = geodesicDirect(west, leg.initialBearingDegrees, leg.distanceMetres / 2);
        tap({size.x / 2, size.y / 2});
        surface.find("Add"); // The old chord must not select the leg.
        tap(camera.screenAtGeo(middle));
        auto plus = surface.find("+");
        finger(SDL_FINGERDOWN, plus);
        finger(SDL_FINGERMOTION, {plus.x, plus.y + 12});
        require(std::ranges::count_if(surface.batch.upsert, [](const auto &item) {
                    auto path = std::get_if<OverlayScreenPath>(&item.geometry);
                    return path && !path->closed && path->points.size() > 2;
                }) == 2, "Drag preview did not curve both legs");
        planner.cancel();
        planner.layout(surface, frame);
        tap(surface.find("Insert"));
        const auto &edited = planner.draft().points;
        require(edited.size() == 3 && std::abs(edited[1].position.latitude - middle.latitude) < .001,
                "Insert missed the geodesic midpoint");

        // A short Pacific crossing splits at the map edges when centred on Greenwich.
        frame.view = {{0, 0}, worldWidth / size.x, 0, 0};
        planner.convert(*engine, std::array{GeoPoint{170, 0}, GeoPoint{-170, 0}});
        planner.layout(surface, frame);
        tap({size.x / 2, size.y / 2});
        surface.find("Add");
        frame.view.center = toProjected({180, 0});
        frame.view.metersPerPixel /= 10;
        planner.layout(surface, frame);
        tap({size.x / 2, size.y / 2});
        surface.find("Insert");
    }
    engine->shutdown();
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
