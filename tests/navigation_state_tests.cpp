#include "navigation/state.hpp"
#include <stdexcept>
#include <thread>

int main() {
    using namespace chart::navigation;
    using namespace std::chrono;
    auto check = [](bool ok) { if (!ok) throw std::runtime_error("navigation state"); };
    NavigationState api;
    DisplayRequests applied, requests;
    Snapshot snapshot;
    bool follow{}, units{true};
    Mode mode{};
    api.setFollowOwnship(true);
    check(api.setOverlayVisible(Overlay::units,false));
    check(!api.setOverlayVisible(Overlay::count,false));
    check(api.setOrientationMode(Mode::heading));
    check(!api.setDisplayTiming(Seconds{NAN},Seconds{0}));
    check(api.setDisplayTiming(Seconds{0.3},Seconds{15}));
    check(api.tryRead(snapshot,&requests));
    check(applied.follow.consume(requests.follow,follow) && follow);
    check(applied.visible[0].consume(requests.visible[0],units) && !units);
    check(applied.orientation.consume(requests.orientation,mode) && mode==Mode::heading);
    follow = false;
    check(!applied.follow.consume(requests.follow,follow) && !follow);
    api.setFollowOwnship(true);
    check(api.tryRead(snapshot,&requests) && applied.follow.consume(requests.follow,follow) && follow);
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
