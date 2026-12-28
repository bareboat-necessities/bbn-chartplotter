// Manual SDL playback host, intentionally not linked into the chartplotter.
// Use navigation-query-tests --routing-fixture DIR island and an isolated
// XDG_DATA_HOME. The test fix and all chart coordinates are synthetic.
#include "../src/app/cli/arguments.hpp"
#include "../src/app/host.hpp"
#include <bbn/chart/console.hpp>
#include <bbn/chart/language.hpp>
#include <iostream>
#include <thread>

int main(int argc, char **argv) try {
    using namespace std::chrono;
    namespace api = bbn::chart;
    api::initializeRuntime();
    chart::ui::selectLanguage();
    auto job = chart::app::cli::parse(argc, argv);
    job.configuration.network.offline = true;
    // Keep playback drafts out of the operator's navigation database.
    job.configuration.storage.navigationDatabase = job.configuration.storage.cacheDirectory / "replay.sqlite";
    auto engine = api::Engine::create(job.configuration).value();
    engine->start().value();
    api::RouteDraft draft{"Island", {{{0, -.01}, 1, "West"}, {{0, .01}, 2, "East"}}};
    api::RoutingProfile boat;
    boat.name = "Demo";
    boat.lengthMeters = 10;
    boat.beamMeters = 3;
    boat.draftMeters = 2;
    boat.airDraftMeters = 14;
    boat.minimumUnderKeelClearanceMeters = .5;
    boat.minimumLateralClearanceMeters = 1;
    boat.minimumOverheadClearanceMeters = 1;
    boat.cruisingSpeedKnots = 5;
    engine->routing().setActiveProfile(boat).value();
    engine->routing().saveDraft(draft, true).value();
    engine->shutdown();
    chart::navigation::NavigationState feed;
    std::jthread replay([&](std::stop_token token) {
        chart::navigation::State fix;
        fix.courseTrue = 45;
        fix.speedMetresPerSecond = 6 * 1852.f / 3600;
        fix.accuracyMetres = 0;
        while (!token.stop_requested()) {
            fix.position = chart::navigation::Position{0, -.01, floor<milliseconds>(system_clock::now())};
            fix.valid = !std::filesystem::exists("simulate-loss");
            feed.set(fix);
            std::this_thread::sleep_for(milliseconds(500));
        }
    });
    return api::sdl::run(
        std::move(job),
        [&](api::sdl::SessionPlan plan) {
            // A feature-store fixture has no display tiles. Portray the exact
            // LNDARE rectangle as a native host overlay, below the viewer route.
            auto open = plan.open;
            plan.open = [open](api::Engine &viewer, SDL_Window *window, double scale, double symbols) {
                auto session = open(viewer, window, scale, symbols);
                api::OverlayPolygon land;
                land.rings.push_back({{-.001, -.002}, {.001, -.002}, {.001, .002}, {-.001, .002}, {-.001, -.002}});
                api::OverlayBatch setup;
                setup.upsert.push_back({60, land, {0xff564436, 0xff98dce6, 2}, {.pickable = false}});
                setup.upsert.push_back({61,
                                        api::OverlayText{{0, .003}, "ISLAND · SIMULATION", {}},
                                        {0xff402711, 0xffdceef6, 1, 12},
                                        {.pickable = false}});
                viewer.overlays().apply(std::move(setup)).value();
                return session;
            };
            chart::app::show(std::move(plan), &feed);
        },
        {});
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
