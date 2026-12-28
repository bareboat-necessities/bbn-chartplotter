#include <SDL.h>
#include "../../src/ui/route/planner.hpp"
#include <thread>
#include <chart_api/chart/adapters/sdl.hpp>
#include <chart_api/chart/chartplotter.hpp>
#include <ogr_geometry.h>
#include <iostream>
#include <chart_api/chart/coordinates.hpp>

using namespace chart_api::chart;
template <class T> void checked(Result<T> result) {
    if (!result)
        throw std::runtime_error(result.error().message);
}
int main(int argc, char **argv) try {
    std::string_view scenario = argc == 4 ? argv[3] : "island";
    if (argc != 3 && argc != 4)
        throw std::invalid_argument("Expected fixture cache directory and output PNG");
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO))
        throw std::runtime_error(SDL_GetError());
    struct Cleanup {
        ~Cleanup() { SDL_Quit(); }
    } cleanup;
    EngineOptions options;
    options.network.offline = true;
    options.storage.cacheDirectory = argv[1];
    options.storage.navigationDatabase = options.storage.cacheDirectory / "viewer-test.sqlite";
    bool relief = scenario == "relief";
    if (relief) {
        options.terrain.mode = TerrainMode::nautical3d;
        options.terrain.autoDownload = false;
        options.terrain.tiltThreshold = 15;
    }
    auto e = Engine::create(options).value();
    auto &renderer = e->rendering();
    checked(renderer.attach(sdl::offscreenTarget(1200, 700)));
    checked(e->start());
    checked(renderer.update());
    bool maneuver = scenario == "turn" || scenario == "narrow";
    const double x = relief ? .1 : maneuver ? .0009 : .01;
    GeoBounds bounds{-1.3 * x, -.6 * x, 1.3 * x, .6 * x};
    checked(e->actions().fitBounds(bounds));
    RoutingRequest request;
    request.start = {0, -x};
    request.destination = {0, x};
    request.vessel = {.lengthMeters = 10,
                      .beamMeters = 3,
                      .draftMeters = 2,
                      .airDraftMeters = 14,
                      .minimumUnderKeelClearanceMeters = .5,
                      .minimumLateralClearanceMeters = 35};
    std::string heading = "Synthetic island passage    /    Two alternatives";
    std::string label = "Island";
    if (relief) {
        request.vessel.minimumLateralClearanceMeters = 350.;
        e->actions().setRotation(18);
        e->actions().setTilt(53);
        checked(e->layers().show(Layer::terrain));
        heading = "Synthetic 3D terrain    /    Two island passages";
        label.clear();
    }
    if (scenario == "tilt") {
        e->actions().setRotation(18);
        e->actions().setTilt(48);
        heading = "Tilted chart    /    Two island passages";
    }
    if (scenario == "wreck") {
        label = "Wreck";
        heading = "Wreck avoidance    /    Two alternatives";
        request.vessel.minimumLateralClearanceMeters = 125;
    }
    if (maneuver) {
        request.vessel.minimumTurningRadiusMeters = 25;
        request.vessel.minimumLateralClearanceMeters = 1;
        label.clear();
        heading = "Straight channel    /    25 m minimum turn radius";
        if (scenario == "turn") {
            heading = "Tangent turn    /    25 m radius    /    Validated hull envelope";
            request.via = {{.00036, 0}};
        }
    }
    auto other = request;
    bool compare = false;
    if (scenario == "shoal") {
        compare = true;
        label = "1.5 to 5 m";
        heading = "Shoal    /    Magenta draft 2 m    /    Blue draft 1 m";
        other.vessel.draftMeters = 1;
    }
    if (scenario == "bridge") {
        compare = true;
        label = "16 m span";
        heading = "Fixed span    /    Magenta air draft 17 m    /    Blue 14 m";
        request.vessel.airDraftMeters = 17;
    }
    if (scenario == "channel") {
        request.mode = RoutingMode::preferredChannels;
        heading = "Fairway preference    /    Channel shaded in green";
    }
    if (scenario == "tide") {
        compare = true;
        label = "2 to 5 m";
        heading = "Shoal    /    Magenta chart datum    /    Blue assumes +0.6 m";
        other.accountForTides = true;
        other.departure = UtcTime{};
        other.vessel.cruisingSpeedKnots = 6;
        auto &water = other.conditions.emplace();
        water.until = *other.departure + std::chrono::hours(1);
        water.soundingDatum = "MLLW";
        water.minimumWaterLevelMeters = .6;
    }
    if (scenario == "gap") {
        heading = "Missing chart coverage    /    Destination rejected";
        label = "";
    }
    // These comparisons isolate whether the direct track is admissible.
    // Balanced mode may prefer deeper water even for a legal crossing.
    if (compare)
        request.mode = other.mode = RoutingMode::shortestDistance;
    request.alternatives = maneuver || compare || scenario == "channel" ? 1 : 2;
    auto task = e->routing().calculate(request);
    checked(renderer.update());
    checked(renderer.renderFrame());
    auto result = task.waitForResult().value();
    auto candidates = result->candidates;
    if (scenario == "gap") {
        if (result->hasValidatedRoute() || result->status != RouteStatus::incompleteCoverage)
            throw std::runtime_error("Expected missing coverage");
    } else if (!result->hasValidatedRoute())
        throw std::runtime_error("No verified route");
    if (compare) {
        auto second = e->routing().calculate(other).waitForResult().value();
        if (!second->hasValidatedRoute() || second->preferred().waypoints.size() != 2 ||
            candidates.front().waypoints.size() <= 2)
            throw std::runtime_error("Expected a direct passage and a detour");
        candidates.push_back(second->preferred());
    }
    OverlayBatch batch;
    auto add = [&](OverlayGeometry geometry, OverlayStyle style) {
        auto id = batch.upsert.size() + 1;
        batch.upsert.push_back({id, std::move(geometry), style, {.zOrder = static_cast<int>(id)}});
    };
    auto data = e->queries().routingEvidence(bounds).value();
    for (auto &f : data.features) {
        if (!f.id.sourceId.starts_with("bank-") && f.id.sourceId != "island" && f.id.sourceId != "channel" && f.id.sourceId != "shoal" &&
            f.id.sourceId != "span" && f.id.sourceId != "wreck" && f.id.sourceId != "missing")
            continue;
        OGRGeometry *raw{};
        if (OGRGeometryFactory::createFromWkb(f.geometryWkb.data(), nullptr, &raw, f.geometryWkb.size(),
                                              wkbVariantIso) != OGRERR_NONE)
            return 2;
        std::unique_ptr<OGRGeometry> shape(raw);
        if (f.id.sourceId == "span") {
            OverlayPolyline deck;
            auto *line = raw->toLineString();
            for (int i = 0; i < line->getNumPoints(); ++i)
                deck.points.push_back({line->getX(i), line->getY(i)});
            add(deck, {0xff454042U, 0, 9, 10});
            continue;
        }
        if (f.id.sourceId == "wreck") {
            add(OverlayCircle{{raw->toPoint()->getX(), raw->toPoint()->getY()}, 19}, {0xff151515U, 0xff245adaU, 2, 9});
            continue;
        }
        OverlayPolygon polygon;
        auto &ring = polygon.rings.emplace_back();
        if (wkbFlatten(raw->getGeometryType()) != wkbPolygon || raw->IsEmpty())
            return 2;
        auto outline = raw->toPolygon()->getExteriorRing();
        for (int i = 0; i < outline->getNumPoints(); ++i)
            ring.push_back({outline->getX(i), outline->getY(i)});
        auto fill = f.id.sourceId == "channel" ? 0xffbee9b4U : f.id.sourceId == "missing" ? 0xffbfbedaU : 0xffb6def0U;
        add(polygon, {0xff635c42U, relief ? 0U : fill, 2, 10});
    }
    if (scenario == "viewer") {
        if (!e->overlays().apply(std::move(batch)).value().rejected.empty())
            return 3;
        auto &engine = e;
        auto require = [](bool ok, const char *message) {
            if (!ok)
                throw std::runtime_error(message);
        };
        engine->routing().saveProfile("default", request.vessel).value();
        using ::chart::app::RoutePlanner;
        RoutePlanner planner;
        auto finish = [&] {
            auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (planner.pending() && std::chrono::steady_clock::now() < until) {
                engine->processEvents();
                planner.finish(*engine);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            require(planner.reviewing() && !planner.pending(), "Viewer planning or validation failed");
        };
        planner.mark(*engine, request.start, false);
        planner.mark(*engine, request.destination, false);
        finish();
        planner.edit(*engine, RoutePlanner::Edit::useRoute);
        require(planner.draft().points.size() > 2, "Viewer did not accept the detour");
        planner.inspect(*engine, 1, false);
        checked(renderer.update());
        checked(renderer.renderFrame());
        checked(renderer.snapshot(argv[2]));
        require(planner.review(*engine, false) && planner.review(*engine, true), "Viewer review failed");
        auto saved = engine->routing().loadRoute("viewer").value();
        require(saved.size() > 2 && saved.front() == request.start, "Viewer saved wrong plan");
        NavigationState fix;
        fix.fix = FixQuality::standard;
        fix.position = request.start;
        fix.horizontalAccuracyMeters = 0;
        checked(engine->navigation().update(fix));
        planner.inspect(*engine, -1, false);
        planner.inspect(*engine, 0, true);
        require(engine->navigation().snapshot().route.has_value(), "Viewer did not activate the detour");
        planner.edit(*engine, RoutePlanner::Edit::reverse);
        require(planner.review(*engine, true), "Editing disabled the session checkpoint");
        const auto checkpoint = engine->routing().loadPlan("viewer").value();
        require(!checkpoint.empty() && checkpoint.front().activeLeg == 0 && checkpoint.front().points == saved,
                "Checkpoint saved the edited draft instead of active guidance");
        planner.inspect(*engine, 0, true);
        planner.edit(*engine, RoutePlanner::Edit::validate);
        finish();
        require(planner.review(*engine, true) &&
                    engine->routing().loadRoute("viewer").value().front() == request.destination,
                "Viewer failed to save reversal");
        planner.clear(*engine);
        planner.restore(*engine);
        finish();
        planner.clear(*engine);
        engine->shutdown();
        return 0;
    }
    if (scenario == "direct") {
        auto direct = e->routing().validate({request.start, request.destination}, request.vessel).waitForResult().value();
        if (direct->status != RouteStatus::prohibitedPassage)
            throw std::runtime_error("Expected blocked direct passage");
        candidates.clear();
        heading = "Direct passage rejected    /    Land intersection";
        OverlayPolyline blocked;
        blocked.points = {{-x, 0}, {x, 0}};
        add(blocked, {0xff2929bfU, 0, 4, 12});
    }
    for (size_t i = 0; i < candidates.size(); ++i) {
        OverlayPolyline line;
        for (auto p : candidates[i].waypoints)
            line.points.push_back({p.longitude, p.latitude});
        auto color = i ? 0xff996920U : 0xff9925a4U;
        auto &route = candidates[i];
        const auto &axis = route.sweepAxis.empty() ? route.waypoints : route.sweepAxis;
        if (scenario == "turn") {
            line.points.clear();
            for (auto p : axis)
                line.points.push_back({p.longitude, p.latitude});
        }
        for (size_t j = 1; j < axis.size(); ++j) {
            GeoPoint a{axis[j-1].longitude, axis[j-1].latitude}, b{axis[j].longitude, axis[j].latitude};
            auto track = ::chart::geodesicInverse(a, b);
            OverlayPolygon shape;
            auto &ring = shape.rings.emplace_back();
            double radius = route.sweepAxis.empty() ? route.corridorRadiusMeters : route.sweepRadiiMeters[j-1];
            for (int k = 0; k <= 12; ++k)
                ring.push_back(::chart::geodesicDirect(a, track.initialBearingDegrees + 90 + 15 * k, radius));
            for (int k = 0; k <= 12; ++k)
                ring.push_back(::chart::geodesicDirect(b, track.finalBearingDegrees - 90 + 15 * k, radius));
            add(shape, {color & 0x77ffffffU, color & 0x33ffffffU, 1, 10});
        }
        add(line, {color, 0, 4, 12});
        for (auto p : route.waypoints)
            add(OverlaySymbol{{p.longitude,p.latitude}, 0, OverlayGlyph::diamond}, {color, 0xffffffffU, 2, 12});
    }
    add(OverlayAnnotation{{36, 50}, "BBN    /    Test chart    /    " + heading, true, 1120},
        {0xff281909U, 0xffffffffU, 1, 21});
    for (auto [lon, label] : {std::pair{-x, "Departure"}, std::pair{x, "Destination"}, std::pair{0., label.c_str()}})
        if (*label)
            add(OverlayText{{lon, 0}, label, {0, -35}}, {0xff281909U, 0xffffffffU, 1, 15});
    if (scenario == "gap") {
        for (auto p : {request.start, request.destination})
            add(OverlaySymbol{{p.longitude, p.latitude}, 0, OverlayGlyph::diamond}, {0xff422753U, 0xfff5faffU, 3, 16});
    }
    if (!e->overlays().apply(std::move(batch)).value().rejected.empty())
        return 3;
    checked(renderer.update());
    checked(renderer.renderFrame());
    if (relief) {
        for (unsigned i = 0; i < 100; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(80));
            e->processEvents();
            checked(renderer.update());
            if (i % 5 == 0 || renderer.needsFrame())
                checked(renderer.renderFrame());
            if (i > 38 && e->layers().status(Layer::terrain).effective)
                break;
        }
        if (!e->layers().status(Layer::terrain).effective)
            throw std::runtime_error("Terrain layer unavailable");
    }
    checked(renderer.snapshot(argv[2]));
    e->shutdown();
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
