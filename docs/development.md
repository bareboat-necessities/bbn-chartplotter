# Build and test BBN Chartplotter

## Build on Debian 13 Trixie

The project includes an embeddable C++20 chart engine and three applications. From the repository root, install the dependencies and build the applications. The build requires GDAL 3.10 or newer. Trixie's GDAL reads S-57 charts. [S-101 charts](#s-101-charts) need a newer one.

```sh
sudo apt update
sudo apt install build-essential ca-certificates cmake fonts-dejavu-core fonts-noto-cjk git \
  glslang-tools ninja-build pkg-config libeccodes-dev libarchive-dev liblzma-dev libcairo2-dev \
  libcurl4-openssl-dev libgdal-dev libgeos-dev libhdf5-dev liblua5.4-dev libnetcdf-dev \
  libpng-dev libpango1.0-dev libfribidi-dev libproj-dev librsvg2-dev libsdl2-dev \
  libsqlite3-dev libssl-dev libvulkan-dev libxml2-dev nlohmann-json3-dev libzstd-dev \
  mesa-vulkan-drivers vulkan-tools zlib1g-dev

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
./build/chartplotter
```

Run the viewer from X11 or Wayland. To install the executables and data under your home directory, use `cmake --install build --prefix "$HOME/.local"`. The default build includes `chart-query`. Use `-DCHART_API_FEATURE_DATABASE=OFF` to omit the optional feature database. The viewer embeds compiled shaders.

### S-101 charts

S-101 needs the [S101 driver](https://gdal.org/en/latest/drivers/vector/s101.html) of GDAL 3.14. With an older GDAL, an S-101 file gives an error that says so, and everything else works. To build the GDAL that the packages ship, add its libraries and pass its location to CMake:

```sh
sudo apt install libdeflate-dev libexpat1-dev libgeotiff-dev libjson-c-dev libopenjp2-7-dev libtiff-dev python3
tools/build_gdal.sh "$HOME/chart_api-gdal"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCHART_API_GDAL_ROOT="$HOME/chart_api-gdal"
```

`tools/build_gdal.sh` pins the version and has only the drivers that BBN uses: S-57, S-101, GeoTIFF, netCDF, GeoPackage, SQLite, JPEG 2000, BSB, SRTM and the built-in ones. The build script pins the 3.14.0beta2 commit. The Debian package installs that library in `lib/bbn-chartplotter`, where only BBN's programs find it. It takes the place of the system GDAL, so a process never has two. The [Windows package](#build-on-windows-x64) has it beside the programs, in place of conda-forge's GDAL 3.13. CI keeps the result until the script changes or, on Windows, until conda-forge updates a library that it uses.

`assets/s101` has the IHO feature catalogue 2.1.0 and its licence. BBN gives it to GDAL, which then downloads nothing. After a new edition, run `python3 tools/s101_vocabulary.py` to regenerate the names and types in `src/enc/s101_vocabulary.inc`. A test fails when that table does not match the catalogue.

`python3 tools/s101_samples.py` downloads the IHO's sample charts and reports how each one opens, updates and draws. The **S-101 samples** workflow runs it weekly, by hand, and when S-101 code changes. The samples have no licence, so do not add them to the repository or a package. The tests in `ctest` write their own small charts.

## Build on Windows x64

The Windows build is a native MSVC build. It uses Visual Studio 2022 or newer with the **Desktop development with C++** workload, which supplies the compiler, CMake and Ninja. The libraries come from conda-forge, whose Windows packages are also built with MSVC, except GDAL, which `tools/build_gdal.sh` builds with [Git for Windows](https://gitforwindows.org). Install [micromamba](https://mamba.readthedocs.io/en/latest/installation/micromamba-installation.html), then create the environment from PowerShell:

```powershell
micromamba create -n bbn-chartplotter -f tools/windows-environment.yml
```

Build from PowerShell 7. The first script sets up Visual Studio's x64 tools and the libraries for the session:

```powershell
$env:CONDA_ENV = micromamba env list --json | ConvertFrom-Json |
  ForEach-Object envs | Where-Object { $_ -like '*bbn-chartplotter' }
. tools\windows_shell.ps1 $env:CONDA_ENV
& "$env:ProgramFiles\Git\bin\bash.exe" tools/build_gdal.sh C:/chart_api-gdal
cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF `
  -DCHART_API_GDAL_ROOT=C:/chart_api-gdal "-DOPENSSL_ROOT_DIR=$library" `
  "-DPKG_CONFIG_EXECUTABLE=$library\bin\pkg-config.exe"
cmake --build build-win --target chartplotter chart-pdf chart-query
cmake --install build-win --prefix dist\bbn-chartplotter
& "$env:CONDA_ENV\python.exe" tools\package_windows.py $env:CONDA_ENV C:/chart_api-gdal dist\bbn-chartplotter
dist\bbn-chartplotter\bin\chartplotter.exe
```

`tools/package_windows.py` copies the DLLs that the executables load, the Visual C++ runtime, and PROJ and fontconfig data, fonts and licenses into the install tree. It removes what an earlier run staged. `dependencies.txt` lists the conda packages that supplied files, and GDAL and any runtime DLL taken from Visual Studio with their versions. The result runs without the conda environment. TLS uses the Windows certificate store. The [Windows amd64 workflow](../.github/workflows/windows.yml) uses these steps to build, package and test the ZIP.

## Additional checks

Install `python3`, `xauth` and `xvfb` for the optional CLI smoke test. It exercises the command line against offline fixtures, including short Vulkan renders.

```sh
cmake -S . -B build -G Ninja -DCHART_API_CLI_SMOKE_TESTS=ON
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

Set `CHART_API_STATUS_TRACE=1` to log changes to the viewer status after a frame reaches the screen. The navigation, orientation and layer tests use these records to wait for a view. The window title stays **BBN Chartplotter**.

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

The script needs `chart-query` beside `chartplotter`. If you disabled the feature database, reconfigure with `cmake -S . -B build -DCHART_API_FEATURE_DATABASE=ON` and rebuild both with `cmake --build build --target chartplotter chart-query`. Each run needs an empty private output directory, even when you change providers. You can reuse the cache.

```sh
sudo apt install curl gdal-bin libarchive-tools python3-pil xvfb
output=$(mktemp -d "$HOME/chart_api-raster-comparisons.XXXXXXXX")
echo "$output"
xvfb-run -a python3 tools/compare_raster_portrayal.py build/chartplotter \
  "$output" --cache-dir "$HOME/.cache/chart_api-raster-comparisons"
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

Applications use the public headers under `<chart_api/chart/…>`. The viewer and its UI may also include each other’s headers. Engine internals use includes relative to `src`. Keep the engine independent of the reference viewer. Run `python3 tests/check_facade.py` to check the include boundaries and CLI mapping.

| Directory | Responsibility |
| --- | --- |
| `src/facade` | [SDK](facade/README.md), chart runtime, loading, selection, rendering and data jobs |
| `src/app`, `src/ui` | CLI, viewer profile, setup, event loop, chart controls, ruler, object search and route overlays |
| `src/packs` | Manifest and volume checks, unpacking, installation, updates and removal |
| `src/navigation`, `src/hydro` | Ownship state, geographic contexts, station data and predictions |
| `src/routing` | Vessel profiles, draft storage, GPX, route search, validation and tracking |
| `src/ui_widgets` | Reusable widgets and their parts: touch buttons, menu and keypad, overlay painting, pointer events, text pages and panel colors |
| `src/core`, `src/util` | Chart types, view navigation, projection helpers, GDAL setup, hashing and PNG output |
| `src/downloader`, `src/noaa` | Chart catalogues, package retrieval, NOAA selection and online imagery |
| `src/cache`, `src/scheduler` | File checks, locking, refresh policies, work scheduling and resource budgets |
| `src/charts`, `src/sqlite`, `src/serde` | Inventory, coverage, selection, feature store, database helpers and binary encoding |
| `src/enc`, `src/portrayal` | S-57 and S-101 data, portrayal catalogue, symbols, palettes and Chart 1 |
| `src/legacy_cm93v2` | CM93 version 2 files: import, cell reader and conversion to the S-101 feature model |
| `src/raster` | BSB/KAP import, calibration, scaling and tiles |
| `src/relief`, `src/terrain` | Elevation sources, datums, terrain sampling and streaming |
| `src/render`, `shaders` | Label placement, Vulkan rendering and GLSL shaders |
| `src/pdf` | Vector PDF export, paper layouts and tables |
| `tests`, `tools` | Fixtures, regression tests, comparisons and benchmarks |

## Chart loading and inspection

Portrayal reads S-57 and S-101 records through one interface, `ChartRow`. S-57 names are translated once through the crosswalk in `src/enc/s57_crosswalk.hpp`. S-101 attributes, information types and associations go to the IHO rules as they are in the chart. `findLocalCharts` collects the files of an S-101 chart from exchange sets in `s101-charts` in the cache folder, and from there it loads like any other local cell.

The loader reads a base cell and its updates into a feature model. Each installed revision keeps the source, feature index and prepared chart together. The inventory activates a replacement after validation. Existing handles retain their selected revision while the viewer switches to newer data.

The portrayal catalogue supplies the rules for areas, contours, symbols and soundings. Safety settings can change the geometry and require a separate prepared chart. The viewer loads the parts in view, lays out labels and symbols across cells and uploads visible geometry. The chart piano, Layers, attribution, center cursor and details panel share a screen layer. **F9** reports `piano current` when the visible piano's stored center matches the view center. Charts can still be loading.

`FeatureInspector` reads the selected source record, spatial metadata, associations and supporting text from the displayed revision. `FeatureStore::metadata()` reads a header and fingerprint. Use `record()` and `resolveLinks()` with a dataset version to follow associations, `subset()` for a WGS 84 extent, or `dataset()` for an entire normalized cell. `queryNavigation` and `queryNavigationAsync` report chart evidence, coverage and completeness. See [spatial metadata](chart-spatial-metadata.md), [feature storage](feature-storage.md) and [terrain architecture](terrain-architecture.md).

## Dynamic overlays

For host applications use [Overlays](facade/overlays.md). The [custom overlay example](../examples/custom-overlays/main.cpp) shows group ownership and the [moving targets example](../examples/moving-targets/main.cpp) updates tracked positions. Overlay geometry uses longitude first. Movement and navigation use `GeoPosition` with latitude first.

For screen picking, use logical window pixels relative to the upper left and the last presented geometry. See [rendering](facade/rendering.md) and [queries](facade/queries.md).

[User guide](user-guide.md) · [README](../README.md)

## Weather dependency

The full engine uses ECMWF ecCodes (Apache 2.0) for GRIB metadata, bitmaps, tables and packing, including JPEG2000 and PNG where enabled by the distribution. The Debian development package brings the runtime library and its definitions. CPack resolves the runtime through shared-library dependencies. Windows uses conda-forge ecCodes and stages its DLL dependencies, definitions where present, and package notices. See [ECMWF's license](https://github.com/ecmwf/eccodes/blob/develop/LICENSE). The camera-only build needs none of these.

The GDAL GRIB driver presents one dataset geometry, has a per-dataset decoded-band cache (GRIB_CACHEMAX defaults to 100 MB), and does not consistently expose vector orientation and ensemble metadata per field. The engine uses one dedicated decoder and leaves the chart GDAL build and process-wide GDAL settings alone. System GDAL is useful for independent control values. See [weather fixtures](../tests/weather/README.md) and run `ctest --test-dir build -R weather --output-on-failure`.
