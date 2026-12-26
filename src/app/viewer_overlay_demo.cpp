/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/viewer.hpp"
#include "scheduler/resource_manager.hpp"
#include "ui/magnification.hpp"
#include "ui/selection_inspector.hpp"
#include "ui/touch_crosshair.hpp"
#include "ui/viewer_interaction.hpp"
#include "facade/viewer_surface.hpp"
#include "util/png_snapshot.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <utility>

namespace chart::app {

namespace {

void runOverlayBenchmark(bbn::chart::Engine& engine, const Options& options, chart::View view) {
    using namespace chart;
    constexpr OverlayId ownshipId = 1, firstTarget = 100, rasterId = 2000;
    constexpr int trackPoints = 100000, targetCount = 1000;
    constexpr unsigned imageSize = 256;
    const OverlayStyle trackStyle{color(88, 42, 138), 0, 2, 14, 0.85};
    const OverlayStyle aisStyle{color(142, 49, 16), color(230, 128, 45), 1, 12};
    const OverlayStyle ownshipStyle{color(7, 63, 135), color(21, 134, 230), 2, 22};
    const OverlayPolicy ownshipPolicy{.zOrder = 3, .priority = 100, .safetyCritical = true};
    const GeoPoint harbor{-122.425, 37.822};
    const std::array rasterCorners{GeoPoint{-122.542, 37.85}, GeoPoint{-122.484, 37.85},
                                   GeoPoint{-122.542, 37.80}, GeoPoint{-122.484, 37.80}};
    const auto raster = [&](int frame) {
        auto image = std::make_shared<OverlayImage>();
        image->width = image->height = imageSize;
        image->rgba.resize(imageSize * imageSize * 4);
        for (unsigned y = 0; y < imageSize; ++y) {
            for (unsigned x = 0; x < imageSize; ++x) {
                const auto index = 4 * (y * imageSize + x);
                image->rgba[index] = (x + frame) % imageSize;
                image->rgba[index + 1] = 95;
                image->rgba[index + 2] = y;
                image->rgba[index + 3] = 108;
            }
        }
        return DynamicOverlay{rasterId, OverlayRaster{std::move(image), rasterCorners}, {}, {.zOrder = -1}};
    };
    const auto target = [&](int index, int motion) {
        const GeoPoint position{-122.54 + 0.006 * (index % 40) + motion * 0.000001,
                                37.765 + 0.0035 * (index / 40)};
        return DynamicOverlay{firstTarget + static_cast<OverlayId>(index),
                              OverlaySymbol{position, static_cast<double>((index * 71 + motion) % 360)},
                              aisStyle, {.zOrder = 1}};
    };
    OverlayBatch setup;
    setup.upsert.reserve(targetCount + 16);
    setup.upsert.push_back({ownshipId, OverlaySymbol{harbor, 85}, ownshipStyle, ownshipPolicy});
    OverlayPolyline track;
    track.points.reserve(trackPoints);
    for (int i = 0; i < trackPoints; ++i) {
        track.points.push_back({-122.56 + 0.25 * i / trackPoints,
                                37.75 + 0.017 * std::sin(i * 0.003)});
    }
    setup.upsert.push_back({2, std::move(track), trackStyle, {}});
    for (int i = 0; i < 8; ++i) {
        const auto latitude = 37.79 + i * 0.006;
        setup.upsert.push_back({10 + static_cast<OverlayId>(i),
                                OverlayPolyline{{{-122.54, latitude}, {-122.48, latitude + 0.014},
                                                 {-122.41, latitude + 0.008}, {-122.35, latitude + 0.014}}},
                                trackStyle, {}});
    }
    setup.upsert.push_back({18, OverlayCircle{harbor, 1852}, trackStyle, {}});
    setup.upsert.push_back({19, OverlayPoint{harbor}, trackStyle, {}});
    setup.upsert.push_back({20, OverlayText{harbor, "SIMULATED TRAFFIC", {8, -13}}, trackStyle, {}});
    for (int i = 0; i < targetCount; ++i) setup.upsert.push_back(target(i, 0));
    setup.upsert.push_back(raster(0));
    engine.overlays().apply(std::move(setup)).value();

    const auto present = [&](View camera) {
        for (;;) {
            SDL_Event event{};
            while (SDL_PollEvent(&event)) {
                if (event.type == SDL_QUIT || (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_ESCAPE)) return false;
            }
            engine.actions().restore(camera,engine.actions().viewport());
            engine.processEvents();
            if (engine.rendering().renderFrame().value()) return true;
            SDL_Delay(10);
        }
    };
    const auto frames = options.frames ? options.frames : 60;
    constexpr std::array phases{"ownship", "one_ais_target", "raster", "pan"};
    std::cout << "Overlay benchmark targets=" << targetCount << " track_points=" << trackPoints
              << " raster_edge=" << imageSize << " frames_per_phase=" << frames << '\n';
    for (std::size_t phase = 0; phase < phases.size(); ++phase) {
        // Populate both fence-owned buffers before deriving per-phase deltas.
        for (int warm = 0; warm < 3; ++warm) if (!present(view)) return;
        const auto before = engine.rendering().statistics().activity;
        const auto started = std::chrono::steady_clock::now();
        std::size_t limited{};
        auto camera = view;
        for (int frame = 1; frame <= frames; ++frame) {
            if (phase == 0) {
                const auto position = geodesicDirect(harbor, 85, 2.0 * frame);
                engine.overlays().apply({{{ownshipId, OverlaySymbol{position, 85 + frame * 0.125},
                                             ownshipStyle, ownshipPolicy}}, {}}).value();
            } else if (phase == 1) {
                engine.overlays().apply({{target(540, frame)}, {}}).value();
            } else if (phase == 2) {
                engine.overlays().apply({{raster(frame)}, {}}).value();
            } else {
                camera.center.x = view.center.x + frame * view.metersPerPixel * 0.04;
            }
            if (!present(camera)) return;
            limited = std::max(limited, engine.rendering().statistics().limitedOverlays);
        }
        const auto end = engine.rendering().statistics().activity;
        const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        std::cout << "Overlay phase=" << phases[phase] << " frame_ms=" << elapsed / frames
                  << " apply_ms=" << (end.overlayUpdateMilliseconds - before.overlayUpdateMilliseconds) / frames
                  << " project_ms=" << (end.overlayProjectionMilliseconds - before.overlayProjectionMilliseconds) / frames
                  << " meshes_rebuilt=" << end.overlayRebuiltMeshes - before.overlayRebuiltMeshes
                  << " vertices_rebuilt=" << end.overlayRebuiltVertices - before.overlayRebuiltVertices
                  << " vertex_bytes_uploaded=" << end.overlayVertexUploadBytes - before.overlayVertexUploadBytes
                  << " image_bytes_uploaded=" << end.overlayImageUploadBytes - before.overlayImageUploadBytes
                  << " draws_per_frame=" << static_cast<double>(end.overlayDrawCalls - before.overlayDrawCalls) / frames
                  << " chart_uploads=" << end.chartUploads - before.chartUploads
                  << " relief_uploads=" << end.reliefUploads - before.reliefUploads
                  << " resource_limited=" << limited << '\n';
    }
    const auto memory = options.rendering.resources->snapshot();
    std::cout << "Overlay benchmark peak_managed_cpu_bytes=" << memory.peakCpuBytes
              << " peak_managed_gpu_bytes=" << memory.peakGpuBytes << '\n';
    if (!options.snapshot.empty()) {
        engine.actions().restore(view,engine.actions().viewport());
        engine.rendering().snapshot(options.snapshot).value();
    }
}

} // namespace

void showOverlayDemo(const Options& options) {
    using namespace chart;
    const Sdl sdl;
    using Window = std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)>;
    Window window(SDL_CreateWindow("BBN Chartplotter | Simulated overlay demo",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, options.width, options.height,
        SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI), SDL_DestroyWindow);
    if (!window) throw std::runtime_error(SDL_GetError());
    setWindowScale(window.get(), fitMagnification({options.magnify.value_or(1)}, options.uiScale.value_or(1),
                                                  {double(options.width), double(options.height)}).window);
    SelectionInspector inspector(options.pickTolerance, options.rendering.resources);
    TouchCrosshair crosshair(options.touchCrosshair);
    const NoaaArea bay{-122.61, 37.72, -122.25, 37.89};
    Interaction interaction(window.get(), initialBounds(options.view.value_or(bay)), options.view.has_value(),
                            !options.snapshot.empty(), {}, options.rotation.value_or(0), options.tilt.value_or(0),
                            options.reliefEnabled, options.reliefStyle);

    auto& engine=interaction.engine();
    auto& renderer=attachViewerSurface(engine,window.get(),options.rendering);
    if (options.overlayBenchmark) {
        runOverlayBenchmark(engine, options, interaction.view());
        return;
    }

    const GeoPoint harbor{-122.425, 37.822};
    const std::array waypoints{GeoPoint{-122.526, 37.816}, harbor, GeoPoint{-122.355, 37.843}};
    const OverlayStyle route{color(90, 37, 153), color(90, 37, 153), 2, 9, 0.92};
    const OverlayStyle ring{color(0, 94, 110), 0, 1.25, 12, 0.75};
    OverlayBatch setup;
    setup.upsert = {
        {1, OverlayPolyline{{waypoints.begin(), waypoints.end()}}, route, {}},
        {2, OverlaySymbol{waypoints[0], 0, OverlayGlyph::diamond}, route, {}},
        {3, OverlaySymbol{waypoints[1], 0, OverlayGlyph::diamond}, route, {}},
        {4, OverlaySymbol{waypoints[2], 0, OverlayGlyph::diamond}, route, {}},
        {5, OverlayText{waypoints[0], "WP 1", {8, -13}}, route, {}},
        {6, OverlayText{waypoints[2], "WP 3", {8, -13}}, route, {}},
        {7, OverlayAnnotation{{90, 24}, "SIMULATED TRAFFIC"}, {color(35, 49, 57)},
             {.pickable = false, .zOrder = 4, .collision = OverlayCollision::reserve}}
    };
    engine.overlays().apply(std::move(setup)).value();

    const auto started = std::chrono::steady_clock::now();
    const bool batchMode = options.frames != 0 || !options.snapshot.empty();
    const int targetFrames = std::max(1, options.frames);
    int presented = 0;
    while (true) {
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            toLogicalPixels(event, windowScale(window.get()));
            crosshair.setViewport(windowSize(window.get()));
            if (crosshair.handle(event, renderer, inspector)) {
                interaction.cancelGesture();
                continue;
            }
            const auto action = interaction.handle(event);
            if (action == Interaction::Action::navigate || action == Interaction::Action::resize) {
                crosshair.invalidate(renderer, inspector, true);
            }
            if (action == Interaction::Action::quit) return;
            if (action == Interaction::Action::resize) renderer.resize();
            if (action == Interaction::Action::clearPick) inspector.clear(renderer);
            if (!crosshair.enabled()) {
                if (action == Interaction::Action::pick) inspector.select(renderer, interaction.pickPosition());
                if (action == Interaction::Action::nextPick) inspector.next(renderer);
            }
        }
        if (SDL_GetWindowFlags(window.get()) & SDL_WINDOW_MINIMIZED) {
            SDL_Delay(32);
            continue;
        }
        const double elapsed = batchMode ? presented * 0.5 :
            std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        const double heading = std::fmod(85 + 12 * elapsed, 360);
        const auto ownship = geodesicDirect(harbor, heading, 1300);
        const auto targetA = geodesicDirect(harbor, std::fmod(190 + 9 * elapsed, 360), 3000);
        const auto targetB = geodesicDirect(harbor, std::fmod(310 - 6 * elapsed, 360), 4250);
        const OverlayStyle ownshipStyle{color(7, 63, 135), color(21, 134, 230), 2, 22};
        const OverlayStyle traffic{color(142, 49, 16), color(230, 128, 45), 2, 16};
        const OverlayPolicy ownshipPolicy{.zOrder = 3, .priority = 100, .safetyCritical = true};
        const OverlayPolicy targetPolicy{.zOrder = 2, .priority = 30, .collision = OverlayCollision::avoid};
        const OverlayPolicy targetLabelPolicy{.zOrder = 2, .priority = 20, .collision = OverlayCollision::avoid};
        OverlayBatch movement;
        movement.upsert = {
            {10, OverlayCircle{ownship, 1852}, ring, {.pickable = false}},
            {11, OverlayCircle{ownship, 3704}, ring, {.pickable = false}},
            {12, OverlayPolyline{{ownship, geodesicDirect(ownship, heading, 900)}}, ownshipStyle, ownshipPolicy},
            {13, OverlaySymbol{ownship, heading}, ownshipStyle, ownshipPolicy},
            {14, OverlaySymbol{targetA, 280 + 9 * elapsed}, traffic, targetPolicy},
            {15, OverlaySymbol{targetB, 220 - 6 * elapsed}, traffic, targetPolicy},
            {16, OverlayText{targetA, "AIS 1", {14, -21}}, traffic, targetLabelPolicy},
            {17, OverlayText{targetB, "AIS 2", {14, -21}}, traffic, targetLabelPolicy}
        };
        engine.overlays().apply(std::move(movement)).value();
        crosshair.setViewport(windowSize(window.get()));
        crosshair.invalidate(renderer, inspector, false);
        crosshair.draw(renderer, inspector);
        const bool capture = batchMode && presented + 1 == targetFrames && !options.snapshot.empty();
        if (capture) renderer.requestSnapshot();
        interaction.engine().processEvents();
        auto frameResult = interaction.engine().rendering().renderFrame();
        if (!frameResult) throw std::runtime_error(frameResult.error().message);
        const bool drawn = frameResult.value();
        if (drawn) crosshair.presented(renderer, inspector);
        if (drawn && batchMode && ++presented == targetFrames) {
            if (capture) {
                const auto snapshot = renderer.takeSnapshot();
                if (!snapshot) throw std::runtime_error("Vulkan did not return the overlay snapshot");
                writePngSnapshot(options.snapshot, *snapshot);
            }
            std::cout << "Presented " << presented << " overlay demo frame(s)\n";
            return;
        }
        if (!batchMode) SDL_Delay(32);
    }
}

} // namespace chart::app
