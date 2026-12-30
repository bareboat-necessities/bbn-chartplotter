#include "sweep.hpp"
#include <algorithm>
#include <iostream>
#include <ctime>
#ifdef RADAR_SDL
#include <chart_api/chart/adapters/sdl.hpp>
#include <chart_api/chart/coordinates.hpp>
#include <SDL.h>
#endif
using namespace sample;
using Clock = std::chrono::steady_clock;
#ifdef RADAR_SDL
bool hasEcho(Rendering &render, const Image &image, GeoPosition origin, double bearing, double metres) {
    auto target = geodesicDirect({origin.longitude, origin.latitude}, bearing, metres);
    auto pt = render.geoToScreen({target.latitude, target.longitude}, PixelSpace::framebuffer);
    if (!(pt.x >= 1 && pt.y >= 1 && pt.x < image.width - 1 && pt.y < image.height - 1))
        throw std::runtime_error("Expected test location inside capture");
    for (int y = int(pt.y) - 1; y <= int(pt.y) + 1; ++y)
        for (int x = int(pt.x) - 1; x <= int(pt.x) + 1; ++x) {
            const auto i = (y * image.width + x) * 4;
            if (image.rgba[i] > 220 && image.rgba[i + 1] < 60 && image.rgba[i + 2] > 220) return true;
        }
    return false;
}

void checkCardinals(Rendering &render, GeoPosition origin, bool visible) {
    auto image = render.capture().value();
    for (unsigned cardinal = 0; cardinal < 4; ++cardinal)
        if (hasEcho(render, image, origin, 90 * cardinal, 900000. / 1023) != visible)
            throw std::runtime_error(visible ? "Missing projected cardinal echo" : "Stale projected cardinal echo");
}

void checkCoarseGrid(Engine &engine) {
    auto &render = engine.rendering();
    auto &radar = engine.radar();
    auto &actions = engine.actions();
    actions.centerOn({0, 0}).value();
    auto view = actions.view();
    view.metersPerPixel = 6;
    view.rotation = view.tilt = 0;
    actions.restore(view, actions.viewport());
    auto coarse = scanner("A", 2);
    coarse.slots = 4;
    radar.configure(coarse, {true, 1}).value();
    RadarBatch sweep{coarse.id, coarse.generation, {}};
    for (unsigned i = 0; i < 4; ++i) {
        auto row = spoke(coarse, i, i + 1, Clock::now());
        std::ranges::fill(row.samples, 2);
        sweep.spokes.push_back(std::move(row));
    }
    radar.submit(sweep).value();
    engine.processEvents();
    render.update().value();
    auto image = render.capture().value();
    for (unsigned angle = 0; angle < 360; angle += 5)
        if (!hasEcho(render, image, {}, angle, 950) || hasEcho(render, image, {}, angle, 1050))
            throw std::runtime_error("Incorrect four-slot radar extent");

    // The first node is valid. The very next node crosses the Mercator limit.
    ++coarse.generation;
    radar.configure(coarse).value();
    radar.submit({"A", coarse.generation, {spoke(coarse, 0, 1, Clock::now(), {85.051, 0})}}).value();
    render.capture().value();
    const auto status = radar.status("A");
    // Three palette entries, two angles, one projected point and a zero count.
    if (!status.limited || status.uploadedRows || status.uploadedBytes != 12 + 8 + 8 + 4)
        throw std::runtime_error("Incorrect partial radar upload accounting");
}

void render(Engine &engine, bool bench, int frames) {
    auto &render = engine.rendering();
    auto &radar = engine.radar();
    auto &actions = engine.actions();
    const GeoPosition origin{70, 179.999};
    render.attach(sdl::offscreenTarget(800, 480)).value();
    render.setViewport({80, 40, 640, 400}).value();
    actions.centerOn(origin).value();
    auto view = actions.view();
    view.metersPerPixel = 18;
    auto frame = [&] {
        engine.processEvents();
        render.update().value();
        render.renderFrame().value();
    };
    std::cout << render.statistics().device << std::endl;
    auto a = scanner("A", 1), b = scanner("B", 1);
    std::uint64_t seq{}, seq2{};
    for (auto mode : {"off", "single", "dual", "sparse"}) {
        if (!bench && std::string_view(mode) != "single") continue;
        bool dual = std::string_view(mode) == "dual";
        bool sparse = std::string_view(mode) == "sparse";
        bool on = std::string_view(mode) != "off";
        if (sparse) {
            radar.release("B");
            a = scanner("A", 2, true);
        }
        if (on && !dual) radar.configure(a, {true, 1}).value();
        if (dual) radar.configure(b, {true, .5f}).value();
        if (on) feed(radar, a, origin, seq, 2048, Clock::now());
        if (dual) feed(radar, b, origin, seq2, 2048, Clock::now());
        actions.restore(view, actions.viewport());
        if (!bench) {
            for (double degrees : {0., 90., 37.}) {
                view.rotation = degrees;
                view.tilt = degrees == 37 ? 45 : 0;
                actions.restore(view, actions.viewport());
                feed(radar, a, origin, seq, 2048, Clock::now(), 60s);
                frame();
                checkCardinals(render, origin, true);
                render.snapshot("radar-" + std::to_string(int(degrees)) + ".png").value();
            }
            radar.style("A", {false}).value();
            frame();
            checkCardinals(render, origin, false);
            render.snapshot("radar-hidden.png").value();
            render.detach();
            render.attach(sdl::offscreenTarget(800, 480)).value();
            render.setViewport({80, 40, 640, 400}).value();
            actions.restore(view, actions.viewport());
            radar.style("A", {true, 1}).value();
            frame();
            checkCardinals(render, origin, true);
            radar.clear("A", 1);
            frame();
            checkCardinals(render, origin, false);
            checkCoarseGrid(engine);
            render.detach();
            return;
        }
        for (int i = 0; i < 5; ++i) frame();
        std::vector<double> elapsed;
        auto cpu = std::clock();
        auto begin = Clock::now();
        auto bytes = [&] { return radar.status("A").uploadedBytes + radar.status("B").uploadedBytes; };
        auto before = bytes();
        auto last = Clock::now();
        double remainder = 0;
        for (int i = 0; i < frames; ++i) {
            const auto start = Clock::now();
            remainder += std::chrono::duration<double>(start - last).count() * 2048 * 24 / 60;
            unsigned rows = unsigned(remainder);
            remainder -= rows;
            last = start;
            if (on) feed(radar, a, origin, seq, rows, start);
            if (dual) feed(radar, b, origin, seq2, rows, start);
            view.rotation = (i * 2) % 360;
            actions.restore(view, actions.viewport());
            frame();
            elapsed.push_back(std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        }
        const auto seconds = std::chrono::duration<double>(Clock::now() - begin).count();
        const double utilization = 100. * (std::clock() - cpu) / CLOCKS_PER_SEC / seconds;
        std::ranges::sort(elapsed);
        const auto memory = render.memory();
        std::cout << mode << " p50=" << elapsed[(frames - 1) / 2] << "ms p95=" << elapsed[(frames * 95 - 1) / 100]
                  << "ms mapped=" << bytes() - before << " gpuBytes=" << memory.gpuBytes << " cpu=" << utilization
                  << "% retained=" << radar.status("A").retainedBytes + radar.status("B").retainedBytes
                  << " drops=" << radar.status("A").dropped + radar.status("B").dropped << std::endl;
    }
    render.detach();
}
#endif
int main(int argc, char **argv) try {
    EngineOptions options;
    options.network.offline = true;
    options.basemap.enabled = false;
    options.terrain.enabled = false;
    auto engine = Engine::create(options).value();
    if (!engine->capabilities().radar) return 1;
    engine->start().value();
#ifdef RADAR_SDL
    if (argc > 1) {
        SDL_SetMainReady();
        if (SDL_Init(SDL_INIT_VIDEO)) throw std::runtime_error(SDL_GetError());
        const int frames = argc > 2 ? std::stoi(argv[2]) : 40;
        if (frames < 1 || frames > 100000) throw std::invalid_argument("Expected 1 to 100000 frames");
        render(*engine, std::string_view(argv[1]) == "--bench", frames);
        engine->shutdown();
        SDL_Quit();
        return 0;
    }
#endif
    auto &radar = engine->radar();
    auto source = scanner("replay/A", 1);
    radar.configure(source).value();
    std::uint64_t sequence{};
    feed(radar, source, {}, sequence, 2048, Clock::now());
    auto stats = radar.status(source.id);
    std::cout << stats.rows << " rows, " << stats.retainedBytes << " bytes\n";
    return stats.rows == 2048 ? 0 : 1;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
