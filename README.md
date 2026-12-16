# BBN Chartplotter

BBN Chartplotter is a C++20 embeddable nautical Vulkan chart engine for open source chartplotters for vector ENCs and BSB/KAP raster charts. It downloads and prepares selected charts for offline use and lets you pan, zoom, rotate, and tilt the chart. It targets Debian 13 Trixie on PCs and 64-bit Raspberry Pi 4 and 5 desktops.

[See terrain examples from the world overview to individual islands](#terrain-examples) · [Harbor and river charts](#harbor-and-river-charts)

## Running

The following commands download and prepare charts within 100 NM of New York.
On a fresh cache, prepare the IHO portrayal catalogue while still online.

```bash
chartplotter --download-radius -74.0060,40.7128,100
chartplotter --prepare-catalogue
chartplotter --offline --prepare-jobs 8 --prepare-cached \
  --safety-depth 10 --safety-contour 10 --shallow-contour 2 --deep-contour 30 --depth-shades 4
chartplotter --offline --prepare-jobs 8 --prepare-relief \
  --safety-depth 10 --safety-contour 10 --shallow-contour 2 --deep-contour 30 --depth-shades 4
```

Open the charts offline. Tilt past 60° to show 3D relief.

```bash
chartplotter --offline --safety-depth 10 --safety-contour 10 \
  --shallow-contour 2 --deep-contour 30 --depth-shades 4
```

## Additional official Inland ENCs

NOAA marine ENC is enabled by default. Zoom into a supported German waterway
to load its ELWIS Inland ENC automatically. Enable **US inland (USACE)** in
**Shift+L** or start with `--chart-provider usace`. Explicit `--chart-provider` options replace the
default provider set. Repeat the option to enable several providers, or use
`--chart-provider noaa` for NOAA alone.

```sh
chartplotter --chart-provider usace --area=-79.965,40.455,-79.928,40.483
chartplotter --chart-provider elwis --area=7.60,50.30,7.67,50.33
chartplotter --chart-provider usace --offline --area=-79.965,40.455,-79.928,40.483
chartplotter --chart-provider usace --refresh --area=-79.965,40.455,-79.928,40.483
chartplotter --list-chart-providers
```

The loader selects cells from coverage metadata, downloads packages as the view
needs them, and prepares and caches cells with the same pipeline as NOAA.
`--prefetch-nm` defaults to 200. ELWIS delivers a waterway package shared by
its cells, so package size can exceed the data for the visible cell. Use
`--catalogue-max-age` and `--cell-max-age` in hours to request periodic checks
as charts are encountered.

Inland portrayal and inspection cover a subset of the Inland ENC 2.4 profile.
Navigation queries mark Inland coverage incomplete while feature recognition,
presentation rules, and reference-level transformations remain incomplete.
See [provider access and limitations](docs/chart-provider-access.md).

## OpenSeaMap community tiles for Europe

**Evaluation only. Water depth is unknown. Do not use these tiles for navigation.**
The staggered blue `PRTSUR01` pattern marks community water at every scale.
The viewer automatically checks the [published coverage](https://github.com/bareboat-necessities/osm-chart-tiles/releases/tag/tiles-europe-catalog-v4)
from European Overview through Berthing. Official vector charts take priority.
OpenSeaMap fills uncovered areas. To see only the community chart, try Helsinki.

```sh
chartplotter --chart-provider openseamap --view=24.956,60.14,25.013,60.165
```

For an offline trip, first cache the portrayal catalogue and chart packs online.
Then prepare the downloaded tiles and reopen the same area offline.

```sh
chartplotter --prepare-catalogue
chartplotter --chart-provider openseamap --no-relief --download-radius=24.96,60.15,4
chartplotter --chart-provider openseamap --offline --prepare-cached --prepare-jobs 4
chartplotter --chart-provider openseamap --offline --view=24.956,60.14,25.013,60.165
```

Use `--chart-cell openseamap:b6_247500000_600000000` to select one Helsinki
tile. The ID starts with the band followed by the southwest corner in ten-millionths of a degree, longitude
first. Use `--refresh` to check the current release. [See the rendering examples,
cache behaviour and limitations](docs/openseamap.md).

## Brazil and Peru raster charts

BBN chooses raster sheets from their printed scales and footprints. In
Brazil you can see the national and coastal charts before zooming into
a port. At a display scale of 1:50,000, for example, Santos chart 1712
(1:15,000) appears over the adjoining coastal coverage. The plotter
prefers sheets down to one fifth of their printed size and fills gaps
from other available sheets. World overview stays on the basemap.

The Brazil provider uses installed charts first. For missing sheets it
uses the [OpenCPN Brasil RNC snapshot](https://github.com/chartcatalogs/br_rnc_archive/releases/tag/2025-11-13).
The viewer requests only the compressed blocks needed by the visible sheets
and checks each block and extracted file against its pinned SHA-256. Nearby
sheets reuse blocks. Even if installation is interrupted, the offline viewer
can recover any sheet whose blocks are all on disk. For example, three Santos sheets share two blocks
totaling about 21 MiB. If the server declines byte ranges, the viewer
downloads and verifies the complete 236 MiB archive. A
`--download-radius` request that includes Brazil still caches the complete
archive. `--refresh` keeps the pinned edition. Import newer BSB/KAP
files from a local folder to update individual charts.

`--offline` opens installed charts, cached individual packages and sheets
from the cached Brazil archive. `--chart-cell` selects a specific sheet.

Peru's free charts cover parts of the northern coast, the Lima area and
inland waterways. A country view loads all 13 verified packages for display,
including the 25 Amazon panels in chart 4101. Small harbour and river plans
draw over broader charts even when they span only a few pixels. In the
online viewer, teal outlines mark known panels at scales smaller than
1:200,000. When you zoom into a port, the viewer can cache a wider sheet
hidden beneath it for zooming back out. Use `--prefetch-nm 0` to disable
read-ahead or `--refresh` to check the publisher listing. Cached packages
and installed sheets work offline.

At either end of the zoom range, faint outlines show the coverage of cached
NOAA ENC, USACE Inland ENC, ELWIS Inland ENC, Brazil and Peru charts.

```sh
chartplotter --chart-provider brasil --view=-58,-35,-24,6
chartplotter --chart-provider brasil --view=-46.44,-23.98,-46.23,-23.85
chartplotter --chart-provider brasil --chart-cell brasil:1501 --view=-43.21,-22.94,-43.10,-22.87
chartplotter --chart-provider peru --view=-82,-19,-68,1
chartplotter --chart-provider peru --view=-77.6,-12.3,-76.8,-11.5
chartplotter --chart-provider peru --area=-77.173,-12.064,-77.123,-12.035
chartplotter --chart-provider peru --offline --chart-cell peru:2235 --view=-77.173,-12.064,-77.123,-12.035
```

Run one of these headless commands before opening the viewer to install
Brazilian raster charts into BBN's cache.

```sh
chartplotter --download-brazil-raster-snapshot
chartplotter --import-brazil-raster "/path/to/OpenCPN/RNC/BRASIL"
```

The snapshot command installs the entire November 13, 2025 bundle.
The folder import works offline and reads extracted BSB/KAP charts
recursively. Both commands print each sheet's edition date and notice
when present. An older import leaves a newer installed sheet in place.
The bundle date does not establish that a sheet is up to date.

Use the same `--cache-dir DIR` when installing and viewing if you use a custom
cache. The following command opens a cached Guanabara chart.

```sh
chartplotter --offline --chart-provider brasil --chart-cell brasil:1501 --view=-43.21,-22.94,-43.10,-22.87
```

Add `--prepare-only` to a Brazil or Peru chart command with `--view` and
`--size` to cache that view before opening a window. A Brazil folder or
snapshot import can also take `--view` and `--size` directly. Both original
and filtered tiles persist under the raster cache limit. Preparation also
saves reduced originals at half and quarter resolution when those levels
use fewer tiles. The viewer reads ahead into the next strip of an installed
sheet while panning and predicts the next wheel step around the zoom point.
Set `--prefetch-nm 0` to disable this speculative work.

Brazil and Peru use BBN’s **detail** filter by default. It smooths
enlarged lettering, symbols and contours along the direction of the
printed strokes. When zooming out, it weights fine detail during area
averaging. Use `--raster-scaling smooth` for plain area averaging on
reduction, or `--raster-scaling original` to disable filtering.

Filtering can change small marks. Press **O** to check the original at
the same position and scale. Press it again to return.
See [raster scaling and measurements](docs/raster-scaling.md).

The renderer draws georeferenced raster tiles beneath vector chart coverage.
As you pan, each ready sheet fills its part of the screen. An overlapping
sheet can remain visible beneath it until the requested detail arrives.
Reversing a zoom can reuse a complete set of textures for the same chart
edition while the loader catches up. A vector chart stays visible within
the part of its mesh already loaded, including while changing European
chart bands. Tile preparation reuses recently opened KAP panels,
filters downsampled pixels to preserve fine labels and lines, and writes
compressed tiles in the background. The cache retains tiles at several scales
for panning, zooming and offline reopening. Raster sheets expose their producer, edition and
notice in chart inspection. ENC objects, safety queries, and seabed
constraints come from vector data. Use `--cell-max-age` and
`--catalogue-max-age` for periodic checks. See [product access, freshness,
and reuse terms](docs/chart-provider-access.md#brazil-and-peru-raster-charts).

## Install on Debian 13 Trixie

Download the `.deb` for `amd64` or `arm64` from the [latest GitHub release](https://github.com/bareboat-necessities/bbn-chartplotter/releases/latest). Use `dpkg --print-architecture` to check which package matches your system. Install the downloaded file with `apt`, then run `chartplotter`. The package also installs the `chart-pdf` vector PDF generator.

```sh
sudo apt install ./bbn-chartplotter_*_$(dpkg --print-architecture).deb
chartplotter
```

The release workflow builds and installs both packages in Debian Trixie, then runs the chart loading and Vulkan smoke tests. Successful builds on `main` publish the two `.deb` files and their SHA-256 checksums as release assets.

## Build and run

The build requires GDAL 3.10 or newer. Debian 13 Trixie supplies it through `libgdal-dev`.

```sh
sudo apt update
sudo apt install build-essential ca-certificates cmake fonts-dejavu-core fonts-noto-cjk git glslang-tools ninja-build pkg-config \
  libarchive-dev liblzma-dev libcairo2-dev libcurl4-openssl-dev libgdal-dev libgeos-dev liblua5.4-dev libpng-dev libpango1.0-dev libfribidi-dev libproj-dev librsvg2-dev \
  libsdl2-dev libsqlite3-dev libssl-dev libvulkan-dev libxml2-dev nlohmann-json3-dev libzstd-dev \
  mesa-vulkan-drivers vulkan-tools zlib1g-dev

cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
./build/chartplotter
```

The default cell is `US5NYCBG` in New York Lower Bay. Run the plotter from an X11 or Wayland desktop. On a Raspberry Pi, `vulkaninfo --summary` should show the Broadcom V3DV driver. On a PC, use the Vulkan driver for your GPU. See [Mesa’s Raspberry Pi driver documentation](https://docs.mesa3d.org/drivers/v3d.html).

All sources are in this repository, so the build needs no network access. See [Source layout](#source-layout).

The optional CLI smoke test runs every `chartplotter` option against offline fixtures, including short Vulkan renders. Install `python3`, `xauth`, and `xvfb` before enabling it.

```sh
cmake -S . -B build -G Ninja -DBBN_CLI_SMOKE_TESTS=ON
cmake --build build
ctest --test-dir build -R '^chartplotter-cli-smoke$' --output-on-failure
```

Enable `cli_smoke` when manually running the **Debian Trixie** GitHub Actions workflow to test the installed amd64 and arm64 packages. Add the `cli-smoke` label before a pull request build to include the same installed-package checks in that build.

Run **Memory leak check** manually in GitHub Actions or apply the `leak-check` label to a pull request. [Valgrind Memcheck](docs/runtime-reliability.md#memory-leak-check) checks offline fixtures, chart preparation and a short Vulkan session.

To run the optional cache-reader robustness checks, build the separate target and provide a case count and seed.

```sh
cmake --build build --target cache-reader-robustness
build/cache-reader-robustness 4096 5248590
```

The checks mutate small, generated ENC mesh and compressed cache fixtures in a temporary directory. They exercise full, paged, and verified metadata reads offline and check that rejected reads release their managed memory. The manual **Cache reader robustness** workflow runs the same checks with AddressSanitizer and UndefinedBehaviorSanitizer. Apply the `cache-reader-robustness` label to a pull request to run the workflow there.

To install the plotter and `chart-pdf` locally, run `cmake --install build --prefix "$HOME/.local"`. The plotter's shaders are compiled into the executable.

| Control | Action |
| --- | --- |
| One-finger drag or left mouse drag | Pan |
| Tap or left click | Inspect the visible object at the pointer and highlight its geographic geometry |
| Repeated tap/click or `Tab` | Cycle the objects selected at that point |
| Hold a finger still or Shift + click | Inspect the terrain surface at a point |
| `T` | Switch between chart-plane and terrain-surface picking |
| `C` | Toggle the optional center-crosshair touch controls |
| Two-finger pinch | Zoom around the center of the gesture |
| Mouse wheel | Zoom around the pointer |
| Right mouse drag or three-finger drag | Move horizontally to rotate and vertically to tilt. Drag up to increase tilt. |
| `Q` / `E` | Rotate the chart counterclockwise or clockwise by 15°. |
| `W` / `S` | Increase or decrease tilt by 5°. |
| `R` | Reset rotation and tilt to level north-up. |
| `P` | Cycle the day, dusk and night palettes. Charts keep their prepared geometry. |
| Arrow keys | Pan |
| `+` / `-` | Zoom around the center of the view |
| `Home` | Return to the starting view, including its orientation |
| `Ctrl+S` | Hide or show the bottom status bar for this session |
| `F10` or tap the status bar | Show full status, advance through longer reports, then collapse |
| `Ctrl+B` | Hide or show the chart piano without changing the selected charts |
| `Shift+L` | Open the Layers panel |
| `F9` | Report chart visibility and UI layer status, including while a panel is open |
| `F11` | Toggle fullscreen |
| `Esc` | Dismiss the Layers panel or exit the viewer |

Press **Shift+L** to open **Layers**. Click or tap a row, or use the arrow keys and **Space**. Choose **Apply** to update the current view or **Esc** to discard edits. Use **More** and **Back** to change pages.

Each provider has its own switch. **NOAA ENC** controls the native vector chart. **NOAA online tiles** controls the NOAA ENC Viewer image over the chart. You can enable either one, both, or neither. **US inland (USACE)**, **German inland (ELWIS)**, **Brazil raster**, **Peru raster** and **OpenSeaMap (OSEA)** can also be switched independently. **Local ENC files** appears when you open local charts. Turning off an official provider can reveal OSEA coverage where available. OSEA depths are unknown.

The starting selections follow the command line. **Show all** then **Apply** enables every listed provider, including USACE and NOAA online tiles. In online mode this can start downloads. `--offline` uses cached data only. The **Layers hidden** notice indicates a filter on a layer that was enabled at startup.

**Nautical charts** hides all nautical providers together and preserves their individual selections. **3D relief** and the basemap remain independent. Filtering vector features other than soundings pauses precomposed raster images. Switching a provider off leaves the other providers’ images available.

Click or tap a displayed ENC object to highlight it immediately. Tab or another tap cycles overlapping objects, and Delete clears the selection. The viewer retrieves the exact displayed record on the shared worker pool and reports its edition, update, attributes, and metadata at the selection position. A sounding reports the stored point and original depth when its plotted anchor identifies one record coordinate, including when portrayal suppresses the depth. The viewer loads the first association page after initial inspection. Press A or tap More at the end of the touch details panel to advance. Supporting documents are read from the selected immutable generation on the worker, within each page's 8-document and 64 KiB limits. Center-cursor tracking requests only the feature label until you ask for details. `--pick-tolerance` sets the tolerance in logical pixels. Use `chart-query` for analysis independent of the chart view.

`FeatureInspector` exposes the generation lease, selected source ordinal, individual observation, spatial metadata provenance, and paged association results. Its worker serializes reads through one reusable SQLite connection and retains one pending request and one published result. Association pages carry up to 16 links and support lazy expansion to a bounded path depth with cycle detection. The SDL viewer shows a marker when the source outline exceeds 384 vertices. Coincident soundings whose rounded plot anchors and depths are indistinguishable retain their plotted depth and report an unresolved coordinate identity.

Use `chartplotter --profile` to report worker queue and processing time for real selections.

### Status bar

The bottom row shows the display scale, chart center, active chart and ground resolution. Icons mark rotation, tilt, depth units, background work and coverage warnings. On smaller screens, warnings and progress take priority. Tap the row or press **F10** to read the full report, including the chart’s published scale when available. Repeat to page through it, or press **Esc** to collapse it.

**Ctrl+S** hides or restores the row without changing the view or chart selection. **F7** and **F8** still show the safety editor while the row is hidden. Snapshots and batch renders omit the status bar.

### Chart piano

The piano sits above the status bar and shows charts covering the **center of the view**, including sheets covered by other charts. Pan to the overlap you want to explore. Keys run from the most detailed chart on the left to the broadest overview on the right. Vector charts are green, raster charts are blue, and OpenSeaMap tiles are violet. The top chart has an underline. A gold border marks a manual choice or preview.

- **Tap a key** to bring that chart to the front at its published scale, keeping the center fixed. If the scale is unknown the view keeps its zoom. A raster reference uses a raster quilt so vector charts cannot cover the sheet.
- **Hold a key and release**, or right-click it, to choose **Quilt** (keep adjacent coverage), **Only** (isolate this chart), or **Hide** (let another chart cover it). Touching or hovering over a key previews coverage. The outline uses the catalog bounds when a detailed polygon is unavailable or too complex.
- **Tap a red-cornered key** to restore a hidden chart. **Reset** clears all manual choices. Zooming manually, pressing Home or moving beyond the reference returns to automatic chart selection while keeping individual exclusions.
- **Swipe the keys** or use the page arrows to reach more charts. **Ctrl+B** toggles the bar during the session.

If a selected chart temporarily fails to load, its key reads **Unavailable**. The viewer keeps your choice and shows available coverage until the chart returns. You can select another chart or tap **Reset** at any time.

The bar starts enabled in the interactive viewer. It follows provider switches and offline availability. The NOAA online image is a composite controlled in **Layers** and covers the piano's individual charts while displayed. Snapshots and batch renders omit the controls.

### Viewer UI layer

The piano, Layers panel, center cursor, object details and attribution share one screen layer above the map. Panning and zooming keep the last piano row visible while the viewer checks coverage. Keys for the previous center cannot select a chart. When the lookup finishes, the viewer updates the row or removes it if there are no charts. Coverage previews and selected object highlights follow the chart.

Press **F9** to inspect the layer in the terminal. The UI generation changes when the viewer lays out controls, resizes the window or changes display density. Camera motion alone should leave it unchanged. The report includes the number of UI elements, resource limits, rejected updates, panel states and whether the piano is waiting for current coverage.

### Center-crosshair touch controls

Start with `--touch-crosshair`, or press `C`, to keep a crosshair and circle at the center of the chart. Pan the chart until the object you want is under that target. The toolbar identifies the objects at the center; its large **Inspect** button opens their details, and **Next** cycles overlapping objects. Moving the chart updates the target without opening an inspection panel. These controls also work with a mouse.

```sh
chartplotter --cell US5BOSCD --touch-crosshair --no-relief
```

The center target uses the same presented-frame picking and logical-pixel tolerance as direct inspection, including rotated and tilted charts. Object details and referenced chart notes can be read on screen in this mode. Press `C` again to return to direct tap/click inspection.

Details text and the center target use antialiasing at the display's actual pixel density, including fractional scaling. Their appearance stays smooth with `--msaa 1` and in relief mode.

## Install the OpenStreetMap vector basemap

The viewer can draw the same five worldwide coastal polygon datasets that OpenCPN supports. Install them separately from nautical charts. The bundled Natural Earth coastline provides immediate fallback coverage while basemap pages load or when a suitable resolution is unavailable.

```sh
# Start with Crude through High for faster setup.
chartplotter --install-basemap high

# Add Full later, or install all five levels on a fresh system.
chartplotter --install-basemap all

# Time downloads, extraction and mesh preparation.
chartplotter --install-basemap all --profile

# Check for a newer source edition and prepare changed data.
chartplotter --install-basemap all --refresh

# Copy and prepare existing OpenCPN shapefile families without network access.
chartplotter --import-basemap /path/to/basemap_shp --offline

# Inspect or prepare the local cache on a machine without a display.
chartplotter --basemap-status
chartplotter --offline --prepare-basemap --prepare-jobs 8

# View only the basemap or temporarily use Natural Earth.
chartplotter --offline --basemap-only --view=-74.19,40.52,-73.83,40.84
chartplotter --offline --no-basemap
```

All basemap commands honor `--cache-dir DIR`. Import expects `basemap_crude_10x10.shp`, `basemap_low.shp`, `basemap_medium.shp`, `basemap_high.shp`, and `basemap_full.shp` for the levels you have. Keep each shapefile's `.shx`, `.dbf`, and WGS 84 `.prj` alongside it. Imports use the shapefile’s planar longitude coordinates. For custom geographic rings that deliberately cross 180° by the shortest longitude path, add `--wrap-basemap-antimeridian`. OpenCPN’s distributed archives already split geometry at 180°. `--prepare-cached` also prepares installed basemap sources. Matching prepared generations reopen without reading their source geometry. Viewer startup and radius-based chart downloads leave global basemap downloads to `--install-basemap`.

**For a faster first install**, choose `high`. The 2024.4 download through High is about 157 MB. Full adds another 634 MB and 1.89 GB of extracted data. It is selected at 1:10,000 and closer. You can run `--install-basemap all` later to add Full. Leave your cache in place. The installer reuses completed levels, and `--basemap-status` shows which ones are ready.

Installation starts parallel archive transfers within the disk and memory budgets and extracts one completed archive at a time. If concurrent transfers encounter a transient network error or rate limit, the installer resumes serially. Use `--download-jobs 1` to transfer one archive at a time. Interrupted transfers with a saved HTTP validator can resume, and completed archives remain available until extraction and installation succeed.

For High and Full, the installer can decode independent XZ streams in parallel while hashing and writing each component in order. Automatic settings allow up to 352 MiB of managed preparation memory for these installations, scaled down on smaller machines. Use `--prepare-memory-mib 80` for a small single-decoder window or `--prepare-jobs 1` to disable read-ahead. Add `--profile` to see the decoder count, extraction timings and mesh preparation costs. Summed decoder and geometry worker times can exceed elapsed time.

BBN prepares the complete mesh databases up front so viewport changes can read compressed pages without reopening the shapefiles. With `all`, Full preparation follows High. The command reports progress for each level and when it is syncing the finished database. [OpenCPN basemap drawing source](https://opencpn-manuals.github.io/main/api-docs/shapefile__basemap_8cpp_source.html#l00469)

The scale cutoffs follow [OpenCPN's source](https://opencpn-manuals.github.io/main/api-docs/shapefile__basemap_8cpp_source.html#l00193). BBN applies approximately 15% hysteresis and selects the nearest installed coarser resolution when the requested level is missing. The table lists measured archive and extracted source sizes for the [2024.4 release](https://github.com/chartcatalogs/shapefiles/releases/tag/2024.4). The installer reads the current [upstream catalogue](https://raw.githubusercontent.com/chartcatalogs/catalogs/master/OSMSHP_Catalog.xml) rather than pinning an edition.

| Resolution | Display scale denominator | Archive bytes | Extracted source bytes |
| --- | ---: | ---: | ---: |
| Crude | Above 15,000,000 | 1,832,160 | 6,173,810 |
| Low | Above 1,000,000 through 15,000,000 | 4,533,544 | 19,055,695 |
| Medium | Above 300,000 through 1,000,000 | 13,364,844 | 43,919,994 |
| High | Above 10,000 through 300,000 | 137,179,220 | 356,166,261 |
| Full | At most 10,000 | 633,899,372 | 1,892,749,267 |

Allow space for the extracted sources, prepared databases and the archive and staging data in progress. An update also needs room for the currently installed edition. New mesh generations normally use 30°, 5°, 2°, 1° and 0.5° base partitions from Crude through Full. Full can use 0.25° partitions for unusually dense sources, and existing 0.25° Full generations remain usable. Dense partitions subdivide into independently compressed pages with a decoded land-vertex target below 2 MiB. The source manifest and catalogue live under `CACHE/basemap/`. Its `sources/` directory holds validated shapefile families, `prepared/` holds indexed SQLite meshes, and `downloads/` holds interrupted transfers and their metadata. Disposable chart-cache pruning leaves this data installed. Explicit imports and updates reclaim superseded source editions once no preparation is using them. `--basemap-status` reports source, prepared and temporary storage. `--profile` reports preparation phase timings and viewport paging statistics. Basemap workers and Vulkan geometry use the chartplotter's managed resource budgets. The current archives require about 65 MiB for XZ decoding. Installation, including offline recovery of a downloaded archive, defaults to at least 80 MiB of temporary memory. For a smaller explicit preparation budget, import already extracted shapefiles.

The basemap draws underneath nautical charts. Use `--layer basemap-water` or `--layer basemap-land` to inspect either surface. Coastlines follow the land polygon edges and inland water appears through polygon holes. The source represents coastal land and some inland water, including the Great Lakes. Inland coverage varies by level and location. The Full 2024.4 source depicts central Venice’s lagoon as land, so the Venice comparison uses the Lido coastline. Treat all basemap water as unknown depth and use official chart data for navigation. Basemap data © OpenStreetMap contributors, available under the [Open Database License](https://opendatacommons.org/licenses/odbl/1-0/). See the [OpenStreetMap attribution and license notice](https://www.openstreetmap.org/copyright).

### Compare the OSM basemap with OpenCPN

Each comparison uses the same OpenCPN 2024.4 shapefile family and nearly identical projected bounds. BBN is on the left and OpenCPN 5.10.2 is on the right. See the [matched extents and source hashes](https://github.com/bareboat-necessities/bbn-chartplotter/blob/chart-comparisons/osm-basemap/matched-2024.4.json) and the [visual validation procedure](docs/basemap-visual-validation.md).

![Worldwide Crude basemap in BBN and OpenCPN](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/osm-basemap/worldwide-comparison.jpg)

![Helsinki Medium basemap in BBN and OpenCPN](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/osm-basemap/helsinki-comparison.jpg)

[New York Harbor and Melbourne comparisons](https://github.com/bareboat-necessities/bbn-chartplotter/tree/chart-comparisons/osm-basemap). Map data © OpenStreetMap contributors.

## Choose charts and prepare the cache

```sh
# Open a New York Harbor area while its NOAA cells download and prepare in the background.
./build/chartplotter --area=-74.04,40.68,-73.99,40.71

# Reopen the same prepared area with no internet connection.
./build/chartplotter --area=-74.04,40.68,-73.99,40.71 --offline

# Download and open a Boston Harbor cell.
./build/chartplotter --cell US5BOSCD

# Combine a New York Harbor overview with local detail.
./build/chartplotter --cell US4NY1AQ --cell US5NYCBG --cell US5NYCDG

# Import a downloaded exchange-set ZIP, a cell, or a directory of cells.
./build/chartplotter /path/to/NOAA-charts.zip
./build/chartplotter /path/to/US5BOSCD.000
./build/chartplotter /path/to/ENC_ROOT

# Download and preprocess on a machine without a display.
./build/chartplotter --cell US5BOSCD --prepare-only

# Prepare every ENC already in the cache, including cells outside the current view.
./build/chartplotter --prepare-cached --offline

# Open the prepared chart with no network connection.
./build/chartplotter --cell US5BOSCD --offline

# Fetch the latest available edition and updates, then warm its cache.
./build/chartplotter --cell US5BOSCD --refresh --prepare-only
```

`--area` takes west, south, east and north in decimal degrees. The viewer looks up overlapping cell coverage in the NOAA product catalog and starts fitted to that box. Charts appear as they finish preparing, and you can pan or zoom during loading. The catalog and finished cells remain cached if you close the window during preparation. Add `--prepare-only` to cache an area without a desktop, or `--refresh` to fetch a fresh catalog and chart updates. `--refresh` asks the server whether each cached file has changed and downloads only those that have, so unchanged cells keep their prepared meshes. An interrupted cell download or refresh resumes where it stopped on the next run.

`--prepare-cached` verifies existing native ENC meshes and builds any missing or invalid ones in parallel. It covers downloaded NOAA and regional ENC packages as well as previously installed local cells. It needs no view, remote chart index, or display. It can download the IHO portrayal catalogue if needed. Add `--offline` when the catalogue is already cached. Headless preparation uses all available logical CPUs by default. Use `--prepare-jobs COUNT` to set the worker count explicitly, even if it exceeds the number of logical CPUs. The command prints a running count with each completed cell and its result. It exits with an error if any cached source could not be prepared.

Add `--profile` to either bulk preparation command to see the requested worker count, peak simultaneous jobs, and reservation waits that cleared before the report. Summed job elapsed time includes waits inside jobs. Compare it with process CPU time to distinguish worker occupancy from CPU utilization.

`--prepare-cached` includes downloaded German ELWIS and U.S. Army Corps inland ENCs by default. The viewer loads ELWIS automatically in supported German waterways. Enable USACE in **Shift+L** or at startup with `--chart-provider usace`. Each downloaded package is kept in the provider's cache directory. A package with several cells supplies a separate prepared mesh for each cell. The offline viewer can reopen installed inland cells by area or chart ID even if the publisher catalogue or package alias is missing.

Open the viewer with the same cache directory, feature database, and native portrayal settings to reuse these meshes. Pass any custom safety settings and depth shade count to both commands so the viewer can open those meshes immediately. Replace the example values with your settings and include any other custom portrayal flags on both commands.

Catalogue-based preparation stores reusable geographic triangulations for complex valid area fills by source generation. A new safety profile can reuse those positions while running the catalogue rules for its fills, contours, patterns and symbols. The cache still writes a prepared portrayal mesh for each requested profile. Preparation logs report how many area triangulations were generated or reused.

```sh
chartplotter --prepare-cached --offline --safety-depth 8 --safety-contour 10 --depth-shades 4
chartplotter --offline --safety-depth 8 --safety-contour 10 --depth-shades 4
```

A safety setting change through F7 or F8 or a switch between two and four depth shades can require a new portrayal mesh. The viewer can use the existing chart data and feature index to build that mesh and save it for the next time you select those settings. Preparing each shade count once lets later launches reuse either profile. Ordinary ENCs default to two shades and Chart 1 defaults to four. Spelling out the default reuses the same mesh. New chart downloads, updates, and changes to the mesh format can require additional preprocessing.

To download source files for a trip without opening the viewer or preparing meshes, give the center longitude and latitude in decimal degrees and a radius up to 500 nautical miles.

```sh
chartplotter --download-radius=-79.945,40.469,25
```

The command downloads chart packages whose catalogued coverage meets the radius. It checks NOAA and the regional providers that cover the area, including USACE where applicable, and caches relief rasters from ETOPO and USGS 3DEP where available. Relief resolution follows the scale needed to fit the area. Existing downloads are reused. Use `--refresh` to check for chart updates, `--cache-dir DIR` to choose the cache, `--no-relief` for charts alone, or `--chart-provider` to restrict chart providers. With `--offline`, the command checks the selected files using cached catalogues. After downloading, run `--prepare-cached` for ENC meshes or `--prepare-cached-relief` for terrain.

While navigating NOAA charts, the viewer loads ENC cells for the current view and zoom first. It picks every chart of the usage band that suits the display scale, or coarser, and adds finer charts only where they are the only coverage. Online and offline views follow the same rule, and a view has no fixed cell limit. A finer chart replaces coarser ones exactly within its ENC coverage, and areas outside chart coverage show the basemap. The status bar reports charts that are still loading, unavailable or beyond the per-view limit.

The viewer starts with the current screen. It requests broader coverage first,
working outward from the center within a scale band. Charts appear as soon
as they are ready. Panning can reuse a catalog transfer already in progress.
After a short pause the loader drops obsolete requests and prioritizes the
new view.

Once the screen has coverage, nearby charts are queued in expanding rings
within the prefetch radius (200 NM by default). Recent movement favors
charts ahead of a pan and the next scale band in a zoom. The loader can also
prepare a small raster patch near the next screen edge or zoom center.
Read-ahead uses only local data for Brazil. Use
`--prefetch-nm 0` to turn off chart read-ahead. Downloaded packages and
prepared meshes stay on disk for later visits.

The decoded chart cache budgets one eighth of physical memory by default, between 64 MiB and 1 GiB. It gives visible charts priority, followed by nearby charts predicted for the next pan or zoom. Evicted charts reload from disk when you return. The status bar reports when the budget limits chart coverage.

In online mode, dense OpenSeaMap charts can display the visible area from the downloaded pack while the full chart is being prepared. Zooming in requests finer detail and panning beyond that area requests a new page. Only complete charts enter the installed inventory.

The interactive viewport loads prepared mesh tiles that intersect its footprint, with a margin for symbols and short pans. The full cell and exact coverage remain in the inventory. A larger pan or zoom requests a new page, and areas that exceed the memory budget are reported as incomplete. The `ENCPAG13` format keeps source record numbers, visibility metadata, and sounding depths with each tile. The mesh directory and each loaded tile frame are checked independently. Obsolete prepared meshes are rebuilt from locally available ENC sources.

First-time S-57 preparation decodes source records and their topology in bounded groups. Normalized records, intermediate portrayal data, and completed tile chunks spill to disk. The prepared cache is published after its frames and directory are complete. Headless preparation reads the directory to report geometry counts. S-101 uses the installed GDAL driver's source-size admission estimate during decoding, followed by disk-backed portrayal and cache writing.

Launch without `--area`, `--cell`, `--view`, or a local input to restore the last native NOAA view, including zoom, rotation, and tilt. `--offline` reopens its cached cells and prepared meshes. Supplied chart locations override the saved view. Local-only imports and batch snapshots use the supplied inputs.

Use `--rotation DEGREES` for the initial clockwise chart angle and `--tilt DEGREES` for the initial tilt from overhead (0–80°).

Use `--no-relief` to limit tilt to the configured relief threshold and disable relief downloads and preparation. The limit applies to keyboard, mouse, and touch controls, the initial `--tilt`, and restored views. With the default threshold, `--no-relief --tilt 75` starts at 60°. The option works with `--prepare-only`. Combining it with `--prepare-relief` or `--relief-radius` reports an argument error.

The bundled fallback coastline uses generalized land polygons and major islands. Active ENCs draw their own coastline within their coverage. The data is [Natural Earth 1:110m land, v5.1.2](https://github.com/nvkelso/natural-earth-vector/blob/v5.1.2/geojson/ne_110m_land.geojson), which Natural Earth releases into the [public domain](https://www.naturalearthdata.com/about/terms-of-use/).

When the longest edge of the viewport spans at least half the projected world, the normal view shows the world basemap. ENC portrayal resumes at regional zooms. Use the layer inspection keys to inspect ENC layers at any zoom.

### Chart inventory and updates

`chart-inventory.sqlite` keeps NOAA catalogue entries distinct from installed revisions. `InventoryStore` exposes current revisions and R-tree viewport candidates. Validated NOAA and local charts record their source fingerprint, datum and scale metadata, and ENC coverage. Remote records use NOAA coverage polygons when available. Legacy rectangular catalogue entries remain usable offline until refreshed. Selection measures polygon intersections against uncovered space and accounts for holes and separate no-data polygons.

`--refresh` checks NOAA cells encountered during the session. Use `--cell-max-age HOURS` and `--catalogue-max-age HOURS` for age-based checks. Zero disables that policy. Installed archives use conditional HTTP when validators are present. Last attempt, last success, and failure details are recorded beside the cached object. The most recent failure imposes a five-minute retry backoff. `--offline` skips network checks. The previous archive remains usable when the refresh download or preparation fails.

Each installed chart has one authoritative SQLite inventory head. The loader validates the update chain from a private, content-addressed copy of the source, stages its feature index, and flushes the prepared mesh and manifest to disk before committing the new head. A crash before that commit leaves the previous revision active. After commit, offline viewport selection can reopen the published manifest even if the reusable NOAA ZIP alias is absent. Chart handles retain a lease on their exact source generation. The collector keeps active generations, their rollback revisions, and any generation with a live lease. Cached NOAA downloads and existing local files can seed this store.

Inspect the chart lifecycle as newline-delimited JSON with the same `chart-query` binary used for object searches.

```sh
chart-query ~/.cache/bbn-chartplotter/chart-inventory.sqlite inventory installed US5BOSCD
```

Omit the collection and identity to list catalogue and installed entries together. The optional final argument bounds the number of records. Output separates source availability, freshness, ingestion, portrayal, relief, activation, and access. A failed portrayal configuration can coexist with an active generation whose other configurations remain usable. Coverage labels distinguish approximate extents, provider polygons, and chart polygons. Chart polygons include hexadecimal WKB for shells, holes, and explicit exclusions.

The inventory rejects out-of-order transitions. Preparation progresses from queued to running and records its outcome. The validated generation becomes active in the same transaction that swaps the installed head. Process interruption changes abandoned work to a recoverable state on inspection. Cached artifact inspection reports an evicted mesh as invalidated. A successful cache read restores the prepared state. The status index retains at most 64 settled configurations per generation and dimension. Artifact and generation retention follow their own cache policies. Access states are available for providers to report authorization decisions.

## Search chart objects

The default searchable index is `features.sqlite` under the cache directory. Pass `--feature-db` to choose a separate path. The index also works with charts whose meshes are already cached. Searches run independently of chart visibility, scale, and the Vulkan renderer.

```sh
chartplotter --cell US5BOSCD --prepare-only --feature-db boston.sqlite
chart-query boston.sqlite search 'Boston Harbor'
chart-query boston.sqlite nearby -71.04 42.35 10 AnchorageArea
```

Text queries accept an optional feature class. Nearby searches take longitude, latitude, and radius in nautical miles, with an optional S-101 feature class or S-57 acronym. The C++ feature store also supports geographic extent filters and retrieval of the normalized and source attributes and geometry of a specific object. SQLite support can be disabled with `-DBBN_FEATURE_DATABASE=OFF`.

```sh
chart-query boston.sqlite point -71.04 42.35
chart-query boston.sqlite nearest -71.04 42.35 1 --type WRECKS
chart-query boston.sqlite polyline -71.05,42.35 -71.02,42.36
chart-query boston.sqlite polygon -71.06,42.34 -71.02,42.34 -71.02,42.37 -71.06,42.37
chart-query boston.sqlite corridor 0.1 -71.05,42.35 -71.02,42.36 --shallow-metres 4 --all-pages
```

A corridor width is the nautical-mile distance on each side of the route. The C++ `queryNavigation` and `queryNavigationAsync` APIs return exact-predicate matches, charted depth and clearance evidence, and structured coverage and completeness. The query uses a local azimuthal-equidistant projection for each bounded route section. Routes use geodesic samples, and buffered boundaries are approximated at the query's spatial resolution. The metric projection subdivides chart edges in source coordinates with a midpoint tolerance of up to 10 cm and a quarter-degree maximum step. A projection near its antipode, an exceeded subdivision limit, or insufficient projection memory makes the result incomplete. Polygon holes are supported by the C++ API. Nearest searches rank within a supplied radius and report the closest geometry point.

Coverage reports the finest applicable source first, while retaining potentially relevant observations from all intersecting active sources. Each observation keeps its source record and available datum and units. Limits can leave coverage or hazard results incomplete. A route result describes available chart evidence, and an empty match list gives no assurance of navigability.

Point, polyline, polygon and corridor queries page through charts by cell name, breaking ties by source, member and fingerprint. Records within each chart retain their original ordinal order. Preparing the same charts in parallel gives the same pages. Nearest searches still rank matches by distance. Use feature pagination to continue a bounded scan. Reuse a cursor for the same query geometry and filters. If the query scope changes or a dataset activates, discard accumulated pages and start with an empty cursor.


`FeatureStore::dataset(source, member)` reconstructs the full normalized cell from SQLite, including feature, information, and spatial records, typed attributes and source attributes, WKB with sounding depths, associations and roles, conversion provenance, and dataset metadata. Pass a chart's stored source key and, for exchange-set ZIPs, its member key. These keys are available in the C++ search results. SQLite clients can also join the `dataset_link` table to `dataset_record` by dataset and record ordinal to inspect associations.

`FeatureStore::metadata()` reads the cell header and source fingerprint without decoding its records. `FeatureSearchResult::datasetVersion()` provides the same version identity for a search result. Pass that identity to `record()` for one typed record or `resolveLinks()` for its ordered outgoing associations, including spatial orientation and links whose target is missing or ambiguous. `subset()` starts with exact intersections with a WGS 84 extent and includes the linked records in the same cell. A displayed chart pins its dataset version for inspection across refreshes. `FeatureStore::Options::pageCacheKiB` sets the SQLite page cache target per connection.

Keep the original chart files and updates. The next preparation replaces an obsolete BBN feature index with the current format. Run `chartplotter --offline --prepare-cached` to rebuild all installed charts, using the same `--cache-dir` and `--feature-db` paths if customized. Prepare any local files outside the inventory again. Read-only queries and cache pruning require the current format. Prepared meshes are tied to the indexed record order so a chart tap still selects the correct object after a rebuild. See the [storage measurements and reproduction steps](docs/feature-storage.md).

If all charts have been retired, run `--prepare-cached` before `--prune-cache`. Preparation checks the default `features.sqlite` even with no installed cells. Repeat preparation with `--feature-db` for each custom index. An empty inventory can rebuild only an existing index bound to that cache.

### Supporting ENC text notes

Object inspection resolves `TXTDSC` and national-language `NTXTDS` references to the additional text files supplied with an ENC. It shows the referenced filename, availability, and decoded note. In center-crosshair mode, the details panel has **Back** and **More** buttons for reading longer notes. Missing files, ambiguous filename matches, unsupported references, and truncated text are reported explicitly.

Notes are read from the exact source generation of the selected chart, including offline. NOAA exchange-set ZIPs retain the original files. When importing a loose `.000`, keep its supporting `.TXT` files beside it; those files are copied and fingerprinted with the cell and updates. Changing a local note creates a new source generation, and an existing selection retains its original note. UTF-8, BOM-marked UTF-16, and unmarked ISO-8859-1 text are decoded to UTF-8 plain text.

Add `--text` to a geographic `chart-query` command to include the notes as JSON records alongside the usual object results. The cache defaults to the database's parent directory; use `--cache-dir` when the feature database is stored elsewhere.

```sh
chart-query boston.sqlite point -71.04 42.35 --text --cache-dir ~/.cache/chartplotter
```

The default read limit is eight references and 64 KiB of decoded text per object, with explicit truncation indicators. The reusable `readSupportingText()` API accepts tighter limits or up to 32 references and 1 MiB, and accounts for its working and retained memory through the resource manager. References are resolved within the source cell's directory; absolute paths, parent paths, links, and remote URLs are not followed.

## Shaded terrain and sea floor

The Debian package includes a 1.84 MB GEBCO 2026 draft. For harbor relief, press **W** to tilt past 60° or use **Shift+L** and choose **3D terrain exploration**. Both show terrain beneath chart overlays. Choose **3D with chart fills** to preserve opaque chart colors within ENC coverage, or **2D shaded relief** for a planar view. Terrain also works with an empty chart cache. To compare the same area, run either of these commands with cached charts and elevation data.

```sh
chartplotter --offline --area=-73.789,42.603,-73.72,42.67 --tilt 72 --layer relief
chartplotter --offline --area=-73.789,42.603,-73.72,42.67 --tilt 72 --layer nautical
```

To hide nautical overlays while keeping your basemap and terrain settings, use `--relief-nautical off`. This applies in every presentation mode.

For a top-down shaded view or a tilted chart with opaque fills, use the following commands.

```sh
chartplotter --offline --view=-158.7,18.7,-154.3,22.3 --relief-mode shaded
chartplotter --offline --view=-158.7,18.7,-154.3,22.3 --relief-mode 3d
```

The packaged ice-surface grid is sampled every 64 native cells, about 30 km at the equator. Use `--no-relief-auto-download` to keep regional relief cache-only while allowing nautical chart downloads. Use `--offline` to stop network access throughout the viewer. Run `--download-relief-world --relief-resolution medium` for a roughly 7.4 km world grid or use `--relief-resolution full` for the native 15 arc-second grid. The full transfer is 7.47 GB. Repeat the command to resume it. `--relief-cache-status` reports partial and complete-but-unverified downloads. `--refresh` replaces a failed transfer. The viewer discovers newly installed worldwide grids while terrain is active. Coarse views continue to use an appropriate overview tier. The Web Mercator canvas covers latitudes up to approximately 85.05° north and south. [GEBCO 2026 attribution and terms](assets/GEBCO-NOTICE.md)

![The same offline Hawaii view in 2D shaded, 3D nautical, and terrain exploration modes](docs/terrain-hawaii-modes.png)

Workers normalize elevation into cached quadtree tiles. Continuous Distance-Dependent Level of Detail (CDLOD) displaces a shared grid on the GPU. Several detail levels can appear together. Resident parents cover each part of the view while their finer tiles load or upload. [Terrain architecture](docs/terrain-architecture.md)

The terrain can refine from compatible GEBCO, ETOPO, AusBathyTopo and NOAA Coastal Relief Model crops. Copernicus GLO-30 or GLO-90 can refine the land portion of the composed surface. The source cache retains original provider data and metadata, including optional GEBCO Type Identifier files. Areas without a compatible crop retain worldwide terrain. [Regional provider coverage and terms](docs/world-relief-providers.md)

In **3D with chart fills** (`--relief-mode 3d`), exact active ENC coverage retains its ordinary chart colors, shorelines, small islands, drying areas and navigation features. Chart coverage gaps can show regional terrain even within a chart’s bounding rectangle. Terrain heights are visual. Charted soundings, least depths, hazards and safety contours retain their own sources and datums. [Charted depth and terrain datums](docs/relief-datum-boundaries.md)

Vertical exaggeration increases smoothly as you zoom out so mountain ranges, valleys and seabed ridges remain visible. Use the Layers panel to adjust the land and seabed strengths independently. Their default base values are 2 and 12. Lighting, opacity and detail also have separate controls.

```sh
chartplotter --list-relief-providers
chartplotter --relief-provider-info gebco
chartplotter --download-relief-bbox=-74.1,40.5,-73.9,40.7 --relief-providers gebco
chartplotter --offline --prepare-cached-relief --prepare-jobs 8
chartplotter --offline --prepare-relief --view=-74.1,40.5,-73.9,40.7
chartplotter --relief-cache-status
chartplotter --relief-cache-verify
```

Bounding boxes use west, south, east and north in degrees. West greater than east crosses the antimeridian. `--download-relief-radius` and `--relief-radius` take longitude, latitude and nautical miles.

`--prepare-cached-relief` reads previously downloaded rasters, stores compatible regional heightfields independently of chart coverage and warms the worldwide cache. It uses the configured preparation workers and reports built, reused, skipped and failed tiles. A valid regional raster without drawable coverage is reported separately. An unreadable cached source can make preparation fail. `--prepare-relief` without a view uses the same batch path offline. Use `--relief-cache-prune` with `--disk-cache-mib` to trim the normalized cache. Original downloads stay available for offline reuse.

### Terrain examples

The world view and North Atlantic run offline with the GEBCO 2026 grid in the Debian package. Compare the mountain ranges on land with the ridges crossing the ocean floor. All five images are 1200 × 675 Vulkan captures from the Release viewer in **Terrain exploration** mode with the default zoom-dependent exaggeration.

[![World relief with the Andes along western South America, the Himalayas in Asia and the Atlantic and Indian Ocean ridges](docs/terrain-views/globe.jpg)](docs/terrain-views/globe.jpg)

| North Atlantic | Andes and the Peru–Chile Trench |
| --- | --- |
| [![North Atlantic basin between the Americas and western Africa, with the Mid-Atlantic Ridge crossing the sea floor](docs/terrain-views/atlantic.jpg)](docs/terrain-views/atlantic.jpg) | [![High Andes above the narrow coastal shelf and deep trench off Peru and Chile](docs/terrain-views/andes.jpg)](docs/terrain-views/andes.jpg) |
| Follow the Mid-Atlantic Ridge between the continents. | Trace the deep trench parallel to the Andes. |

| Puerto Rico and the Virgin Islands | Island of Hawaiʻi |
| --- | --- |
| [![Island shelves around Puerto Rico and the Virgin Islands with a steep drop into the Caribbean](docs/terrain-views/trench.jpg)](docs/terrain-views/trench.jpg) | [![Volcanic summits and the underwater flanks of the island of Hawaiʻi, with Maui in the distance](docs/terrain-views/hawaii.jpg)](docs/terrain-views/hawaii.jpg) |
| Compare the shallow shelf around the islands with the steep slopes to the south. | Follow the volcanic slopes from the summits down to the Pacific floor. |

Select an image to see it at full size. The Andes, Puerto Rico and Hawaiʻi captures had the medium and full GEBCO grids installed. The same commands work with the bundled grid, with less detail at close range. To add the finer grids, run `chartplotter --download-relief-world --relief-resolution medium` and optionally `chartplotter --download-relief-world --relief-resolution full` while online.

```sh
# World overview
chartplotter --offline --basemap-only --relief-mode exploration --size 1200x675 \
  --view=-179,-67,179,67 --tilt 50

# North Atlantic
chartplotter --offline --basemap-only --relief-mode exploration --size 1200x675 \
  --view=-78,0,-7,49 --tilt 65

# Andes and the Peru–Chile Trench
chartplotter --offline --basemap-only --relief-mode exploration --size 1200x675 \
  --view=-90,-36,-55,-10 --tilt 65

# Puerto Rico and the Virgin Islands
chartplotter --offline --basemap-only --relief-mode exploration --size 1200x675 \
  --view=-69,16,-62,21 --tilt 65

# Island of Hawaiʻi
chartplotter --offline --basemap-only --relief-mode exploration --size 1200x675 \
  --view=-156.4,18.8,-154.45,20.3 --tilt 65
```

Terrain data from the [GEBCO Bathymetric Compilation Group 2026](assets/GEBCO-NOTICE.md). Use the nautical chart for depths, hazards and safety contours. Omit `--basemap-only` and choose `--relief-mode 3d` to display the chart over terrain where you have chart coverage.

[Himalayas, western Pacific and other wide views](docs/terrain-large-area-previews.jpg) · [Hawaiʻi with regional ETOPO refinement](docs/world-relief-hawaii.png) · [Release measurements](docs/terrain-final-software-validation.md#release-check-after-the-cancellation-fix) · [Worldwide visual regression](https://github.com/bareboat-necessities/bbn-chartplotter/actions/workflows/world-relief-visuals.yml)

### Harbor and river charts

Open New York Harbor online once to cache the local charts and elevation. The packaged world draft is too coarse to show harbor channels. NOAA Coastal Relief Models download automatically where available. Repeat with `--offline` after regional detail appears.

```sh
chartplotter --area=-74.07,40.55,-73.99,40.62 --rotation 340 --tilt 76
```

![New York Harbor at 76 degrees in automatic mode, with chart contours, buoys and labels over the seabed](docs/terrain-views/new-york-automatic.png)

The automatic view above uses cached NOAA Northeast relief and 19 ENC cells at 1200 × 800. The five views below isolate **3D relief** with the normal zoom-dependent exaggeration. This hides the entire nautical chart, including mandatory symbols and geographic labels. Turn **Nautical charts** back on for chart information.

To reproduce New York Harbor, run the following command. For the other views, replace the last line with the area, rotation and tilt below each image.

```sh
chartplotter --portrayal native --size 1200x800 --prefetch-nm 0 \
  --layer relief \
  --relief-providers noaa-crm --relief-lod-error 1 \
  --area=-74.07,40.55,-73.99,40.62 --rotation 340 --tilt 76
```

Terrain comes from NOAA NCEI’s [Coastal Relief Model](https://doi.org/10.25921/5ZN5-KN44), Northeast US, Volume 1 (2023), over the [GEBCO 2026](assets/GEBCO-NOTICE.md) global grid. The [capture manifest](docs/terrain-views/relief/manifest.json) records the renderer revision and lighting checks. The [comparison workflow](https://github.com/bareboat-necessities/bbn-chartplotter/actions/workflows/native-portrayal-comparison.yml) also publishes [fresh renders from main](https://github.com/bareboat-necessities/bbn-chartplotter/tree/chart-comparisons/relief) after validating that reversing the light changes the terrain shading.

#### New York Harbor

![Shaded seabed of the Narrows and the Lower Bay channels between Staten Island and Brooklyn](docs/terrain-views/relief/new-york-harbor.png)

The Narrows and the Lower Bay channels between Staten Island and Brooklyn. `--area=-74.07,40.55,-73.99,40.62 --rotation 340 --tilt 76`

#### Boston Harbor

![Channels and shoals around the Boston Harbor islands, with Massachusetts Bay beyond](docs/terrain-views/relief/boston-harbor.png)

President Roads and the harbor islands, looking out to Massachusetts Bay. `--area=-71.03,42.30,-70.94,42.36 --rotation 300 --tilt 76`

#### Bar Harbor

![Shaded ridges of Mount Desert Island above the Porcupine Islands and Frenchman Bay](docs/terrain-views/relief/bar-harbor.png)

The ridges of Mount Desert Island above the Porcupine Islands in Frenchman Bay. `--area=-68.24,44.36,-68.16,44.42 --rotation 0 --tilt 72`

#### Hudson Highlands

![Hills of the Hudson Highlands on both sides of the charted river channel](docs/terrain-views/relief/hudson-highlands.png)

The Hudson River between Storm King, West Point and Breakneck Ridge. `--area=-74.02,41.36,-73.92,41.44 --rotation 0 --tilt 72`

#### Hudson River at Albany

The three frames use the same camera at the Port of Albany. Use `--area=-73.789,42.603,-73.72,42.67 --rotation 0 --tilt 72` and the layer setting below.

| Nautical chart only | Chart over terrain | Relief only |
| --- | --- | --- |
| ![Charted Hudson River at Albany](docs/terrain-views/albany-nautical.png) | ![Channel features over the Hudson River terrain](docs/terrain-views/albany-automatic.png) | ![Hudson River relief without nautical overlays](docs/terrain-views/relief/albany.png) |
| `--layer nautical` | `--layer all` | `--layer relief` |

An inland river can sit above sea level. Where a loaded vector chart identifies water, the terrain uses that boundary even with the nautical layer hidden. It keeps the original elevation values. The river outline depends on the available chart coverage and terrain grid spacing. The color does not indicate a measured depth.

## Chart portrayal

By default, the chartplotter downloads NOAA ENC cells, prepares their vector geometry locally, and draws it with Vulkan. Local S-57 imports use the same renderer. `--offline` opens downloaded cells and prepared charts from the cache.

Enable **NOAA online tiles** in **Shift+L** or start with `--portrayal noaa` to opt into rendered images from the [NOAA ENC Viewer](https://nauticalcharts.noaa.gov/data/gis-data-and-services.html#enc-display-services). The chartplotter requests these images after the view settles, overlays them on the vector chart, and caches them by extent and pixel dimensions. Each image extends a quarter of the view beyond every edge at the view's exact scale, so pans within that margin need no new request. NOAA's S-52 symbols and text depend on scale, so a zoom requests a new image. With `--offline --portrayal noaa`, a cached image can be reopened with the same view and window size.

Use `--prepare-only --portrayal noaa --size 1280x800` to cache the first official view without opening a window. Open later with the same chart selection and size to reuse it.

The native renderer uses the S-101 portrayal engine in `src/portrayal`. The signed IHO S-101 2.1.0 catalogue is downloaded and its hash verified on first use. The first use also compiles the catalogue's Lua rules to bytecode and stores them, with its patterns and palettes, in a prepared bundle in the cache. Later runs read the bundle and do not open the catalogue ZIP again. Pass `--catalogue /path/to/Signed101_PC_2.1.0.zip` to prepare with a local copy. Once the default catalogue and charts are cached, native views run offline. Selecting explicit native portrayal or custom portrayal settings requires the catalogue.

To make the one catalogue download and all preparation happen up front, run:

```sh
./build/chartplotter --prepare-catalogue
```

It downloads the catalogue if needed, compiles its rules and builds the symbol atlas for every palette, then exits. After that, portrayal needs no network access, for any palette. Add `--offline` to prepare from a catalogue already in the cache, or `--catalogue FILE` to prepare from a local copy.

| Setting | Effect |
| --- | --- |
| `--palette day\|dusk\|night` | Select the initial IHO palette. Press `P` to change it while the chart is open. |
| `--symbols traditional\|simplified` | Select buoy and beacon artwork. Traditional is the default. |
| `--label-scale PERCENT` | Bring chart text in at closer zoom levels. Defaults to 100. Use 50 for half the normal scale denominator or 0 to hide atlas text. |
| `--declutter standard\|overview\|full` | Set the vector chart visibility mode. Press `D` to cycle modes while the chart is open. |
| `--symbol-density PERCENT` | Adjust the scale at which optional symbols become eligible. Range 25–200, default 100. |
| `--sounding-density PERCENT` | Adjust the selection density of original vector soundings. Range 25–200, default 100. |
| `--soundings on\|off` | Show depth soundings. Defaults to on. |
| `--sounding-units meters\|feet\|fathoms` | Set the units for vector chart depth labels. Press `U` to cycle units while the chart is open. Safety thresholds remain in metres. |
| `--layer NAME` | Use `relief` for terrain alone, `nautical` for charts alone, `all` for every layer, or select an individual layer listed by `chartplotter --help`. |
| `--boundaries symbolized\|plain` | Select the area boundary style. |
| `--safety-depth M` and `--safety-contour M` | Set the sounding and contour thresholds. |
| `--shallow-contour M`, `--deep-contour M` and `--depth-shades 2\|4` | Set the depth shading. |
| `--shallow-pattern on\|off`, `--contour-labels on\|off` and `--data-quality on\|off` | Select chart overlays. |
| `--shallow-water-dangers on\|off` | Use isolated-danger symbols for hazards in shallow water. |
| `--date-range YYYY-MM-DD,YYYY-MM-DD` | Show date-dependent features active in the inclusive range. |

Standard is the default. It prioritizes safety portrayal and reduces optional nautical detail as you zoom out. Overview generalizes optional details further. Full relaxes these optional scale limits for inspection while retaining encoded and catalogue scale restrictions. All modes use the same prepared meshes. Press `F9` for visibility counts and reasons near the pointer. Use `chart-query` to find underlying objects that the current view suppresses. Raster charts retain the original embedded artwork. [Scale-dependent portrayal policy](docs/scale-dependent-portrayal.md)

For a local symbology fixture, open the IHO [corrected S-57 ECDIS Chart 1 archive](https://iho.int/en/encwg7-2022-0), or select one cell from it. Chart 1 uses its own default safety settings and traditional symbols. Use `--date-range 2014-08-27,2014-08-27` with the display panel and `--shallow-water-dangers on` with the topmarks panel when checking the IHO examples.

In the native viewer, press **F7** for the safety contour or **F8** for the safety depth. Enter a value in metres and press **Enter** to request it or **Esc** to dismiss the editor. The viewer stages replacement portrayals for the selected charts and activates them together. The expanded status bar reports the requested settings, active generation, preparation progress or failure, and effective depth and contour values. Press **F9** to print the individual chart values and any preparation failures.

Each cell selects the requested contour or its next deeper encoded contour, following [IHO S-52 §3.2.2](https://iho.int/uploads/user/pubs/standards/s-52/S-52%20Edition%206.1.1%20-%20June%202015.pdf#page=40) and [IHO S-98 §11.6.1](https://iho.int/uploads/user/pubs/standards/S-98/S-98%20Ed%203.0.0_FINAL.pdf#page=29). If neither contour is encoded, the cell reports its contour as unavailable and uses the requested threshold in the existing depth-area rules. Sounding emphasis uses the independently configured safety depth. The generation includes shallow and deep contours, depth shading and patterns, shallow-water dangers, and the other compile-time portrayal inputs. Palette and sounding display units use their immediate viewer controls. Apply layer changes in the Layers panel.

Preparation holds one finite viewport selection while the camera remains usable. Movement can temporarily leave part of the view waiting for coverage. After activation, newly visible cells load under the effective generation. A newer safety request cancels its predecessor. If a required cell fails validation or the old and new sets exceed the decoded chart budget, the previous generation stays active. Re-enter the requested value to retry a failed change. The `enc-pages-13` mesh cache stores the selected contour alongside the requested contour and sounding threshold. Cold preparations replay the existing normalized records and rebuild complete affected meshes because the current mesh format bakes conditional symbology into tiles. Subsequent visits to an already prepared profile can reopen its cached pages and reuse the existing feature generation and atlas.

Keep `.001`, `.002` and other update files beside their `.000` base cell when importing extracted data. GDAL applies available updates during preprocessing. Select cell IDs from the [NOAA individual ENC list](https://charts.noaa.gov/ENCs/ENCsIndv.shtml) or download a ZIP from the [regional download page](https://charts.noaa.gov/ENCs/ENCs.shtml). NOAA publishes the [ENC User Agreement](https://charts.noaa.gov/ENCs/ENC_Agreement.shtml).

Open an unencrypted S-101 cell with `chartplotter FILE.000` using a GDAL build with the S101 vector driver (GDAL 3.14 or newer). Debian 13's packaged GDAL supports S-57. S-101 display uses the native catalogue. Native S-101 testing on Debian Trixie uses synthetic normalized records because its GDAL package does not include the S101 driver. [GDAL S-101 driver](https://gdal.org/en/latest/drivers/vector/s101.html)

Interactive local files, directories and exchange-set ZIPs use viewport-based paging. The loader discovers their member coverage, then prepares and activates cells in view and a small set of predicted neighboring cells. ZIP members reopen from their individual prepared meshes. Discovery holds inventory metadata rather than each member's chart mesh. With `--offline`, local collections use the same view and pan/zoom selection without contacting NOAA.

Use `1` through `6` to inspect areas, contours and boundaries, symbols and labels, soundings, ENC coverage, or the world coastline. Hold `Shift` with a layer key to toggle it independently. Press `0` to restore the normal view. Layer inspection uses the chart's current rotation, tilt, and scale.

## Dynamic overlays and coordinates

`chartplotter --overlay-demo` runs an offline demonstration with simulated ownship, targets, waypoints, a route and two moving range rings. Rotate with Q and E, tilt with W and S, and click an object to print its ID. A fixed-frame run such as `chartplotter --overlay-demo --rotation 32 --tilt 72 --frames 6 --snapshot demo.png` can capture the demonstration.

`chartplotter --overlay-benchmark --frames 60` measures four independent updates against 1,000 simulated AIS targets, a 100,000-point track, routes and a raster. Each phase warms both Vulkan frame buffers before measuring an ownship move, a single AIS move, new raster pixels or a camera pan. Output includes CPU update and projection timings, frame time, rebuilt meshes and vertices, uploaded bytes, draw calls, chart and relief uploads, resource-limited overlays and peak managed memory.

Use `Renderer::applyOverlayBatch` on the render thread to add, move or remove overlays by ID. The overlay pass supports points, heading symbols, lines, polygons with holes, geographic rings and arcs, geographic text, screen annotations, four-corner raster images and WGS 84 feature WKB highlights. `pickOverlays` uses SDL logical pixels in the last drawn view. Safety-critical overlays reserve collision space and paint above ordinary overlays and relief.

Construct `ChartCoordinates` from the same view, logical window size and framebuffer size used by the renderer. Its screen coordinates have a top-left origin. `geoAtScreen` intersects the chart plane. Distance, bearing and range rings use WGS 84 ellipsoidal geodesics.

Overlay vertices use persistent buffers per frame in flight. The renderer batches adjacent draws that share a texture and retains raster images until their last Vulkan submission completes. Object updates rebuild and upload affected slots. At constant scale, rotation and tilt, a pan translates eligible planar overlays without re-uploading their geometry. The Vulkan regression measures upload counters while moving a symbol over a steep terrain view. Terrain placement can use the sea-level plane, sampled terrain elevation or an explicit elevation. Overlays paint above the scene under all three policies.

## Performance controls

On Raspberry Pi, the CPU and GPU share physical memory. A **relief tile waiting for CPU memory** means the viewer deferred work within its configured budgets. It keeps available coarser terrain and retries automatically. Use `--profile` to see whether height tiles or regional downloads are waiting, together with current and maximum managed memory. If this happens often, try `--prefetch-nm 0 --prepare-jobs 2` to reduce background work and concurrent preparation. Keep the cache so downloaded data stays available.

| Option | Effect |
| --- | --- |
| `--msaa 1\|2\|4` | Limit Vulkan multisampling. The automatic setting uses up to 4 samples for the chart and 1 for steep relief. Set 4 explicitly to retain multisampling in relief. Atlas glyph filtering also works with 1 sample. |
| `--gpu-cache-mib MIB` | Target size of the Vulkan geometry cache. Defaults to 128 MiB. Geometry needed by the current view or in-flight frames can exceed the target. |
| `--chart-cache-mib MIB` | Decoded chart memory budget for viewport loading. Defaults to one eighth of physical memory, clamped to 64–1,024 MiB. Visible charts take precedence over predicted pan and zoom targets. Explicitly pinned NOAA cells stay loaded. |
| `--prepare-memory-mib MIB` | Budget for concurrent chart preparation reservations. The viewer uses 32–192 MiB. With automatic CPU and preparation budgets, enabling Peru or OpenSeaMap sets a 144 MiB minimum for one decoder and its metadata. High and Full basemap installation can use up to 352 MiB. |
| `--managed-cpu-mib MIB` | Combined estimated chart residency and preparation budget. Temporary allocations retain headroom inside the total. |
| `--gpu-memory-mib MIB` | Total budget for tracked Vulkan allocations. Defaults to the geometry cache target plus 256 MiB for attachments, staging and textures. Allocations stay charged until their owning GPU work retires. |
| `--disk-cache-mib MIB` | Quota for disposable chart meshes and raster tiles. Defaults to 2,048 MiB. Eviction skips locked meshes and preserves downloaded chart and relief data, normalized terrain, and installed chart generations. |
| `--present fifo\|mailbox` | Choose Vulkan presentation. The default, `fifo`, shows every frame in order at the display's refresh. `mailbox` shows the newest finished frame at each refresh, which can reduce the lag while dragging but renders frames that are never shown. Falls back to `fifo` when the display does not support it. |
| `--download-jobs COUNT` | Concurrent chart package downloads across providers, from 1 to 8. Defaults to 4. The download queue gives priority to the visible area. |
| `--prepare-jobs COUNT` | Set the headless worker count (1–64), or lower the viewer's worker count. Headless preparation uses all available logical CPUs by default. The viewer leaves one logical CPU free when possible. The memory budget can still limit simultaneous jobs. |
| `--prefetch-nm RADIUS` | Radius for nearby vector chart, raster chart, and relief downloads. Defaults to 200 NM. Set 0 to fetch only the visible area. |
| `--profile` | Report the preparation worker count, average and slowest Vulkan frame times and draw counts, peak geometry, staging and multisample allocations, and the device wait time at shutdown. Reports GPU render time when the queue supports timestamps. |

F9 reports managed CPU, temporary preparation and Vulkan bytes, and process RSS on Linux. S-57 preparation reserves a working set per job, and the cached viewport reserves geometry for the tiles it loads. Vulkan reservations use allocation requirements. Process RSS also includes library, driver and other application allocations. A topology group or visible page can exceed its working budget. The chart status reports incomplete coverage, and a frame requested for batch export fails if it cannot include essential chart geometry.

For example, to benchmark a cached area at a fixed window size:

```sh
chartplotter --offline --cell US5BOSCD --size 1280x800 --frames 120 --profile
```

HTTP compression is requested whenever the server supports it. NOAA ENC ZIP archives already contain compressed data.

Chart sources and prepared data are stored under `$XDG_CACHE_HOME/chartplotter` or `~/.cache/chartplotter`. Use `--cache-dir DIR` to choose a location. Keep the same directory when reopening a chart offline. Use `--size WIDTHxHEIGHT` to set the initial window size.

## PNG snapshots

`--snapshot` writes a PNG of the fitted Vulkan view after chart loading finishes and then exits. For example, render an overview cell directly from its S-57 vectors:

```sh
./build/chartplotter --cell US1GLBCF --portrayal native --size 1600x1000 --snapshot US1GLBCF.png
```

Use `--view WEST,SOUTH,EAST,NORTH` with explicit cells or imports to frame a controlled comparison without the normal fit margin. The snapshot log reports the axis-aligned EPSG:3857 bounds of the visible chart. With mismatched aspect ratios the viewer expands the footprint to fit the requested area.

Use `xvfb-run -a` on a machine without a desktop. The [NOAA US1 overview renders workflow](.github/workflows/noaa-us1-render.yml) reads NOAA’s individual ENC catalog on each run and renders every listed `US1*` ZIP. Its artifact contains a PNG per cell, a contact sheet, and the source catalog metadata. NOAA’s canceled cells are listed as historical and grouped under `withdrawn/`.

## Compare scale-dependent portrayal

These views use identical NOAA cells, camera settings, and OSM basemap data. At 4,610 ground m/px, Standard suppresses local aids and labels while retaining catalogue isolated-danger marks. At 10 ground m/px, more aids and original depth observations appear. [Comparison captures and measurements](https://github.com/bareboat-necessities/bbn-chartplotter/tree/chart-comparisons/scale-portrayal) · [Validation and benchmarks](docs/scale-portrayal-validation.md)

![New York and the US East Coast at 4,610 ground metres per pixel before and after decluttering](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/scale-portrayal/new-york-4610-mpp-comparison.png)

![New York Harbor at 10 ground metres per pixel before and after decluttering](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/scale-portrayal/new-york-10-mpp-comparison.png)

[Gulf of Mexico comparison](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/scale-portrayal/gulf-4610-mpp-comparison.png) · [Matched New York Harbor OpenCPN reference](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/scale-portrayal/new-york-10-mpp-opencpn-comparison.png)

## Compare native and NOAA portrayal

The [native portrayal comparison workflow](https://github.com/bareboat-necessities/bbn-chartplotter/actions/workflows/native-portrayal-comparison.yml) rerenders the three views after each push to `main` and refreshes the images here after the render checks pass. Each comparison frames the same area at the same resolution, with the native Vulkan render on the left and NOAA's S-52 ENC Viewer image on the right. The [source manifest](https://github.com/bareboat-necessities/bbn-chartplotter/blob/chart-comparisons/manifest.json) records the view extents, data sources, and code revision. Workflow artifacts also include both original images and IHO Chart 1 snapshots.

The native renderer places encoded channel, anchorage, lighthouse, island and bridge names across the active cells in screen space. It tries nearby positions when labels collide with navigation marks or soundings and applies source `SCAMIN` limits to chart geometry and symbols. Long fairways can repeat their names along the channel. Press `F9` for counts by suppression reason and details near the pointer. Colour values, light-circle dimensions, symbol artwork and label placement can differ between the two portrayal catalogues.

### Boston Outer Harbor

![Boston Outer Harbor, native Vulkan and NOAA ENC Viewer](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/noaa/boston-outer-harbor-comparison.png)

### New York Harbor

![New York Harbor, native Vulkan and NOAA ENC Viewer](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/noaa/new-york-harbor-comparison.png)

### Golden Gate

![Golden Gate, native Vulkan and NOAA ENC Viewer](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/noaa/golden-gate-comparison.png)

## Compare Inland ENC portrayal

The native Vulkan panel is on the left. Each publisher panel uses the same north-up EPSG:3857 extent and 1200 × 800 pixels. The USACE reference is the agency's IENCCloud GIS map. The ELWIS reference is the WSV Inland ENC WMS visualization. Display rules, data editions, and coverage shown by the services can differ. The [inland comparison manifest](https://github.com/bareboat-necessities/bbn-chartplotter/blob/chart-comparisons/inland/manifest.json) records exact extents, native cell editions, source requests, and checksums. The [comparison workflow](.github/workflows/native-portrayal-comparison.yml) refreshes these views and archives both original panels.

### USACE Inland ENC

#### Allegheny River near Harmar

![Allegheny River near Harmar, native Vulkan and USACE IENCCloud GIS map](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/inland/usace/allegheny-harmar-comparison.png)

#### Monongahela River at Braddock

![Monongahela River at Braddock, native Vulkan and USACE IENCCloud GIS map](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/inland/usace/monongahela-braddock-comparison.png)

Reference imagery from the [USACE IENCCloud GIS service](https://doi.org/10.21949/1528017), credited to USACE, US Army Geospatial Center, US Coast Guard, and IIC Technologies.

### ELWIS Inland ENC

#### Lahn River at Lahnstein

![Lahn River at Lahnstein, native Vulkan and WSV Inland ENC WMS](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/inland/elwis/lahn-lahnstein-comparison.png)

#### Peene River at Anklam

![Peene River at Anklam, native Vulkan and WSV Inland ENC WMS](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/inland/elwis/peene-anklam-comparison.png)

Reference imagery from the [WSV Inland ENC WMS](https://via.bund.de/wsv/ienc/wms?service=WMS&request=GetCapabilities), licensed under [Data Licence Germany Zero 2.0](https://www.govdata.de/dl-de/zero-2-0).

## Compare Brazil and Peru raster charts

Generate four same-area, north-up 1200 × 800 comparisons with
[`tools/compare_raster_portrayal.py`](tools/compare_raster_portrayal.py).
Brazil compares Baía de Guanabara (1501) and Porto de Santos, north (1712),
against the [official DHN/CHM WMS](https://idem.marinha.mil.br/geoserver/carta_nautica/wms?service=WMS&request=GetCapabilities).
Peru compares Puerto del Callao (2235) and Bahía Ancón (2231) against
independent GDAL renders of the [official DIHIDRONAV KAP files](https://www.dhn.mil.pe/portal/cartas-raster).

```sh
sudo apt install curl gdal-bin libarchive-tools python3-pil xvfb
xvfb-run -a python3 tools/compare_raster_portrayal.py build/chartplotter \
  "$HOME/bbn-raster-comparisons" --cache-dir "$HOME/.cache/bbn-raster-comparisons"
```

Use `--provider brasil` or `--provider peru` to run one source. The
manifest records both extents, publisher attribution, chart editions and
image checksums. The publisher terms restrict commercial reuse. The script
writes comparison images to a private directory for local review.

## Export a vector PDF

`chart-pdf` draws an S-57 chart with the same S-101 portrayal as vector PDF pages. Get the latest PDFs generated from the corrected IHO ECDIS Chart 1 exchange set.

| Download | Contents |
| --- | --- |
| [S-57 Chart 1 composite](https://github.com/bareboat-necessities/bbn-chartplotter/releases/download/chart-pdfs/s57-chart-1.pdf) | All 14 cells on one sheet. |
| [ECDIS Chart 1 plot booklet](https://github.com/bareboat-necessities/bbn-chartplotter/releases/download/chart-pdfs/ecdis-chart-1.pdf) | The 14 numbered reference plots, the buoyage-directions detail, and the Day, Dusk, and Night colour tests. |
| [Compass rose and datum examples](https://github.com/bareboat-necessities/bbn-chartplotter/releases/download/chart-pdfs/chart-no-1-furniture.pdf) | A NOAA B70/H20 reference sheet and a paper-layout chart using encoded S-57 data. |
| [Paper chart additions](https://github.com/bareboat-necessities/bbn-chartplotter/releases/download/chart-pdfs/chart-no-1-paper-additions.pdf) | Geographic border and scale, magnetic variation lines, tide tables, marina services and caution notes. |
| [ENC portrayal additions](https://github.com/bareboat-necessities/bbn-chartplotter/releases/download/chart-pdfs/chart-no-1-enc-additions.pdf) | Depth and seabed quality, grouped sector lights, fog and virtual AIS aids, and IALA A/B lateral marks. |
| [Individual PDF plots and manifest](https://github.com/bareboat-necessities/bbn-chartplotter/releases/download/chart-pdfs/chart-1-pdfs.zip) | Individual ECDIS plots, the composite and both additions booklets, plus source metadata and plot settings. |

The [Render ECDIS Chart 1 PDFs workflow](.github/workflows/render-chart1.yml) uploads the PDFs, PNGs and review report as the `ecdis-chart1-review` artifact on every run. After each successful render on `main`, it refreshes these files in the [Chart 1 PDF release](https://github.com/bareboat-necessities/bbn-chartplotter/releases/tag/chart-pdfs), which records the renderer commit and links to the run.

```sh
./build/chart-pdf --pdf chart-1.pdf
./build/chart-pdf --panel AA5C1HIO --pdf depths-and-currents.pdf
./build/chart-pdf --cell US5BOSCD --pdf-layout paper --pdf boston-paper.pdf
./build/chart-pdf --pdf-layout furniture-reference --pdf compass-and-datums.pdf
```

Without a source, `chart-pdf` uses the full IHO ECDIS Chart 1. Select one Chart 1 cell with `--panel ID` and list them with `--list-panels`, or export a NOAA cell with `--cell`, a local S-57 file with `--enc` or a remote single-cell ZIP with `--url`. The exporter fits the selected chart to one page, or prints it at `--pdf-scale N`, and draws vector chart geometry, the original S-101 SVG symbols and the chart text. It accepts the settings listed under [Chart portrayal](#chart-portrayal) except the plotter's layer, label-scale, and sounding controls, and `--prepare-catalogue` and `--catalogue FILE` work as they do for the plotter. Chart 1 defaults to traditional symbols, symbolized boundaries, four shades, an 8 m safety depth, and a 10 m safety contour. Geographic ENCs default to simplified symbols, plain boundaries, two shades, and a 30 m safety depth and safety contour. It shares `$XDG_CACHE_HOME/chartplotter` with the plotter, so a catalogue prepared by either program serves both. Add `--offline` to export using previously downloaded sources and catalogue files. Export works without a desktop session.

The paper layout adds geographic grid lines, coordinate ticks, a border scale, the compass rose, datum notes, and a depth conversion table. It draws paper-style isogonic lines where the source encodes magnetic variation curves. The compass rose uses encoded variation at its reference year, along with annual change when supplied. When the chart has several distinct magnetic point values, pass `--pdf-magnetic-point LAT,LON` to use the nearest encoded point. The sidebar identifies its actual position. The standalone reference PDF draws the H20 tidal datum diagram and works offline without chart downloads.

Add `--pdf-tables` to append tide-stream panels, small-craft service tables and caution notes when the source cell supplies data. Add `--pdf-tide-stations stations.csv` for station levels from a separate station source. The UTF-8 CSV needs the header `station,latitude,longitude,datum,units,mhhw,mhw,mlw`. Use signed decimal coordinates, metres (`m`) or feet (`ft`), and leave unavailable heights blank. The release examples use illustrative station data.

### Render the Chart 1 acceptance plots

```sh
sudo apt install curl poppler-utils python3-gdal python3-pil
python3 tools/render_chart1.py build/chart-pdf chart1-review
```

The script pins the 2022 corrected exchange set. It renders the 14 numbered plots at 1:60,000 for the overview and 1:14,000 for the details. It also exports a supplementary 1:5,000 buoyage-direction plot, the full composite, the three palettes of the colour test diagram, and the paper and ENC additions built from the fixtures in `tests/pdf`. Each case has a scalable PDF, a 120 DPI PNG, source settings and a log, and `downloads/` holds the release files.

For side-by-side review, pass `--reference-dir DIR` with reference PNGs named `plot-01.png` through `plot-14.png`, plus `colour-day.png` and `colour-dusk.png` when available. An optional `references.tsv` can record each image's source and edition. [IHO S-64 §4.9.2](https://iho.int/uploads/user/pubs/standards/s-64/S-64%20Ed%203.0.3_EN_Clean_Final.pdf#page=220) describes comparison to the S-52 Part I §16.2 plots. Match reference plots by cell and symbol style and account for revised source features and S-101 artwork. The report records the reference and renderer provenance and leaves the visual judgment to the reviewer.

## Source layout

| Directory | Contents |
| --- | --- |
| `src/app` | The `chartplotter` executable: command line, SDL window and event loop, and the background chart and NOAA image loaders. |
| `src/ui` | Touch and keyboard input, chart piano, Layers picker, crosshair, object details, attribution and the on-screen UI layer. |
| `src/core` | Shared chart, tile, view and raster types, Web Mercator helpers and view navigation. |
| `src/cache` | Bounded file reads, atomic writes, file locks, source fingerprints and refresh timing. Each module owns its cache layout and eviction policy. |
| `src/charts` | Chart loading, selection and residency, the prepared mesh cache, coastline and optional SQLite feature store. |
| `src/enc` | S-57 and S-101 ingest, normalized feature model, and compilation to chart tiles. |
| `src/portrayal` | S-101 catalogue rules, the merged ECDIS Chart 1 scene, palettes, patterns and symbol atlases. |
| `src/pdf` | The `chart-pdf` executable and vector PDF export: chart pages, the paper layout with graticule, compass rose, isogonic lines and datum notes, tide and service tables, caution notes and the prepared scene cache. |
| `src/downloader` | HTTPS downloads with resume, conditional refresh and cancellation; the NOAA cell, catalog and ENC Viewer image, IHO catalogue and relief raster requests; ENC ZIP checks and extraction; and the ENC source cache. |
| `src/noaa` | NOAA cell identifiers, the product catalog and its cell selection, and the NOAA ENC Viewer image cache. |
| `src/relief` | Regional raster acquisition, source validation, and vertical datum metadata. |
| `src/terrain` | Elevation sampling, normalization, persistent storage and CDLOD streaming. |
| `src/render` | Shared screen-space annotation placement and Vulkan rendering of chart layers, relief and NOAA images. |
| `src/util` | GDAL driver registration, the preparation worker pool, PNG snapshots and hashing. |
| `shaders` | GLSL shaders, compiled to SPIR-V and embedded in the executable. |
| `tests` | Unit tests run by `ctest`, the Vulkan and navigation checks run in CI, and in `tests/pdf` the S-57 fixtures for the PDF additions. |
| `tools` | Scripts for the NOAA US1 renders, the portrayal comparisons, the relief views and the Chart 1 PDF renders. |

Includes are written relative to `src`, for example `#include "enc/catalogue.hpp"`.

## How it works

Ingest reads the base cell and updates into a feature model with typed S-101-aligned attributes, source identifiers, geographic geometry, associations and datum metadata. S-57 attributes and conversion provenance are retained. The portrayal stage compiles the model into scale-aware area, contour, symbol and sounding layers. The renderer culls the selected chart layers, lays out the active cells’ labels and point symbols in screen space, uploads visible geometry as needed and redraws on demand. The mesh cache is keyed by the source data, atlas and portrayal settings.

Native views include encoded island and waterway names, light characteristics, fog signal marks and codes, channel and route line styles, quality overlays and isolated-danger symbols. Vulkan multisampling smooths light circles and other narrow geometry on supported devices. A cached official NOAA view remains available through the NOAA portrayal mode. Use an approved navigation system for navigation.

## License

Copyright (c) 2026 Mikhail Grushinskiy.

BBN Chartplotter is free software. You may redistribute it and modify it under the terms of the GNU General Public License as published by the Free Software Foundation, either version 3 or, at your option, any later version (`GPL-3.0-or-later`).

This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY, including the implied warranties of MERCHANTABILITY and FITNESS FOR A PARTICULAR PURPOSE. See the [GNU General Public License](COPYING) for details.

The Debian package installs the full license at `/usr/share/doc/bbn-chartplotter/COPYING`. Third-party software and data retain their own licenses and notices.
