# Supply a vessel position to BBN

The standalone viewer has no live GPS input. An embedding application reads its own position source and submits fixes through the [Chart Engine SDK](facade/getting-started.md). Link `CHART_API::ChartEngine` and include `<chart_api/chart/chartplotter.hpp>`. The engine tracks one own vessel.

## Try a synthetic fix

From a full source checkout with the [build dependencies](development.md), run the [navigation-feed example](../examples/navigation-feed/main.cpp). It prints the last known position without opening a window or downloading charts.

```sh
cmake -S . -B build -DCHART_API_BUILD_EXAMPLES=ON
cmake --build build --target navigation-feed
./build/examples/navigation-feed/navigation-feed
```

For a running engine, set the vessel dimensions once and submit a complete `NavigationState` for each update. The sample below uses a synthetic position and the current UTC time.

```cpp
#include <chart_api/chart/chartplotter.hpp>
#include <chrono>

void publishExample(chart_api::chart::Engine& engine) {
    using namespace chart_api::chart;
    auto& nav = engine.navigation();
    nav.setVessel({.lengthMeters = 10, .beamMeters = 3,
                   .antennaForwardMeters = 1, .draftMeters = 1.2}).value();
    nav.update({.position = GeoPosition{40.6892, -74.0445},
                .speedOverGroundKnots = 6.7,
                .courseOverGroundTrue = 125.3,
                .headingTrue = 128,
                .fix = FixQuality::differential,
                .timestamp = std::chrono::system_clock::now()}).value();
}
```

`GeoPosition` takes **latitude, longitude** in degrees. The CLI uses longitude first. Set the fix quality explicitly. Its default is `absent`. For delayed data, pass the original UTC timestamp and the known `sourceAge` as a duration. Repeating a timestamp does not renew the fix. Handle a rejected update before using the snapshot.

## Loss of position and guidance

Report loss with `FixQuality::lost`. Use `clearFix()` to reset the feed when changing sources. Check `snapshot().state.fix`, the position and `stale` before using a fix. The default timeout is ten seconds. The retained `lastKnown` position is historical.

The owner thread advances the view with `rendering().update()` and delivers events with `processEvents()`. See [orientation, following and context queries](facade/navigation.md), [fix indicators](navigation-overlays.md) and [man overboard](user-guide.md#man-overboard).

During active guidance, `snapshot().route` contains the current leg and available estimates. Check its validity and optional fields before displaying cross-track error, velocity made good or arrival times. See [guidance and leg confirmation](routing.md#storage-front-end-and-guidance).

For the separate internal database benchmark, see [navigation measurements](navigation-performance.md#new-york-harbor-spatial-queries).
