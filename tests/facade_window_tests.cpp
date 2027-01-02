#include <SDL.h>
#include <algorithm>
#include <atomic>
#include <chart_api/chart/adapters/vulkan.hpp>
#include <chart_api/chart/chartplotter.hpp>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iostream>
#include <numeric>
#include <thread>
using namespace chart_api::chart;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x))                                                                                                      \
            throw std::runtime_error(#x);                                                                              \
    } while (false)
// Exercise independent visibility on both chart types through the public API.
// The window has a custom viewport, the offscreen raster is near the date line.
void forecastOverlay(Engine& engine, Pixel marker, std::optional<OverlayId> ship) {
    auto& w = engine.weather();
    auto& r = engine.rendering();
    auto& layers = engine.layers();
    CHECK(w.open(std::filesystem::path(__FILE__).parent_path() / "weather/gfs.grib2"));
    CHECK(w.wait());
    CHECK(w.state().field == WeatherField::wind);
    auto render = [&] {
        CHECK(r.update());
        auto image = r.capture();
        CHECK(image && !w.state().resourceLimited);
        return std::move(image).value().rgba;
    };
    for (bool users : {false, true}) {
        CHECK(users ? layers.show(Layer::userOverlays) : layers.hide(Layer::userOverlays));
        CHECK(layers.hide(Layer::weather));
        auto hidden = render();
        CHECK(!layers.status(Layer::weather).effective);
        CHECK(layers.show(Layer::weather));
        CHECK(w.setOpacity(.4));
        const auto before = r.statistics().activity.overlayDrawCalls;
        auto visible = render();
        CHECK(visible != hidden && layers.status(Layer::weather).effective);
        if (!users) {
            // An empty echo still splits the weather and user passes. The
            // weather draws must remain in the cumulative overlay counters.
            const auto after = r.statistics().activity.overlayDrawCalls;
            CHECK(after > before);
            auto& radar = engine.radar();
            CHECK(radar.configure({"weather-test", 1, 4, 2, false, true, {{}}}));
            RadarSpoke row;
            row.bearing = 0;
            row.antenna = r.screenToGeo(marker);
            row.sequence = 1;
            row.rangeMeters = 1000;
            row.received = std::chrono::steady_clock::now();
            row.deadline = row.received + std::chrono::seconds(4);
            row.samples = {0, 0};
            CHECK(radar.submit({"weather-test", 1, {row}}));
            render();
            CHECK(radar.status("weather-test").uploadedRows == 1);
            CHECK(r.statistics().activity.overlayDrawCalls - after == after - before);
            radar.release("weather-test");
        }
        auto hits = engine.overlays().pick(marker).value();
        if (users && ship)
            CHECK(hits.size() == 1 && hits.front().id == *ship);
        else
            CHECK(hits.empty());
        CHECK(w.setOpacity(1));
        CHECK(render() != visible);
        CHECK(w.setOpacity(0));
        CHECK(render() != visible);
    }
    CHECK(w.setOpacity(.4));
    engine.actions().orient(35, 40, marker);
    auto turned = render();
    w.close();
    CHECK(render() != turned);
    engine.actions().orient(-35, -40, marker);
    CHECK(r.update() && r.renderFrame());
}

// The embedded target must draw the same installed coverage at world scale
// as the standalone viewer, including when there are no resident charts.
void cachedOverview(const std::filesystem::path& cache) {
    std::filesystem::create_directories(cache / "noaa");
    std::ofstream(cache / "noaa/catalog-v1.txt") << "NOAA-ENC-COVERAGE-1 1\nUS4GAPAA 2 2 24 24\n";
    std::ofstream(cache / "noaa/US4GAPAA.zip").put('\n');
    EngineOptions options;
    options.network.offline = true;
    options.storage.cacheDirectory = cache;
    options.basemap.enabled = options.terrain.enabled = false;
    options.display.graticule = false;
    options.charts.automaticRegionalProviders = false;
    auto engine = Engine::create(options).value();
    auto& display = engine->rendering();
    CHECK(display.attach(sdl::offscreenTarget(640, 400)));
    CHECK(engine->start());
    engine->actions().zoomAt({320, 200}, .01);
    auto draws = [&] { return display.statistics().activity.overlayDrawCalls; };
    for (int i = 0; i < 500 && !draws(); ++i) {
        CHECK(display.update());
        if (display.needsFrame()) CHECK(display.renderFrame());
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(draws());
    auto outlined = display.capture().value();
    CHECK(engine->layers().hide(Layer::nauticalCharts));
    CHECK(display.update());
    auto before = draws();
    CHECK(display.capture().value().rgba != outlined.rgba);
    CHECK(draws() == before);
}

struct Hooks {
    unsigned prepare{}, draw{}, release{};
    bool valid = true;
};
// Without the symbol catalogue, the basemap and a chart with built-in symbols still go dark for the night.
void nightWithoutCatalogue(const std::filesystem::path& cache, const std::optional<std::filesystem::path>& cell = {}) {
    std::filesystem::create_directories(cache);
    EngineOptions options;
    options.network.offline = true;
    options.storage.cacheDirectory = cache;
    options.terrain.enabled = false;
    options.charts.automaticRegionalProviders = false;
    if (cell) {
        options.charts.localInputs.emplace_back(*cell);
        options.charts.view = GeoBounds{-71.06, 42.34, -71.02, 42.36};
    }
    auto engine = Engine::create(options).value();
    auto& r = engine->rendering();
    bool ready = !cell;
    auto loaded = engine->events().subscribe<ChartReady>([&](auto&) { ready = true; });
    CHECK(r.attach(sdl::offscreenTarget(320, 200)));
    CHECK(engine->start());
    for (int i = 0; i < 1000 && !ready; ++i) {
        CHECK(r.update());
        engine->processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(ready);
    std::vector<Palette> changes;
    std::string limited;
    auto a = engine->events().subscribe<PortrayalChanged>([&](auto& e) { changes.push_back(e.palette); });
    auto b = engine->events().subscribe<RenderingLimited>([&](auto& e) { limited = e.message; });
    const auto brightness = [&] {
        const auto image = r.capture().value();
        return std::accumulate(image.rgba.begin(), image.rgba.end(), 0.) / double(image.rgba.size());
    };
    const auto choose = [&](Palette palette) {
        changes.clear();
        auto wanted = engine->options().snapshot();
        wanted.portrayal.palette = palette;
        CHECK(engine->options().apply(wanted));
        for (int i = 0; i < 500 && changes.empty() && limited.empty(); ++i) {
            CHECK(r.update());
            engine->processEvents();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (!limited.empty()) throw std::runtime_error(limited);
        CHECK(changes == std::vector{palette});
        CHECK(r.update());
        return brightness();
    };
    CHECK(r.update());
    const auto day = brightness(), dusk = choose(Palette::dusk), night = choose(Palette::night);
    CHECK(dusk < day - 30 && night < dusk - 10);
    CHECK(std::abs(choose(Palette::day) - day) < 3);
}
int main(int argc, char** argv) {
    CHECK(argc == 3);
    CHECK(SDL_Init(SDL_INIT_VIDEO) == 0);
    struct Quit {
        ~Quit() { SDL_Quit(); }
    } quit;
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("host", 0, 0, 640, 400, SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN), SDL_DestroyWindow);
    CHECK(window);
    cachedOverview(std::filesystem::path(argv[1]) / "overview");
    nightWithoutCatalogue(std::filesystem::path(argv[1]) / "night");
    nightWithoutCatalogue(std::filesystem::path(argv[1]) / "night", argv[2]);
    EngineOptions options;
    options.network.offline = true;
    options.storage.cacheDirectory = argv[1];
    options.basemap.enabled = false;
    options.terrain.enabled = false;
    options.charts.localInputs.emplace_back(argv[2]);
    options.charts.automaticRegionalProviders = false;
    options.charts.view = GeoBounds{-71.06, 42.34, -71.02, 42.36};
    Hooks hooks;
    std::atomic<unsigned> wakes{};
    const bool measure = std::getenv("CHART_API_FACADE_TIMING");
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    auto engine = Engine::create(options).value();
    auto& r = engine->rendering();
    auto target = vulkan::windowTarget(window.get(),
                                       {&hooks,
                                        [](void* p, const vulkan::Frame& f) noexcept {
                                            auto& h = *static_cast<Hooks*>(p);
                                            h.valid &= f.commands && f.device && f.pass && f.slot < f.framesInFlight;
                                            h.prepare++;
                                        },
                                        [](void* p, const vulkan::Frame& f) noexcept {
                                            // A host control outside the embedded chart.
                                            VkClearAttachment red{};
                                            red.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                                            red.clearValue.color = {{1.f, 0.f, 0.f, 1.f}};
                                            VkClearRect box{{{0, 0}, {8, 8}}, 0, 1};
                                            vkCmdClearAttachments(f.commands, 1, &red, 1, &box);
                                            auto& h = *static_cast<Hooks*>(p);
                                            h.draw++;
                                            h.valid &= h.draw == h.prepare;
                                        },
                                        [](void* p, VkDevice) noexcept { static_cast<Hooks*>(p)->release++; }});
    engine->events().setWakeupCallback([&] { ++wakes; });
    std::string ready, failed;
    auto a = engine->events().subscribe<ChartReady>([&](auto& e) { ready = e.chartId; });
    auto b = engine->events().subscribe<ChartFailed>([&](auto& e) { failed = e.reason; });
    auto attach = r.attach(target);
    if (!attach)
        throw std::runtime_error(attach.error().message);
    CHECK(engine->start());
    CHECK(r.setViewport({80, 50, 480, 300}));
    for (int i = 0; i < 500 && ready.empty() && failed.empty(); ++i) {
        SDL_PumpEvents();
        auto u = r.update();
        if (!u)
            throw std::runtime_error(u.error().message);
        engine->processEvents();
        if (r.needsFrame())
            CHECK(r.renderFrame());
        if (measure && !ready.empty())
            std::cout << "first_chart_ms=" << std::chrono::duration<double, std::milli>(Clock::now() - start).count()
                      << '\n';
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (!failed.empty())
        throw std::runtime_error(failed);
    CHECK(!ready.empty());
    CHECK(wakes);
    CHECK(r.update());
    auto image = r.capture();
    CHECK(image && image.value().width == 640 && image.value().height == 400);
    const auto& pixels = image.value().rgba;
    CHECK(pixels[0] == 255 && pixels[1] == 0 && pixels[2] == 0);
    CHECK(r.statistics().presented);
    auto& layers = engine->layers();
    auto stack = layers.chartStack();
    CHECK(stack.size() == 1 && stack.front().id == ready && stack.front().active);
    auto painted = layers.painted().charts;
    CHECK(painted.size() == 1 && painted.front().id == ready && !painted.front().rasterDepthUnits);
    CHECK(painted.front().nativeScale == stack.front().nativeScale);
    // Away from the chart's own position it leaves the center, not the view.
    {
        auto& camera = engine->actions();
        const auto home = camera.view();
        const auto area = stack.front().coverage;
        auto beside = home;
        beside.center.x = std::midpoint(area.west, area.east) + .75 * (area.east - area.west);
        beside.metersPerPixel *= 2; // The chart is still in the view.
        // The loader picks the charts of the new center in the background.
        const auto settle = [&](const View& view, std::size_t count) {
            camera.restore(view, camera.viewport());
            for (int i = 0; i < 500 && (!i || layers.chartStack().size() != count); ++i) {
                CHECK(r.update() && r.renderFrame());
                engine->processEvents();
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            CHECK(layers.chartStack().size() == count);
        };
        settle(beside, 0);
        painted = layers.painted().charts;
        CHECK(painted.size() == 1 && painted.front().id == ready);
        settle(home, 1);
        // A chosen chart is let go once the center has left it, and a hidden one stays hidden.
        CHECK(layers.isolate(ready));
        CHECK(layers.selection().reference == ready && layers.selection().isolated);
        settle(beside, 0);
        for (int i = 0; i < 500 && !layers.selection().automatic(); ++i) {
            CHECK(r.update() && r.renderFrame());
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(layers.selection().automatic());
        settle(home, 1);
        CHECK(layers.hideChart(ready));
        settle(beside, 0);
        CHECK(layers.selection().hidden == std::vector{ready});
        CHECK(layers.showChart(ready) && layers.selection().automatic());
        settle(home, 1);
        CHECK(!layers.chartStack().front().hidden);
    }
    CHECK(layers.status(Layer::shorelines).effective);
    CHECK(layers.hide(Layer::nauticalCharts));
    CHECK(layers.painted().charts.empty());
    CHECK(layers.show(Layer::nauticalCharts));
    painted = layers.painted().charts;
    CHECK(painted.size() == 1 && painted.front().id == ready);
    CHECK(r.update() && r.renderFrame());
    CHECK(layers.hideChart(ready));
    CHECK(r.update() && r.renderFrame());
    stack = layers.chartStack();
    CHECK(stack.size() == 1 && stack.front().hidden && !stack.front().active);
    CHECK(layers.selection().hidden == std::vector{ready});
    CHECK(layers.showChart(ready));
    CHECK(layers.selection().automatic() && !layers.chartStack().front().hidden);
    CHECK(r.update() && r.renderFrame());
    stack = layers.chartStack();
    CHECK(stack.size() == 1 && stack.front().active);
    CHECK(layers.hideChart(ready));
    CHECK(r.update() && r.renderFrame());
    CHECK(layers.painted().charts.empty());
    CHECK(layers.status(Layer::shorelines).effective); // Independent worldwide shoreline.
    CHECK(layers.isolate(ready));
    CHECK(r.update() && r.renderFrame());
    stack = layers.chartStack();
    CHECK(stack.size() == 1 && !stack.front().hidden && stack.front().active);
    CHECK(layers.status(Layer::shorelines).effective);
    CHECK(layers.selection().isolated && layers.selection().hidden.empty());
    CHECK(layers.quilt(ready));
    CHECK(layers.selection().reference == ready && !layers.selection().isolated);
    layers.restoreAutomaticSelection();
    CHECK(layers.selection().automatic());
    auto& overlays = engine->overlays();
    auto ships = overlays.createGroup("Ships").value();
    Pixel marker{300, 180};
    auto location = r.screenToGeo(marker);
    auto symbol = overlays
                      .add(ships, {.geometry = OverlaySymbol{{location.longitude, location.latitude}, 0},
                                   .style = {0xff0088ff, 0xff0088ff, 2, 28}})
                      .value();
    CHECK(r.update() && r.capture());
    auto hits = overlays.pick(marker).value();
    CHECK(!hits.empty() && hits.front().id == symbol);
    forecastOverlay(*engine, marker, symbol);
    CHECK(overlays.setVisible(ships, false));
    CHECK(r.update() && r.capture());
    CHECK(overlays.pick(marker).value().empty());
    CHECK(layers.status(Layer::graticuleFrame).effective);
    CHECK(layers.hide(Layer::graticuleFrame));
    CHECK(r.update() && r.renderFrame());
    CHECK(layers.status(Layer::graticule).effective && !layers.status(Layer::graticuleFrame).effective);
    CHECK(layers.show(Layer::graticuleFrame));
    CHECK(layers.hide(Layer::graticule));
    CHECK(r.needsFrame());
    CHECK(r.update() && r.renderFrame());
    CHECK(layers.status(Layer::graticule).reason == VisibilityReason::disabled);
    bool idle = false;
    for (int i = 0; i < 100 && !idle; i++) {
        engine->processEvents();
        CHECK(r.update());
        idle = !r.needsFrame();
        if (!idle)
            CHECK(r.renderFrame());
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(idle);
    if (measure) {
        // Idle with no new submissions. Include worker activity in process CPU.
        auto wall = Clock::now();
        auto cpu = std::clock();
        std::this_thread::sleep_for(std::chrono::seconds(2));
        const auto seconds = std::chrono::duration<double>(Clock::now() - wall).count();
        std::cout << "idle_cpu_percent=" << (std::clock() - cpu) * 100. / CLOCKS_PER_SEC / seconds << '\n';
        std::vector<double> times;
        auto& camera = engine->actions();
        for (int frame = 0; frame < 210; ++frame) {
            auto begin = Clock::now();
            const bool out = frame % 30 < 15;
            camera.panByPixels({out ? 2. : -2., 0});
            camera.zoomAt({320, 200}, out ? 1.005 : 1. / 1.005);
            engine->processEvents();
            r.update().value();
            CHECK(r.renderFrame().value());
            if (frame >= 10)
                times.push_back(std::chrono::duration<double, std::milli>(Clock::now() - begin).count());
        }
        std::ranges::sort(times);
        std::cout << "pan_zoom_ms p50=" << times[99] << " p95=" << times[189] << " p99=" << times[197] << '\n';
        unsigned events{};
        auto moved = engine->events().subscribe<ViewChanged>([&](const auto&) { ++events; });
        const auto begin = Clock::now();
        for (unsigned i = 0; i < 20000; ++i) {
            camera.panByPixels({i % 2 ? 1. : -1., 0});
            engine->processEvents();
        }
        CHECK(events == 20000);
        std::cout << "pan_dispatch_ns="
                  << std::chrono::duration<double, std::nano>(Clock::now() - begin).count() / events << '\n';
    }
    CHECK(hooks.valid && hooks.prepare && hooks.draw == hooks.prepare);
    std::cout << "Loaded " << ready << " on " << r.statistics().device << std::endl;
    r.detach();
    CHECK(layers.painted().charts.empty());
    CHECK(hooks.release == 1);
    CHECK(SDL_GetWindowID(window.get()));
    CHECK(r.attach(sdl::offscreenTarget(320, 200)));
    CHECK(r.update());
    auto shot = r.capture();
    CHECK(shot && shot.value().width == 320 && shot.value().height == 200);
    engine->shutdown();

    // Hide the layer before the imported Brazil sheet reaches residency.
    options.charts.localInputs.clear();
    options.charts.providers = {Provider::brasil};
    options.charts.remoteCells = {"brasil:1501"};
    options.charts.view = GeoBounds{179.25, -0.04, 179.39, 0.04};
    auto raster = Engine::create(options).value();
    auto& display = raster->rendering();
    auto& sheets = raster->layers();
    CHECK(sheets.hide(Layer::rasterCharts));
    CHECK(display.attach(sdl::offscreenTarget(320, 200)));
    CHECK(raster->start());
    ready.clear();
    auto loaded = raster->events().subscribe<ChartReady>([&](auto& e) { ready = e.chartId; });
    auto error = raster->events().subscribe<ChartFailed>([](auto& e) { std::cerr << e.reason << '\n'; });
    for (int i = 0; i < 500 && ready.empty(); ++i) {
        CHECK(display.update());
        raster->processEvents();
        if (display.needsFrame())
            CHECK(display.renderFrame());
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(!ready.empty());
    CHECK(display.capture());
    auto hidden = sheets.chartStack();
    CHECK(!hidden.empty() && !hidden.front().active);
    CHECK(sheets.painted().charts.empty());
    CHECK(sheets.show(Layer::rasterCharts));
    CHECK(display.update() && display.capture());
    auto visible = sheets.chartStack();
    CHECK(!visible.empty() && visible.front().active);
    auto printed = sheets.painted().charts;
    CHECK(!printed.empty() && printed.front().rasterDepthUnits == visible.front().rasterDepthUnits);
    CHECK(sheets.status(Layer::rasterCharts).effective);
    forecastOverlay(*raster, {160, 100}, {});
}
