# Chart engine foundation

The C++20 target `BBN::ChartEngine` supports data-only sessions, configuration, events and asynchronous work. It can build with CMake 3.25 and a C++20 standard library with threads. The standalone configuration skips SDL, Vulkan, GDAL and the viewer.

```sh
cmake -S . -B build-engine -DBBN_BUILD_CHARTPLOTTER=OFF
cmake --build build-engine -j 4
ctest --test-dir build-engine --output-on-failure
```

For a source build use `add_subdirectory` and link `BBN::ChartEngine`. The target supplies the public include path. API version 1 is experimental. Build both sides with compatible compiler and runtime settings.

```cpp
#include <bbn/chart/chartplotter.hpp>
#include <iostream>

int main() {
    namespace api = bbn::chart;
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

See [threading and lifetime](threading.md), [configuration](options.md) and [CLI mapping](cli-api-mapping.md). The viewer still owns rendering, chart loading, navigation, inspection and storage. Settings for those domains are configuration data in this revision. A data-only session does not load charts or create graphics resources.
