#pragma once
#include "navigation/state.hpp"
#include <algorithm>

namespace chart::navigation {
enum class Mode { north, course, heading, manual };

struct Orientation {
    Mode mode{};
    double smoothingSeconds{0.35};
    float minimumSpeed{0.5F};
    bool unavailable{};
    bool moving{};

    void cycle() { mode = static_cast<Mode>((static_cast<int>(mode) + 1) % 4); }

    double step(double rotation, const Snapshot& snapshot, Fix fix, double elapsed) {
        moving = unavailable = false;
        if (mode == Mode::manual) return rotation;
        if (mode == Mode::north) return 0;
        const auto& state = snapshot.state;
        auto bearing = state.heading();
        if (mode == Mode::course) {
            bearing = state.courseTrue;
            if (!state.speedMetresPerSecond || *state.speedMetresPerSecond < minimumSpeed ||
                fix == Fix::lost || fix == Fix::stale) bearing.reset();
        }
        if (!bearing) {
            unavailable = true;
            return rotation;
        }
        const double delta = std::remainder(-*bearing - rotation, 360.);
        moving = smoothingSeconds > 0 && std::abs(delta) > 0.1;
        const double alpha = moving ? -std::expm1(-std::clamp(elapsed, 0., 0.1) / smoothingSeconds) : 1.;
        return std::remainder(rotation + delta * alpha, 360.);
    }
};
}
