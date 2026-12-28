#include <chart_api/chart/chartplotter.hpp>
#include <iostream>
using namespace chart_api::chart;
int main() {
    auto e = Engine::create().value();
    e->start().value();
    auto& nav = e->navigation();
    nav.setVessel({.lengthMeters = 10, .beamMeters = 3, .antennaForwardMeters = 1, .draftMeters = 1.2}).value();
    nav.setOrientation(Orientation::headingUp).value();
    nav.setFollowMode(FollowMode::boat).value();
    nav.update({.position = GeoPosition{40.6892, -74.0445},
                .speedOverGroundKnots = 6.7,
                .courseOverGroundTrue = 125.3,
                .headingTrue = 128,
                .fix = FixQuality::differential,
                .timestamp = std::chrono::system_clock::now()})
        .value();
    e->rendering().update().value();
    auto p = nav.snapshot().lastKnown.value();
    std::cout << p.latitude << ", " << p.longitude << '\n';
}
