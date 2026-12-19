# Build and test BBN Chartplotter

## Build on Debian 13 Trixie

The project includes an embeddable C++20 chart engine and three applications. From the repository root, install the dependencies and build the applications. The build requires GDAL 3.10 or newer. Trixie supplies the S-57 driver. Reading unencrypted S-101 files requires a GDAL build with the [S101 driver](https://gdal.org/en/latest/drivers/vector/s101.html).

```sh
sudo apt update
sudo apt install build-essential ca-certificates cmake fonts-dejavu-core fonts-noto-cjk git \
  glslang-tools ninja-build pkg-config libarchive-dev liblzma-dev libcairo2-dev \
  libcurl4-openssl-dev libgdal-dev libgeos-dev libhdf5-dev liblua5.4-dev libnetcdf-dev \
  libpng-dev libpango1.0-dev libfribidi-dev libproj-dev librsvg2-dev libsdl2-dev \
  libsqlite3-dev libssl-dev libvulkan-dev libxml2-dev nlohmann-json3-dev libzstd-dev \
  mesa-vulkan-drivers vulkan-tools zlib1g-dev

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
./build/chartplotter
```

Run the viewer from X11 or Wayland. To install the executables and data under your home directory, use `cmake --install build --prefix "$HOME/.local"`. The default build includes `chart-query`. Use `-DBBN_FEATURE_DATABASE=OFF` to omit the optional feature database. The viewer embeds compiled shaders.

## Build on Windows x64

The Windows build is a native MSVC build. It uses Visual Studio 2022 or newer with the **Desktop development with C++** workload, which supplies the compiler, CMake and Ninja. The libraries come from conda-forge, whose Windows packages are also built with MSVC. Install [micromamba](https://mamba.readthedocs.io/en/latest/installation/micromamba-installation.html), then create the environment from PowerShell:

```powershell
micromamba create -n bbn-chartplotter -f tools/windows-environment.yml
```

Build from **Developer PowerShell for VS** (x64):

```powershell
$env:CONDA_ENV = micromamba env list --json | ConvertFrom-Json |
  ForEach-Object envs | Where-Object { $_ -like '*bbn-chartplotter' }
$library = "$env:CONDA_ENV\Library"
$env:PATH = "$library\bin;$env:PATH"
$env:PKG_CONFIG_PATH = "$library\lib\pkgconfig;$library\share\pkgconfig"
cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF `
  -DCMAKE_CXX_COMPILER=cl "-DCMAKE_PREFIX_PATH=$library" "-DOPENSSL_ROOT_DIR=$library" `
  "-DPKG_CONFIG_EXECUTABLE=$library\bin\pkg-config.exe"
cmake --build build-win --target chartplotter chart-pdf chart-query
cmake --install build-win --prefix dist\bbn-chartplotter
& "$env:CONDA_ENV\python.exe" tools\package_windows.py $env:CONDA_ENV dist\bbn-chartplotter
dist\bbn-chartplotter\bin\chartplotter.exe
```

`tools/package_windows.py` copies the DLLs that the executables load, the Visual C++ runtime, and GDAL, PROJ and fontconfig data, fonts and licenses into the install tree. It replaces copies left by an earlier run. `dependencies.txt` lists the conda packages that supplied files, and any runtime DLL taken from Visual Studio with its version. The result runs without the conda environment. TLS uses the Windows certificate store. The [Windows amd64 workflow](../.github/workflows/windows.yml) uses these steps to build, package and test the ZIP.

## Additional checks

Install `python3`, `xauth` and `xvfb` for the optional CLI smoke test. It exercises the command line against offline fixtures, including short Vulkan renders.

```sh
cmake -S . -B build -G Ninja -DBBN_CLI_SMOKE_TESTS=ON
cmake --build build
ctest --test-dir build -R '^chartplotter-cli-smoke$' --output-on-failure
```

Enable `cli_smoke` when manually running the **Debian Trixie** GitHub Actions workflow to test the installed amd64 and arm64 packages. Add the `cli-smoke` label before a pull request build to include the same installed-package checks in that build.

Run **Memory leak check** manually in GitHub Actions or apply the `leak-check` label to a pull request. [Valgrind Memcheck](runtime-reliability.md#memory-leak-check) checks offline fixtures, chart preparation and a short Vulkan session.

To run the optional cache-reader robustness checks, build the separate target and provide a case count and seed.

```sh
cmake --build build --target cache-reader-robustness
build/cache-reader-robustness 4096 5248590
```

The checks mutate small, generated ENC mesh and compressed cache fixtures in a temporary directory. They exercise full, paged, and verified metadata reads offline and check that rejected reads release their managed memory. The manual **Cache reader robustness** workflow runs the same checks with AddressSanitizer and UndefinedBehaviorSanitizer. Apply the `cache-reader-robustness` label to a pull request to run the workflow there.

See [benchmarks](benchmarks.md) for repeatable performance checks and [runtime reliability](runtime-reliability.md) for longer replays.

## Rendering checks

Set `BBN_STATUS_TRACE=1` to log changes to the viewer status after a frame reaches the screen. The navigation, orientation and layer tests use these records to wait for a view. The window title stays **BBN Chartplotter**.

| Compare | Capture settings and references |
| --- | --- |
| NOAA ENC | [Native and NOAA ENC Viewer captures](https://github.com/bareboat-necessities/bbn-chartplotter/blob/chart-comparisons/manifest.json) and [US1 overview renders](../.github/workflows/noaa-us1-render.yml) |
| Inland ENC | [USACE and ELWIS extents, editions and imagery](https://github.com/bareboat-necessities/bbn-chartplotter/blob/chart-comparisons/inland/manifest.json) |
| OSM coastline | [Matched OpenCPN extents](https://github.com/bareboat-necessities/bbn-chartplotter/blob/chart-comparisons/osm-basemap/matched-2024.4.json) and [validation procedure](basemap-visual-validation.md) |
| Scale-dependent symbols | [Matched views](https://github.com/bareboat-necessities/bbn-chartplotter/tree/chart-comparisons/scale-portrayal) and [portrayal policy](scale-dependent-portrayal.md) |
| Harbor relief | [Camera and lighting checks](terrain-views/relief/manifest.json) and [comparison workflow](../.github/workflows/native-portrayal-comparison.yml) |
| Worldwide relief | [Visual regression workflow](../.github/workflows/world-relief-visuals.yml) |

### Brasil and Perú raster comparisons

Generate four same-area, north-up 1200 × 800 comparisons with
[`tools/compare_raster_portrayal.py`](../tools/compare_raster_portrayal.py).
Brazil compares Baía de Guanabara (1501) and Porto de Santos, north (1712),
against the [official DHN/CHM WMS](https://idem.marinha.mil.br/geoserver/carta_nautica/wms?service=WMS&request=GetCapabilities).
Peru compares Puerto del Callao (2235) and Bahía Ancón (2231) against
independent GDAL renders of the [official DIHIDRONAV KAP files](https://www.dhn.mil.pe/portal/cartas-raster).

The script needs `chart-query` beside `chartplotter`. If you disabled the feature database, reconfigure with `cmake -S . -B build -DBBN_FEATURE_DATABASE=ON` and rebuild both with `cmake --build build --target chartplotter chart-query`. Each run needs an empty private output directory, even when you change providers. You can reuse the cache.

```sh
sudo apt install curl gdal-bin libarchive-tools python3-pil xvfb
output=$(mktemp -d "$HOME/bbn-raster-comparisons.XXXXXXXX")
echo "$output"
xvfb-run -a python3 tools/compare_raster_portrayal.py build/chartplotter \
  "$output" --cache-dir "$HOME/.cache/bbn-raster-comparisons"
```

Use `--provider brasil` or `--provider peru` to run one source. The
manifest records both extents, publisher attribution, chart editions and
image checksums. The publisher terms restrict commercial reuse. The script
writes comparison images to a private directory for local review.

### Chart 1 acceptance plots

Use a new, empty output directory for each run.

```sh
sudo apt install curl poppler-utils python3-gdal python3-pil
output=$(mktemp -d "$HOME/chart1-review.XXXXXXXX")
echo "$output"
python3 tools/render_chart1.py build/chart-pdf "$output"
```

The script pins the 2022 corrected exchange set. It renders the 14 numbered plots at 1:60,000 for the overview and 1:14,000 for the details. It also exports a supplementary 1:5,000 buoyage-direction plot, the full composite, the three palettes of the colour test diagram, and the paper and ENC additions built from the fixtures in `tests/pdf`. Each case has a scalable PDF, a 120 DPI PNG, source settings and a log, and `downloads/` holds the release files.

For side-by-side review, pass `--reference-dir DIR` with reference PNGs named `plot-01.png` through `plot-14.png`, plus `colour-day.png` and `colour-dusk.png` when available. An optional `references.tsv` can record each image's source and edition. [IHO S-64 §4.9.2](https://iho.int/uploads/user/pubs/standards/s-64/S-64%20Ed%203.0.3_EN_Clean_Final.pdf#page=220) describes comparison to the S-52 Part I §16.2 plots. Match reference plots by cell and symbol style and account for revised source features and S-101 artwork. The report records the reference and renderer provenance and leaves the visual judgment to the reviewer.

The [Chart 1 workflow](../.github/workflows/render-chart1.yml) publishes the plots, sources and review report in the `ecdis-chart1-review` artifact.

## Source layout

Use includes relative to `src`, such as `#include "enc/catalogue.hpp"`.

| Directory | Responsibility |
| --- | --- |
| `src/app`, `src/ui` | Command line, loading, event loop, status bar, chart piano, Layers, crosshair and object details |
| `src/core`, `src/util` | Chart types, view navigation, projection helpers, GDAL setup, hashing and PNG output |
| `src/downloader`, `src/noaa` | Chart catalogues, package retrieval, NOAA selection and online imagery |
| `src/cache`, `src/scheduler` | File checks, locking, refresh policies, work scheduling and resource budgets |
| `src/charts`, `src/sqlite`, `src/serde` | Inventory, coverage, selection, feature store, database helpers and binary encoding |
| `src/enc`, `src/portrayal` | S-57 and S-101 data, portrayal catalogue, symbols, palettes and Chart 1 |
| `src/raster` | BSB/KAP import, calibration, scaling and tiles |
| `src/relief`, `src/terrain` | Elevation sources, datums, terrain sampling and streaming |
| `src/render`, `shaders` | Label placement, Vulkan rendering and GLSL shaders |
| `src/pdf` | Vector PDF export, paper layouts and tables |
| `tests`, `tools` | Fixtures, regression tests, comparisons and benchmarks |

## Chart loading and inspection

The loader reads a base cell and its updates into a feature model. Each installed revision keeps the source, feature index and prepared chart together. The inventory activates a replacement after validation. Existing handles retain their selected revision while the viewer switches to newer data.

The portrayal catalogue supplies the rules for areas, contours, symbols and soundings. Safety settings can change the geometry and require a separate prepared chart. The viewer loads the parts in view, lays out labels and symbols across cells and uploads visible geometry. The chart piano, Layers, attribution, center cursor and details panel share a screen layer. **F9** reports `piano current` when the visible piano's stored center matches the view center. Charts can still be loading.

`FeatureInspector` reads the selected source record, spatial metadata, associations and supporting text from the displayed revision. `FeatureStore::metadata()` reads a header and fingerprint. Use `record()` and `resolveLinks()` with a dataset version to follow associations, `subset()` for a WGS 84 extent, or `dataset()` for an entire normalized cell. `queryNavigation` and `queryNavigationAsync` report chart evidence, coverage and completeness. See [spatial metadata](chart-spatial-metadata.md), [feature storage](feature-storage.md) and [terrain architecture](terrain-architecture.md).

## Dynamic overlays

Use `Renderer::applyOverlayBatch` on the render thread to add, move or remove overlays by ID. Overlay types include symbols, lines, polygons with holes, geographic rings and arcs, text, screen annotations, raster images and WGS 84 feature highlights. Placement can use sea level, sampled terrain or a specified elevation.

Build `ChartCoordinates` from the same view, logical window size and framebuffer size as the renderer. Screen coordinates start at the upper left. `pickOverlays` uses SDL logical pixels from the last frame. `geoAtScreen` intersects the chart plane. Distance, bearing and range rings use WGS 84 geodesics.

[User guide](user-guide.md) · [README](../README.md)
