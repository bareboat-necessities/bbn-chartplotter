# Chart selection, activation and residency

What the plotter draws depends only on the view, the settings, catalog coverage, source editions and loading state. Navigation history, the memory budget and the order in which charts finish loading do not change it. The code is in `src/charts/chart_plan.{hpp,cpp}`. The background loader (`src/app/background_loader.cpp`) and the main loop (`src/app/main.cpp`) drive it.

## Five sets of charts

| Set | Meaning | Owner |
| --- | --- | --- |
| Desired | Charts the current view needs, chosen from catalog coverage | `selectCoverage`, published by the loader as `DesiredCharts` |
| Active | Charts the renderer draws, in paint order | `ChartActivation::plan()` → `Renderer::setActiveCharts` |
| Resident | Decoded charts in memory | `ResidentChartCache` (loader) and the main loop's chart list |
| On disk | Downloaded ZIPs and prepared meshes | `src/charts/cache*`, unchanged |
| Relief sources | ENC sources relief may use | `EncReliefSources` (`src/relief/relief_loader.hpp`) |

A resident chart is drawn only when the active plan includes it.

## Desired charts

`noaaViewport` maps the display scale to a usage band. `selectCoverage` then applies one rule online and offline:

1. The target band is the display band, or the coarsest usable band in view if every chart there is finer.
2. Every usable chart of the target band or coarser that overlaps the view is desired.
3. Finer usable charts are added, nearest the target band first, where they cover a gap of at least 64 square screen pixels that the charts already chosen leave. The threshold follows the view's tilt, because a tilted view squeezes the ground vertically, and charts that overlap each other count their shared area once.
4. A chart that would cover a remaining gap but cannot be loaded is listed as unavailable. Offline, a chart without a cached ZIP cannot be loaded. Online, neither can a chart that failed recently.

There is no fixed per-view count. More than `maxViewportCharts` (512) charts drops the finest first and marks the view truncated. Prefetch (`--prefetch-nm`, including 0) only adds nearby charts and never limits the view's own charts. Catalog rectangles are used only for this candidate search. Composition uses each chart's exact coverage.

## The active plan

Each settled view selection starts a new generation. `ChartActivation` combines the newest desired set with the resident charts:

- **Paint order, bottom first:** fallbacks, then fill charts (finer than the target band, finest at the bottom), then preferred charts (target band or coarser, coarse to fine). Ties go to compilation scale, name, source path, archive index and fingerprint, never to arrival order. Explicitly requested cells (`--cell` in an interactive session) are always preferred.
- **Exact coverage:** every chart draws its opaque coverage fill first (tile order `coverageTileOrder`: M_COVR data coverage less no-data areas). A chart therefore replaces the charts below it exactly within its coverage. Holes show the chart beneath, and places no chart covers show the background. `chartAt` gives the chart shown at a point.
- **Pending and missing:** a desired chart that is not resident is pending. It is missing if loading failed in this generation, or if it was unavailable when selected. A failure from an older generation is retried. `settled()` means nothing is pending; `complete()` also needs no missing chart and no truncation. The window title shows "Loading charts", "N chart(s) unavailable" and "Chart coverage limited" accordingly.
- **Fallbacks:** while a new generation has pending or missing charts, charts of the previous plan that are still resident and overlap the new view stay beneath it. They are dropped once no desired chart is pending or missing.
- **Late results:** a chart loaded for an older generation becomes resident. It becomes active only if the current generation wants it.

Without a desired set, every resident chart is active, coarse to fine as before. This covers local files and exchange sets, `--cell` without a catalog to follow, `--view`/`--area` batch renders (`--frames`, `--snapshot`) and `--prepare-only`. Explicit inputs are never hidden.

The main loop calls `ChartActivation::update` and `Renderer::setActiveCharts` whenever charts arrive or retire, a desired set arrives or a failure is reported. The renderer drops its cached tile selection whenever the active list changes, and reselects tiles whenever the view changes, so zooming and panning update visibility without any load or eviction.

SCAMIN (`Tile::maxMetersPerPixel`) only hides features within active charts (`ViewFootprint::showsAtScale`) and never decides activation. Tile culling uses the exact rotated or tilted footprint and the three world copies near the view, so charts across the antimeridian draw once each.

## Residency

`ResidentChartCache` keeps pinned cells, the current and previous views' charts and the newest desired set. It then retires the least recently shown charts while memory exceeds the budget (an eighth of physical memory, 64 MiB to 1 GiB). Retiring a chart never changes the current view's plan, because those charts are protected. When the loader selects the same view again after failures, it calls `reselect`, which keeps the previous view protected; only a new view moves the current charts to the previous slot. A retired chart that becomes desired again is pending until it reloads from the disk cache.

## Relief

`EncReliefSources` holds every ENC source decoded in the session, keyed by name, path and archive index. A new edition replaces the old entry. Relief uses these sources whether or not the 2D chart is active or resident. Reloading a chart with the same source leaves the relief inputs unchanged, so relief data is not prepared again.

## Tests

`tests/chart_plan_tests.cpp` (`ctest --test-dir build -R chart-plan-tests`, 15 s timeout) runs headless with no network, using synthetic catalogs and charts. It drives selection, desired sets, activation, residency and the renderer's tile visit. The cases cover history (A), residency (B) and arrival-order independence (C); mixed scales online and offline (D); exact coverage with holes, SCAMIN, the antimeridian and rotated footprints (E); 40 required cells with prefetch on and off, and truncation (F); late and failed results (G); relief sources (H); and explicit, local and batch inputs (I).
