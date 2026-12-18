#include "navigation/orientation.hpp"
#include <stdexcept>
int main() {
    using namespace chart::navigation;
    auto check = [](bool ok) { if (!ok) throw std::runtime_error("orientation"); };
    Snapshot s;
    Orientation o;
    check(o.step(40, s, Fix::absent, 1) == 0);
    o.cycle();
    s.state.courseTrue = 1;
    s.state.speedMetresPerSecond = 0;
    check(o.step(1, s, Fix::recent, 1) == 1 && o.unavailable);
    s.state.speedMetresPerSecond = 2;
    const auto rotation = o.step(1, s, Fix::recent, 0.05);
    check(rotation > 0 && rotation < 1);
    check(o.step(1, s, Fix::stale, 1) == 1 && o.unavailable);
    o.cycle();
    s.state.headingMagnetic = 10;
    check(o.step(1, s, Fix::recent, 1) == 1 && o.unavailable);
    s.state.variationEast = -3;
    o.smoothingSeconds = 0;
    check(o.step(1, s, Fix::recent, 1) == -7);
    o.cycle();
    check(o.step(67, s, Fix::recent, 1) == 67);
}
