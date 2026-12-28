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
    auto engine = api::Engine::create(job.configuration).value();
    engine->start().value();
    api::RouteDraft draft{"Island", {{{0, -.01}, 1, "West"}, {{0, .01}, 2, "East"}}};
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
    return api::sdl::run(std::move(job), [&](auto plan) { chart::app::show(std::move(plan), &feed); }, {});
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
