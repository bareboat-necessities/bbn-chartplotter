# Build and install

Use CMake 3.25 or newer, C++20 with a complete standard library (including jthread and format), and the [native build dependencies](../development.md). Linux CI targets Debian 13 with GCC 14 on amd64 and arm64. Windows uses x64 MSVC and the conda-forge environment in tools/windows-environment.yml. Match architecture, compiler ABI, standard library, runtime linkage, build configuration and third-party ABI. Rebuild the host when upgrading the experimental API. The SDK supplies static libraries and an exact-version CMake package.

From the repository root, build the full engine without the application or its UI.

```sh
cmake -S . -B build-engine -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCHART_API_BUILD_CHARTPLOTTER=OFF -DCHART_API_INSTALL_SDK=ON
cmake --build build-engine --parallel 4
ctest --test-dir build-engine --output-on-failure
cmake --install build-engine --prefix "$HOME/chart_api"
cmake -S "$HOME/chart_api/share/chart_api/examples" -B external \
  -DCMAKE_PREFIX_PATH="$HOME/chart_api" -DCMAKE_BUILD_TYPE=Release
cmake --build external --parallel 4
./external/chart-events/chart-events
```

On a memory-constrained Pi, start with one or two build jobs. For a single example, append its directory to the examples source path. To include the reference application set CHART_API_BUILD_CHARTPLOTTER and CHART_API_BUILD_VIEWER_UI to ON. SDK installation is opt-in with the viewer. CHART_API_BUILD_TESTS and BUILD_TESTING control tests. CHART_API_BUILD_EXAMPLES adds SDK examples in the build tree. CHART_API_BUILD_SDL_ADAPTER and CHART_API_BUILD_VULKAN_ADAPTER control the adapters. The Vulkan composition adapter uses the SDL surface. Disable both to omit rendering. Native development dependencies are still needed for a full data build.

## In another project

```cmake
cmake_minimum_required(VERSION 3.25)
project(MyMfd LANGUAGES CXX)
find_package(chart_api CONFIG REQUIRED)
add_executable(my-mfd main.cpp)
target_link_libraries(my-mfd PRIVATE CHART_API::ChartEngine CHART_API::ChartEngineSDL)
chart_api_chart_engine_copy_assets(my-mfd)
```

For host GPU commands link CHART_API::ChartEngineVulkan. An application doing only data queries needs just CHART_API::ChartEngine. Static dependencies are resolved by find_package. Supply CHART_API_GDAL_ROOT for a private GDAL 3.14 build with the S-101 driver, using the same GDAL when building the SDK and host. A system GDAL from 3.10 supports a subset of formats. Avoid loading two different GDAL libraries in one process.

Shaders and the selected OpenBridge icons are compiled in. The executable looks for data under chart_api beside the executable, then ../share/chart_api. The CMake helper copies data beside a build-tree executable. An installation with executables under bin can keep the matching share directory instead. Retain the attribution and license files under share/doc/chart_api. The IHO symbol bundle and charts are acquired separately subject to their respective terms. Use a local catalogue for disconnected operation.

## Packages

The Debian workflow uploads three SDK components per architecture. Download the matching artifact and install all three together with `sudo apt install ./bbn-chart-engine-data_*.deb ./libbbn-chart-engine-dev_*.deb ./bbn-chart-engine-examples_*.deb`. To produce them locally, run `python3 tools/package_sdk.py build-engine sdk`. The regular chartplotter package has a separate installation and release path.

On Windows unpack the SDK ZIP, keep bin, lib, include, etc and share together, and set chart_api_DIR to lib/cmake/chart_api. Configure from the MSVC development shell with the same dependency environment as the SDK build. The ZIP includes runtime DLLs and notices. Development packages for third-party libraries are still required for linking. Place the host under bin and call initializeRuntime from chart_api/chart/console.hpp at application startup for the packaged GDAL, PROJ and fontconfig settings. Define SDL_MAIN_HANDLED and call SDL_SetMainReady if supplying your own main.
