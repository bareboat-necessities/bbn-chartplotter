#include <atomic>
#include <chart_api/chart/chartplotter.hpp>
#include <cassert>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>
using namespace chart_api::chart;
using namespace std::chrono_literals;
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x))                                                                                                      \
            throw std::runtime_error(#x);                                                                              \
    } while (false)
int main(int argc, char**) {
    auto engine = Engine::create().value();
    CHECK(engine->start());
    auto& nav = engine->navigation();
    auto& render = engine->rendering();
    int restored{}, lost{};
    auto a = engine->events().subscribe<FixRestored>([&](auto&) { ++restored; });
    auto b = engine->events().subscribe<FixLost>([&](auto&) { ++lost; });
    NavigationState sample{.position = GeoPosition{40, -74},
                           .speedOverGroundKnots = 6,
                           .courseOverGroundTrue = 120,
                           .headingMagnetic = 114,
                           .magneticVariation = 2,
                           .fix = FixQuality::differential,
                           .timestamp = std::chrono::system_clock::now()};
    CHECK(nav.update(sample));
    const auto started = std::chrono::steady_clock::now();
    const auto initialAge = nav.snapshot().age;
    std::this_thread::sleep_for(60ms);
    CHECK(nav.update(sample));
    const auto elapsedAge = nav.snapshot().age - initialAge;
    CHECK(elapsedAge >= 60ms && elapsedAge <= std::chrono::steady_clock::now() - started + 20ms);
    CHECK(nav.setOrientation(Orientation::headingUp));
    CHECK(nav.setSmoothing(0s));
    CHECK(nav.setFollowMode(FollowMode::boat));
    CHECK(nav.setVessel({10., 3., 1., -1., 1., 15.}));
    auto vessel = nav.snapshot().vessel;
    CHECK(!vessel.antennaElevationMeters);
    vessel.antennaElevationMeters = 3.4;
    CHECK(nav.setVessel(vessel));
    CHECK(nav.snapshot().vessel.antennaElevationMeters == 3.4);
    CHECK(nav.snapshot().state.position == sample.position);
    vessel.antennaElevationMeters = std::numeric_limits<double>::infinity();
    CHECK(!nav.setVessel(vessel));
    CHECK(nav.snapshot().vessel.antennaElevationMeters == 3.4);
    CHECK(nav.setRangeRings({150, 300}));
    CHECK(render.update());
    engine->processEvents();
    CHECK(restored == 1);
    CHECK(std::abs(engine->actions().view().rotation + 116) < 1e-4);
    CHECK(std::abs(render.screenToGeo({640, 400}).latitude - 40) < 1e-6);
    auto bad = sample;
    bad.position->latitude = 91;
    CHECK(!nav.update(bad));
    bad = sample;
    bad.timestamp -= 30s;
    CHECK(!nav.update(bad));
    CHECK(nav.clearFix());
    CHECK(render.update());
    engine->processEvents();
    CHECK(lost == 1 && nav.snapshot().lastKnown);
    CHECK(nav.update(bad));
    CHECK(nav.snapshot().stale && !nav.centerOnBoat());
    nav.clearFix().value();
    auto& graphics = engine->overlays();
    auto group = graphics.createGroup("AIS").value();
    auto id = graphics.add(group, {.geometry = OverlaySymbol{{-74, 40}, 0}}).value();
    CHECK(!graphics.setOpacity(group, -1));
    CHECK(graphics.setOpacity(group, .5));
    CHECK(graphics.setOrder(group, 5));
    std::jthread worker([&] {
        for (int i = 0; i < 200; i++) {
            NavigationState state = sample;
            state.timestamp = {};
            CHECK(nav.update(state));
            CHECK(graphics.move(id, {40, -74}, i));
        }
    });
    for (int i = 0; i < 200; i++) {
        CHECK(render.update());
        engine->processEvents();
    }
    worker.join();
    CHECK(std::get<OverlaySymbol>(graphics.snapshot(id).value().geometry).bearingDegrees == 199);
    MovingTargets invalid;
    invalid.update(id, {42, -70}, 1);
    invalid.update(id, {110, -50}, 1);
    CHECK(!graphics.submit(std::move(invalid)));
    CHECK(std::get<OverlaySymbol>(graphics.snapshot(id).value().geometry).bearingDegrees == 199);
    CHECK(graphics.clear(group));
    CHECK(!graphics.snapshot(id));
    auto expires = std::chrono::steady_clock::now() - 1s;
    id = graphics.add(group, {.geometry = OverlayPoint{{-74, 40}}, .expires = expires}).value();
    CHECK(render.update());
    CHECK(!graphics.snapshot(id));
    if (argc > 1) {
        for (unsigned count : {100, 1000, 10000}) {
            std::vector<OverlayId> ids;
            for (unsigned i = 0; i < count; ++i)
                ids.push_back(graphics.add(group, {.geometry = OverlaySymbol{{-74, 40}, 0}}).value());
            CHECK(render.update());
            std::vector<double> micros;
            for (unsigned i = 0; i < 210; i++) {
                MovingTargets changes;
                changes.changes.reserve(count);
                for (unsigned j = 0; j < count; j++)
                    changes.update(ids[j], {40 + j * .00001, -74 + i * .00001}, (i + j) % 360);
                auto begin = std::chrono::steady_clock::now();
                CHECK(graphics.submit(std::move(changes)));
                CHECK(render.update());
                engine->processEvents();
                if (i >= 10)
                    micros.push_back(
                        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count());
            }
            std::ranges::sort(micros);
            std::cout << count << " targets us p50 " << micros[99] << " p95 " << micros[189] << " p99 " << micros[197]
                      << std::endl;
            CHECK(graphics.clear(group));
        }
    }
    CHECK(graphics.removeGroup(group));
    engine->shutdown();
    CHECK(!nav.update(sample));
    CHECK(!graphics.createGroup("closed"));
}
