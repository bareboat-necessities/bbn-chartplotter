#include <SDL.h>
#include <chart_api/chart/adapters/sdl.hpp>
#include <chart_api/chart/chartplotter.hpp>
#include <iostream>
using namespace chart_api::chart;
int main(int argc, char** argv) {
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO))
        return 1;
    struct Cleanup {
        ~Cleanup() { SDL_Quit(); }
    } cleanup;
    EngineOptions options;
    options.network.offline = true;
    if (argc > 1)
        options.charts.localInputs.emplace_back(argv[1]);
    auto e = Engine::create(options).value();
    auto& renderer = e->rendering();
    bool loaded = false;
    auto ready = e->events().subscribe<ChartReady>([&](auto&) { loaded = true; });
    renderer.attach(sdl::offscreenTarget(800, 480)).value();
    e->start().value();
    auto end = SDL_GetTicks64() + 15000;
    do {
        renderer.update().value();
        e->processEvents();
        if (renderer.needsFrame())
            renderer.renderFrame().value();
        if (loaded || argc == 1)
            break;
        SDL_Delay(20);
    } while (SDL_GetTicks64() < end);
    if (!loaded && argc > 1) {
        std::cerr << "No chart loaded\n";
        return 1;
    }
    renderer.snapshot("chart.png").value();
}
