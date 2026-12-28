#include <SDL.h>
#include <array>
#include <chart_api/chart/adapters/vulkan.hpp>
#include <chart_api/chart/chartplotter.hpp>
#include <cstdlib>
#include <format>
#include <iostream>
#ifdef CHART_API_WITH_UWD
#include <uwd/painter.hpp>
#include <uwd/vulkan_renderer.hpp>
#endif
using namespace chart_api::chart;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr int width = 960, height = 600, bar = 56;
constexpr std::array labels{"Zoom +", "Zoom -", "North up", "Heading", "Depths", "Lights", "Follow"};
constexpr int step = width / int(labels.size());

#ifdef CHART_API_WITH_UWD
struct Toolbar {
    uwd::DrawList list;
    std::unique_ptr<uwd::VulkanRenderer> renderer;
    std::exception_ptr error;
    using Frame = vulkan::Frame;
    static void prepare(void* pointer, const Frame& f) noexcept {
        auto& t = *static_cast<Toolbar*>(pointer);
        if (t.error)
            return;
        try {
            if (!t.renderer) {
                bool srgb = f.format == VK_FORMAT_B8G8R8A8_SRGB || f.format == VK_FORMAT_R8G8B8A8_SRGB;
                t.renderer = std::make_unique<uwd::VulkanRenderer>(
                    f.physical, f.device, uwd::VulkanTarget{f.pass, 0, f.samples, srgb}, f.framesInFlight);
            }
            if (t.list.width() != int(f.extent.width) || t.list.height() != int(f.extent.height)) {
                t.list.begin(int(f.extent.width), int(f.extent.height));
                uwd::Painter p(t.list, uwd::default_font());
                p.push({}, float(f.extent.width) / width);
                p.box({0, 0, width, bar}, 0, uwd::rgb(0x0a1d32));
                for (unsigned i = 0; i < labels.size(); i++) {
                    auto left = float(i * step);
                    p.box({left + 4, 6, step - 8, bar - 12}, 7, uwd::rgb(0x1b405b));
                    p.text(labels[i], {left + step * .5f, bar * .5f}, 16, uwd::rgb(0xf3fafc));
                }
            }
            t.renderer->prepare(f.commands, f.slot, t.list);
        } catch (...) {
            t.error = std::current_exception();
        }
    }
    static void draw(void* pointer, const Frame& f) noexcept {
        auto& t = *static_cast<Toolbar*>(pointer);
        if (t.error)
            return;
        try {
            t.renderer->draw(f.commands, f.slot, t.list);
        } catch (...) {
            t.error = std::current_exception();
        }
    }
    static void release(void* pointer, VkDevice) noexcept { static_cast<Toolbar*>(pointer)->renderer.reset(); }
};
#endif
int main(int argc, char** argv) try {
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO))
        throw std::runtime_error(SDL_GetError());
    struct Cleanup {
        ~Cleanup() { SDL_Quit(); }
    } cleanup;
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Harbor | simulated navigation", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, width, height,
                         SDL_WINDOW_VULKAN | SDL_WINDOW_ALLOW_HIGHDPI),
        SDL_DestroyWindow);
    if (!window)
        throw std::runtime_error(SDL_GetError());
#ifdef CHART_API_WITH_UWD
    Toolbar toolbar;
#endif
    EngineOptions o;
    o.network.offline = true;
    if (argc > 1)
        o.charts.localInputs.emplace_back(argv[1]);
    o.charts.view = GeoBounds{-74.09, 40.655, -73.99, 40.72};
    auto e = Engine::create(o).value();
    auto wake = SDL_RegisterEvents(1);
    e->events().setWakeupCallback([wake] {
        SDL_Event event{};
        event.type = wake;
        SDL_PushEvent(&event);
    });
    auto& render = e->rendering();
    auto& actions = e->actions();
    auto& nav = e->navigation();
    auto& graphics = e->overlays();
    std::string status = "Tap chart to inspect";
    auto ready = e->events().subscribe<ChartReady>([&](auto& event) { status = event.chartId; });
    auto changed = e->events().subscribe<ViewChanged>([&](auto&) {
        auto title = std::format("Harbor | simulated navigation | {:.1f} m/px", render.metersPerPixel());
        SDL_SetWindowTitle(window.get(), title.c_str());
    });
#ifdef CHART_API_CHART_QUERIES
    auto selected =
        e->events().subscribe<FeaturePicked>([&](auto& hit) { status = hit.id.type + " " + hit.id.sourceId; });
#endif
#ifdef CHART_API_WITH_UWD
    render.attach(vulkan::windowTarget(window.get(), {&toolbar, Toolbar::prepare, Toolbar::draw, Toolbar::release}))
        .value();
    render.setViewport({0, bar, width, height - bar}).value();
#else
    render.attach(sdl::windowTarget(window.get())).value();
    render.setViewport({0, 0, width, height - 4}).value();
    auto buttons = graphics.createGroup("Chart controls").value();
    for (unsigned i = 0; i < labels.size(); i++) {
        double left = i * step + 3;
        double right = left + step - 6;
        graphics
            .add(buttons, {.geometry = OverlayScreenPath{{{left, 5}, {right, 5}, {right, 51}, {left, 51}}, true, 6},
                           .style = {0xff785d36, 0xff49311b, 1},
                           .policy = {.pickable = false, .zOrder = 100}})
            .value();
        graphics
            .add(buttons, {.geometry = OverlayAnnotation{{(left + right) / 2, 28}, labels[i]},
                           .style = {0xffffffff, 0, 1, 16},
                           .policy = {.pickable = false, .zOrder = 101}})
            .value();
    }
#endif
    e->start().value();
    auto group = graphics.createGroup("Simulated traffic").value();
    auto ship =
        graphics.add(group, {.geometry = OverlaySymbol{{-74.05, 40.694}, 75}, .style = {0xff14222b, 0xff3396f3, 2, 19}})
            .value();
    auto readout = graphics.add(group, {.geometry = OverlayAnnotation{{16, 80}, status, true}}).value();
    auto press = [&](int x, int y) {
        if (y < bar) {
            switch (x / step) {
            case 0:
                actions.zoomIn();
                break;
            case 1:
                actions.zoomOut();
                break;
            case 2:
                nav.setOrientation(Orientation::northUp).value();
                break;
            case 3:
                nav.setOrientation(Orientation::headingUp).value();
                break;
            case 4:
                e->layers().toggle(Layer::soundings).value();
                break;
            case 5:
                e->layers().toggle(Layer::lights).value();
                break;
            case 6:
                nav.setFollowMode(nav.snapshot().follow == FollowMode::boat ? FollowMode::free : FollowMode::boat)
                    .value();
                break;
            }
            return;
        }
        Pixel point{double(x), double(y)};
        auto p = render.screenToGeo(point);
        status = std::format("{:.5f}, {:.5f}", p.latitude, p.longitude);
#ifdef CHART_API_CHART_QUERIES
        auto result = e->queries().pick(point);
        if (!result)
            status = result.error().message;
#endif
    };
    auto tick = Clock::now();
    unsigned seconds{};
    const auto limit = std::getenv("CHART_API_DEMO_FRAMES");
    while (!limit || render.statistics().presented < std::stoul(limit)) {
        if (Clock::now() >= tick) {
            auto delta = std::fmod(seconds++ * .00004, .012);
            nav.update({.position = GeoPosition{40.6892 + delta, -74.0445},
                        .speedOverGroundKnots = 6.7,
                        .courseOverGroundTrue = 15,
                        .headingTrue = 15,
                        .fix = FixQuality::standard})
                .value();
            graphics.move(ship, {40.694, -74.05 + delta}, 75).value();
            tick = Clock::now() + 1s;
        }
        e->processEvents();
        std::string message =
            std::format("SIM   |   6.7 kn   |   {:.1f} m/px   |   {}", render.metersPerPixel(), status);
        static std::string previous;
        if (previous != message) {
            previous = message;
            graphics
                .update(readout, {.geometry = OverlayAnnotation{{12, 76}, message, true},
                                  .style = {0xffffffff, 0xff49311b, 1, 15},
                                  .policy = {.pickable = false, .zOrder = 99}})
                .value();
        }
        auto updated = render.update();
        if (!updated)
            throw std::runtime_error(updated.error().message);
        if (render.needsFrame())
            render.renderFrame().value();
#ifdef CHART_API_WITH_UWD
        if (toolbar.error)
            std::rethrow_exception(toolbar.error);
#endif
        auto next = std::min(tick, render.nextDeadline().value_or(tick));
        auto ms = std::chrono::ceil<std::chrono::milliseconds>(next - Clock::now()).count();
        SDL_Event event;
        if (!SDL_WaitEventTimeout(&event, int(std::clamp<long long>(ms, 0, 1000))))
            continue;
        do {
            if (event.type == SDL_QUIT || (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_ESCAPE))
                return 0;
            if (event.type == SDL_WINDOWEVENT)
                render.requestFrame();
            if (event.type == SDL_MOUSEBUTTONDOWN)
                press(event.button.x, event.button.y);
            if (event.type == SDL_MOUSEMOTION && event.motion.state & SDL_BUTTON_LMASK && event.motion.y > bar)
                actions.panByPixels({double(event.motion.xrel), double(event.motion.yrel)});
        } while (SDL_PollEvent(&event));
    }
    return 0;
} catch (const std::exception& ex) {
    std::cerr << ex.what() << '\n';
    return 1;
}
