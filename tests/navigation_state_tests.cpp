#include "navigation/state.hpp"
#include <stdexcept>
#include <thread>

int main() {
    using namespace chart::navigation;
    using namespace std::chrono;
    auto check = [](bool ok) { if (!ok) throw std::runtime_error("navigation state"); };
    NavigationState api;
    Clock::time_point t{};
    check(api.get().fix(t) == Fix::absent);
    State boat{};
    boat.position = Position{40.7, 180, sys_days{2026y/December/18}};
    boat.speedMetresPerSecond = 0;
    boat.headingMagnetic = 358;
    boat.valid = true;
    check(api.set(boat, t));
    check(api.get().state.position->longitude == -180 && !api.get().state.heading());
    check(api.get().fix(t) == Fix::recent && api.get().state.speedMetresPerSecond == 0);
    check(api.update([](State& s) { s.variationEast = 4; }, t + 9s));
    check(api.get().state.heading() == 2 && api.get().fix(t + 10s) == Fix::stale);
    check(api.set(boat, t + 11s) && api.get().fix(t + 11s) == Fix::stale);
    check(api.update([](State& s) { s.valid = false; }));
    check(api.get().fix(t + 11s) == Fix::lost);
    *boat.position->utc += 12s;
    check(api.set(boat, t + 12s) && api.get().fix(t + 12s) == Fix::recent);
    *boat.position->utc -= 1s;
    check(!api.set(boat));
    check(!api.update([](State& s) { s.position->latitude = 91; }));
    check(!api.update([](State& s) { s.courseTrue = NAN; }));
    api.clear();
    check(api.get().fix(t) == Fix::absent);
    std::jthread writer([&] {
        for (int i = 0; i < 10000; ++i)
            check(api.update([&](State& s) { s.courseTrue = s.headingTrue = i % 360; }));
    });
    Snapshot copy;
    for (int i = 0; i < 10000; ++i)
        if (api.tryRead(copy)) check(copy.state.headingTrue == copy.state.courseTrue);
}
