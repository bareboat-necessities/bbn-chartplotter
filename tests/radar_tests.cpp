#include "../examples/radar-sample/sweep.hpp"
#include "facade/radar_state.hpp"
#include <chart_api/chart/coordinates.hpp>
#include <thread>
#include <limits>
#include <iostream>
using namespace sample;
#define CHECK(x)                                                                                                   \
    do {                                                                                                           \
        if (!(x)) throw std::runtime_error(#x);                                                                    \
    } while (false)
int main() {
    auto e = Engine::create().value();
    CHECK(e->start() && e->capabilities().radar);
    auto &r = e->radar();
    auto now = std::chrono::steady_clock::now();
    auto a = scanner("A", 1);
    auto b = scanner("B", 1, true);
    CHECK(r.configure(a));
    CHECK(r.configure(b));
    CHECK(!r.configure(scanner("C", 1)));
    auto bad = scanner("A", 2);
    bad.maxSamples = 4096;
    bad.slots = 8192;
    CHECK(!r.configure(bad));
    bad.slots = UINT32_MAX;
    CHECK(!r.configure(bad));
    CHECK(!r.style("A", {true, std::numeric_limits<float>::quiet_NaN()}));
    CHECK(!r.status("A").attached);
    RadarBatch batch{"A", 1, {}};
    for (auto i : {0u, 512u, 1024u, 1536u}) batch.spokes.push_back(spoke(a, i, i + 1, now));
    CHECK(r.submit(batch));
    batch.spokes[0].samples.back() = 0;
    CHECK(r.submit(batch) && r.status("A").dropped == 4);
    auto take = [&](RadarTime t) { return detail::RadarAccess::take(r, t); };
    auto picture = take(now);
    CHECK(picture.size() == 1 && picture[0].rows.front()->samples.back() == 2);
    e->processEvents();
    unsigned changes{}, redraws{};
    auto listener = e->events().subscribe<RadarChanged>([&](const auto &) { ++changes; });
    auto redraw = e->events().subscribe<RedrawRequested>([&](const auto &) { ++redraws; });
    auto report = [&](std::optional<bool> limited) {
        picture[0].limited = limited;
        detail::RadarAccess::report(r, picture);
        e->processEvents();
    };
    report(true);
    CHECK(r.status("A").limited && changes == 1);
    report(true);
    report(std::nullopt); // Skipped before preparation.
    CHECK(r.status("A").limited && changes == 1);
    report(false);
    CHECK(!r.status("A").limited && changes == 2 && !redraws);
    for (unsigned i = 0; i < 4; ++i) {
        auto &row = *picture[0].rows[512 * i];
        auto end = geodesicDirect({}, *row.bearing * 360. / 2048, row.rangeMeters);
        // WGS84 1 km endpoints at the equator (independent reference).
        constexpr GeoPoint reference[]{
            {0, .00904369477}, {.00898315284, 0}, {0, -.00904369477}, {-.00898315284, 0}};
        CHECK(geodesicInverse(end, reference[i]).distanceMetres < .001);
    }
    auto east = geodesicDirect({.0000898315284, 0}, 90, 1000);
    CHECK(std::abs(east.longitude - .00907298437) < 1e-9);
    // Same buoy at (0,0) seen from two poses after turning through 90 degrees.
    auto n = spoke(a, 0, 2001, now, {-.00904369477, 0});
    auto w = spoke(a, 512, 2002, now, {0, -.00898315284});
    n.angle = w.angle = 0;
    CHECK(r.submit({"A", 1, {n, w}}));
    auto turned = take(now)[0];
    for (unsigned slot : {0u, 512u}) {
        auto &obs = *turned.rows[slot];
        auto end =
            geodesicDirect({obs.antenna->longitude, obs.antenna->latitude}, *obs.bearing * 360. / 2048, 1000);
        CHECK(geodesicInverse(end, {}).distanceMetres < .001);
    }
    RadarBatch sparse{"B", 1, {}};
    for (unsigned i : {8184u, 8188u, 0u, 4u, 800u})
        sparse.spokes.push_back(spoke(b, i, sparse.spokes.size() + 1, now));
    CHECK(r.submit(sparse) && r.status("B").gaps == 1);
    CHECK(r.style("B", {false}) && take(now).size() == 1);
    CHECK(r.style("B", {}));
    auto newer = spoke(a, 8, 2100, now);
    for (int test = 0; test < 8; ++test) {
        auto bad = newer;
        switch (test) {
        case 0:
            bad.antenna.reset();
            break;
        case 1:
            bad.bearing.reset();
            break;
        case 2:
            bad.antenna->longitude = 181;
            break;
        case 3:
            bad.samples.resize(1);
            break;
        case 4:
            bad.samples[0] = 3;
            break;
        case 5:
            bad.bearing = a.slots;
            break;
        case 6:
            bad.deadline = now;
            break;
        case 7:
            bad.sequence = 0;
            break;
        }
        CHECK(!r.submit({"A", 1, {newer, bad}}) && r.status("A").rows == 4);
    }
    CHECK(r.status("A").rejected == 8);
    for (unsigned i = 2; i <= 100; ++i) {
        a.generation = i;
        CHECK(r.configure(a));
        auto row = spoke(a, 1, 1, now, {}, i % 2 ? 2000 : 500);
        CHECK(r.submit({"A", i, {row}}));
        CHECK(!r.submit({"A", i - 1, {row}}));
        CHECK(r.status("A").retainedBytes == 1024 && r.status("B").rows == 5);
    }
    picture[0].bytes = 8;
    picture[0].uploads = 1;
    report(true); // A late report must not affect the replacement generation.
    CHECK(!r.status("A").limited && !r.status("A").uploadedRows && !r.status("A").uploadedBytes);
    r.invalidate("A", 100, "Heading lost");
    r.clear("A", 100);
    CHECK(!r.submit({"A", 100, {newer}}) && r.status("A").reason == "Heading lost");
    CHECK(take(now + 4s).empty() && r.status("B").expired == 5);
    CHECK(!r.submit(sparse) || !r.status("B").rows);
    r.release("A");
    CHECK(!r.configure(a));

    // A producer outrunning presentation may replace pending rows, but
    // cannot exceed the slot budget or restore an older observation.
    a.generation = 101;
    CHECK(r.configure(a));
    RadarBatch burst{"A", 101, {}};
    for (unsigned i = 0; i < Radar::maxBatch; ++i)
        burst.spokes.push_back(spoke(a, 32, i + 1, now));
    burst.spokes.back().unixMillis = 500;
    CHECK(r.submit(burst));
    CHECK(r.status("A").retainedBytes == a.maxSamples && r.status("A").dropped == Radar::maxBatch - 1);
    auto delayed = burst.spokes.back();
    delayed.unixMillis = 499;
    ++delayed.sequence;
    CHECK(r.submit({"A", 101, {delayed}}));
    CHECK(r.status("A").dropped == Radar::maxBatch);
    burst.spokes.push_back(delayed);
    CHECK(!r.submit(burst));
    CHECK(take(now).front().rows.at(32)->unixMillis == 500);
    r.clear("A", 101);
    r.clear("A", 101);
    std::jthread late([&] {
        for (int i = 0; i < 100; ++i) CHECK(!r.submit(batch));
    });
    e->shutdown();
    CHECK(!r.configure(scanner("A", 102)) && !r.submit(batch));
    std::cout << "Radar contract passed\n";
}
