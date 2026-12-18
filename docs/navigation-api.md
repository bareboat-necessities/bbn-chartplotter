# Publishing navigation snapshots

Include `navigation/state.hpp` with src on your C++20 include path. See [the synthetic publisher](../tests/navigation_state_tests.cpp). NavigationState owns one vessel. Use set for full replacements, update for short edits and clear to start a new stream. Reset individual optionals to invalidate them. Set valid to false while retaining the last position to indicate loss. A supplied coordinate pair is treated as valid unless explicitly invalidated.

Use WGS84 decimal degrees, bearings clockwise in [0,360), variation positive east, SI dimensions and antenna displacement from vessel center. UTC is optional Unix milliseconds. Pass ageAtReceipt for delayed fixes. Local expiry uses steady time, ten seconds by default. Older UTC samples fail atomically. Repeating the same UTC does not refresh an existing fix. Use set for fresh identical untimed fixes. For rendering, keep the previous snapshot when tryRead returns false. Update callbacks run under the writer lock and must never call back into the service.

Pass a pointer to your NavigationState as the third argument to chart::app::show. Keep it alive until show returns. The viewer tries to acquire the latest sample at least once per event loop while visible. Without a publisher it uses the normal SDL idle wait.
