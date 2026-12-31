# BBN Chart Engine SDK

The C++20 target `CHART_API::ChartEngine` supports data-only sessions, configuration, events and asynchronous work. It can build with CMake 3.25 and a C++20 standard library with threads. A library-only build includes the full chart stack. A separate `-DCHART_API_CAMERA_ONLY=ON` build skips native data dependencies, graphics and SDK installation.

Start with [building and installing](getting-started.md), [architecture](architecture.md), [lifecycle](lifecycle.md) and [migrating a host](migration.md). Use [events](events.md) and [errors](errors.md) to integrate asynchronous operations. See also [storage](storage.md) and [UI integration](ui-integration.md).

```sh
cmake -S . -B build-engine -DCHART_API_BUILD_CHARTPLOTTER=OFF
cmake --build build-engine -j 4
ctest --test-dir build-engine --output-on-failure
```

For a source build use `add_subdirectory` and link `CHART_API::ChartEngine`. The target supplies the public include path. API version 1 is experimental. Build both sides with compatible compiler and runtime settings.

```cpp
#include <chart_api/chart/chartplotter.hpp>
#include <iostream>

int main() {
    namespace api = chart_api::chart;
    auto result = api::Engine::create();
    if (!result) return 1;
    auto engine = std::move(result).value();
    auto ready = engine->events().subscribe<api::EngineStarted>(
        [](const auto&) { std::cout << "Started\n"; });
    if (!engine->start()) return 1;
    engine->processEvents();
    engine->shutdown();
}
```

See [threading and lifetime](threading.md), [configuration](options.md) and [CLI mapping](cli-api-mapping.md). For chart display, link the SDL or Vulkan adapter and read [rendering](rendering.md), [composition](vulkan-integration.md), [actions](actions.md) and [layer selection](layers.md). The full build supplies those adapters. Data-only sessions can manipulate the camera without allocating a window or graphics resources.

Read [navigation](navigation.md), [overlays](overlays.md), [queries](queries.md) and [performance](performance.md) for host-supplied positions, presentation, chart inspection and benchmarks. The full build with feature database support provides the geographic and environmental API in headless sessions too.

See [vessel profiles](../routing/vessel-profiles.md) and [passage validity](../routing/route-validation.md) for headless routing.

The [object search example](../../examples/object-search/main.cpp) uses the viewer’s category filters, searches local charts and installed vector packs asynchronously, and reads the source chart for each result.

## Local forecasts

Use `engine.weather()` for GRIB inventory, display, playback and sampling. The [weather guide](../weather.md) describes threading, UTC selection, direction conventions and resource limits. Build the weather-sample SDK example and run it with a file, latitude and longitude. The camera-only configuration excludes this service.

Use [engine.radar()](radar.md) for host-fed, time-limited geographic radar returns in a full build.
