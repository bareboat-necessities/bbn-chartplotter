// Manual SDL playback host, intentionally not linked into the chartplotter.
// Use navigation-query-tests --routing-fixture DIR island and an isolated
// XDG_DATA_HOME. The test fix and all chart coordinates are synthetic.
#include "../src/app/cli/arguments.hpp"
#include "../src/app/host.hpp"
#include <chart_api/chart/console.hpp>
#include <chart_api/chart/language.hpp>
#include <iostream>
#include <thread>

int main(int argc, char **argv) try {
    using namespace std::chrono;
    namespace api = chart_api::chart;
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
    auto previous = engine->routing().draft(draft.name);
    engine->routing().saveDraft(draft, previous ? std::optional{previous.value().revision} : std::nullopt).value();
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
    const auto palette = job.configuration.portrayal.palette;
    return api::sdl::run(
        std::move(job),
        [&](api::sdl::SessionPlan plan) {
            // A feature-store fixture has no display tiles. Portray the exact
            // DEPARE and LNDARE shapes below the viewer route at startup.
            auto open = plan.open;
            plan.open = [open, palette](api::Engine &viewer, SDL_Window *window, double scale, double symbols) {
                auto session = open(viewer, window, scale, symbols);
                const bool day = palette == api::Palette::day;
                const bool dusk = palette == api::Palette::dusk;
                const unsigned seaColor = day ? 0xffeedfd2u : dusk ? 0xff493524u : 0xff1b120eu;
                const unsigned coast = day ? 0xff564436u : dusk ? 0xffbed3ddu : 0xff6686b9u;
                const unsigned island = day ? 0xff98dce6u : dusk ? 0xff416279u : 0xff223b53u;
                api::OverlayPolygon water;
                water.rings.push_back({{-.1, -.1}, {.1, -.1}, {.1, .1}, {-.1, .1}, {-.1, -.1}});
                api::OverlayPolygon land;
                land.rings.push_back({{-.001, -.002}, {.001, -.002}, {.001, .002}, {-.001, .002}, {-.001, -.002}});
                api::OverlayBatch setup;
                setup.upsert.push_back({59, water, {seaColor, seaColor, 1}, {.pickable = false, .zOrder = -2}});
                setup.upsert.push_back({60, land, {coast, island, 2}, {.pickable = false, .zOrder = -1}});
                setup.upsert.push_back({61,
                                        api::OverlayText{{0, .003}, "ISLAND · SIMULATION", {}},
                                        {coast, seaColor, 1, 12},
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
