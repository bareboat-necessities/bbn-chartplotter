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
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> w(
        SDL_CreateWindow("BBN Viewer", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 960, 600,
                         SDL_WINDOW_RESIZABLE | SDL_WINDOW_VULKAN),
        SDL_DestroyWindow);
    if (!w)
        return 1;
    EngineOptions o;
    o.network.offline = true;
    if (argc > 1)
        o.charts.localInputs.emplace_back(argv[1]);
    auto engine = Engine::create(o).value();
    auto& r = engine->rendering();
    auto wake = SDL_RegisterEvents(1);
    engine->events().setWakeupCallback([wake] {
        SDL_Event e{};
        e.type = wake;
        SDL_PushEvent(&e);
    });
    r.attach(sdl::windowTarget(w.get())).value();
    engine->start().value();
    for (;;) {
        engine->processEvents();
        if (auto result = r.update(); !result) {
            std::cerr << result.error().message << '\n';
            return 1;
        }
        if (r.needsFrame())
            r.renderFrame().value();
        auto next = r.nextDeadline();
        auto wait = next
                        ? std::chrono::ceil<std::chrono::milliseconds>(*next - std::chrono::steady_clock::now()).count()
                        : 1000;
        SDL_Event e;
        if (!SDL_WaitEventTimeout(&e, int(std::clamp<long long>(wait, 0, 1000))))
            continue;
        do {
            if (e.type == SDL_QUIT || (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE))
                return 0;
            if (e.type == SDL_WINDOWEVENT)
                r.requestFrame();
            if (e.type == SDL_MOUSEWHEEL) {
                int x, y;
                SDL_GetMouseState(&x, &y);
                engine->actions().zoomAt({double(x), double(y)}, std::pow(1.2, e.wheel.y));
            }
            if (e.type == SDL_MOUSEMOTION && e.motion.state & SDL_BUTTON_LMASK)
                engine->actions().panByPixels({double(e.motion.xrel), double(e.motion.yrel)});
        } while (SDL_PollEvent(&e));
    }
}
