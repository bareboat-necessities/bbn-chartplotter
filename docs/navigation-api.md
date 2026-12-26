# Publishing navigation snapshots

Include `navigation/state.hpp` with src on your C++20 include path. See [the synthetic publisher](../tests/navigation_state_tests.cpp). NavigationState owns one vessel. Use set for full replacements, update for short edits and clear to start a new stream. Reset individual optionals to invalidate them. Set valid to false while retaining the last position to indicate loss. A supplied coordinate pair is treated as valid unless explicitly invalidated.

Use WGS84 decimal degrees, bearings clockwise in [0,360), variation positive east, SI dimensions and antenna displacement from vessel center. UTC is optional Unix milliseconds. Pass ageAtReceipt for delayed fixes. Local expiry uses steady time, ten seconds by default. Older UTC samples fail atomically. Repeating the same UTC does not refresh an existing fix. Use set for fresh identical untimed fixes. For rendering, keep the previous snapshot when tryRead returns false. Update callbacks run under the writer lock and must never call back into the service.

The [man overboard](user-guide.md#man-overboard) button marks the position of this feed. It also needs heading, or course and speed, to show which way to turn.

Pass a pointer to your NavigationState as the third argument to chart::app::show. Keep it alive until show returns. The viewer tries to acquire the latest sample at least once per event loop while visible. Without a publisher it uses the normal SDL idle wait.

Build the [embedding example](../examples/navigation.cpp) with `cmake --build build --target navigation-example` on a feature database build. Run `build/navigation-example cache/features.sqlite` against a prepared New York Harbor database. The optional `--benchmark` flag repeats each synchronous query 100 times outside the viewer. The first call includes lazy initialization and can still hit the OS page cache. The viewer's two-minute shore timer is independent of this explicit benchmark.

Use display requests on the same NavigationState supplied to the viewer. A newer request for a setting supersedes its previous value. Manual interaction remains effective until the application reissues that particular request. Closing an open Layers menu applies pending changes. Clearing the vessel state leaves display preferences intact.

```cpp
using namespace chart::navigation;
NavigationState feed;
feed.setOrientationMode(Mode::course);
feed.setDisplayTiming(Seconds{0.35}, Seconds{30});
feed.setFollowOwnship(true);
feed.setOverlayVisible(Overlay::accuracy, true);
```

Smoothing accepts zero to 60 seconds. Zero changes orientation immediately. Look-ahead accepts zero to 3600 seconds. Zero centers the boat and turns off look-ahead. Display requests do not refresh position timestamps.
