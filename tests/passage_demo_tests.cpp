/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/passage_demo.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace chart;
using app::DemoPassage, app::DemoTrack;
using Seconds = DemoTrack::Seconds;

void expect(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

double metres(GeoPoint a, GeoPoint b) { return geodesicInverse(a, b).distanceMetres; }

double turned(double from, double to) { return std::abs(std::remainder(to - from, 360)); }

bool inArea(GeoPoint point) {
    const auto [west, south, east, north] = DemoPassage::area;
    return point.longitude > west && point.longitude < east && point.latitude > south && point.latitude < north;
}

// A vessel points the way it goes, at its own speed, and turns like a ship.
void testMotion(const std::string& name, const DemoTrack& track) {
    const Seconds step{5};
    for (Seconds time{}; time + step < track.duration(); time += step) {
        const auto now = track.at(time), next = track.at(time + step);
        const auto run = geodesicInverse(now.position, next.position);
        if (run.distanceMetres > 1000) continue; // It starts over.
        const auto speed = run.distanceMetres / step.count();
        expect(std::abs(speed - now.metresPerSecond) < .1 * now.metresPerSecond + .1, name + " covers another distance");
        expect(speed < track.knots() * 1852 / 3600 * 1.01, name + " goes too fast");
        expect(turned(now.course, run.initialBearingDegrees) < 12, name + " slides sideways");
        expect(turned(now.course, next.course) < 25, name + " turns on the spot");
        expect(now.next < track.points().size(), name + " has no next point");
    }
}

void testWake(const DemoTrack& track) {
    for (const Seconds time : {Seconds{0}, Seconds{100}, Seconds{4000}}) {
        const auto wake = track.wake(time, 2000);
        expect(wake.back() == track.at(time).position, "The wake must end at the boat");
        double length{};
        for (std::size_t i = 1; i < wake.size(); ++i) length += metres(wake[i - 1], wake[i]);
        expect(length < 2001, "The wake is too long");
    }
    expect(track.wake(Seconds{4000}, 2000).size() > 20, "The wake is missing");
}

void testTraffic(const DemoPassage& passage) {
    int seen{};
    for (Seconds time{}; time < passage.boat.duration(); time += Seconds{20}) {
        std::vector<GeoPoint> vessels{passage.boat.at(time).position};
        for (const auto& [name, track] : passage.traffic) vessels.push_back(track.at(time).position);
        std::erase_if(vessels, [](GeoPoint vessel) { return !inArea(vessel); });
        expect(vessels.size() >= 3, "The chart is empty");
        seen = std::max(seen, int(vessels.size()));
        for (std::size_t i = 0; i < vessels.size(); ++i)
            for (std::size_t j = 0; j < i; ++j)
                expect(metres(vessels[i], vessels[j]) > 700, "Two vessels nearly collide");
    }
    expect(seen >= 5, "There is hardly any traffic");
}

void testFeed() {
    app::PassageDemo demo(true);
    const auto first = demo.feed()->get();
    expect(first.state.position && first.state.valid == true, "The boat has no position");
    expect(inArea({first.state.position->longitude, first.state.position->latitude}), "The boat is off the chart");
    demo.advance();
    expect(demo.feed()->get().generation == first.generation, "A still scene must not move");
    expect(demo.feed()->get().fix(first.received + std::chrono::hours{1}) == navigation::Fix::recent,
           "A slow picture must not lose the position");
}

} // namespace

int main() {
    try {
        const DemoPassage passage;
        testMotion("The boat", passage.boat);
        for (const auto& [name, track] : passage.traffic) testMotion(std::string(name), track);
        testWake(passage.boat);
        testTraffic(passage);
        testFeed();
        std::cout << "Passage demo tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
