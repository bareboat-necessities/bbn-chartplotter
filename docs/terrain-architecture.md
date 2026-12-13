# Chart canvas terrain

The terrain surface uses Continuous Distance-Dependent Level of Detail
(CDLOD) over signed elevation tiles. The Debian package supplies the GEBCO
2026 draft and its attribution. Switching terrain on can use the package
with an empty chart and relief cache. The regional adapter also supplies
compatible GEBCO, ETOPO, AusBathyTopo and NOAA coastal relief rasters.
The renderer draws CDLOD behind the exact active ENC fill in nautical mode.

```mermaid
flowchart TD
  source["Packaged or installed grid"] --> normalize["Normalize shared sample lattice"]
  normalize --> store["Persistent tile store"]
  store --> select["Terrain engine"]
  select --> vram["Vulkan residency and coverage"]
  raster["Compatible regional rasters"] --> normalize
  enc["Exact ENC coverage and vector features"] --> canvas["Nautical chart canvas"]
  vram --> canvas["Nautical chart canvas"]
```

## Source, storage and datum

The adapter opens the finest usable installed worldwide tier or falls back to
the package. Each session uses one canonical raster for the worldwide
hierarchy. Tiles sample a common Web Mercator lattice and wrap longitude.
The 33 × 33 signed-metre interior knots share a one-sample halo. A tile records
land and water classification, missing samples, provenance, nominal
resolution, vertical datum status, and a geometric error estimate. The
existing Web Mercator camera stops at approximately 85.05° north and south.

The source uses original NetCDF and GeoTIFF rasters, including the already
installed world cache. Derived blocks live in
`normalized-terrain-v2/world.sqlite3`. SQLite indexes the source generation
and quadtree coordinates. Each Zstandard block has a bounded decoded length
and an integrity check. The database has a 128 MiB default capacity. The
viewer rebuilds missing or corrupt tiles from the cached source rasters.
A bounded set of workers
performs source and store I/O. Warm worldwide tiles reopen before the source
adapter initializes GDAL. Source identity and the normalization version
determine cache reuse. Pan, rotation, tilt, palettes, exaggeration, lighting,
and chart safety settings reuse the same records.

Worldwide heights model a visual surface. A normalized tile records an
approximate or unverified source datum. Physical depths, drying heights,
least depths and hazard information come from the nautical feature model.
The regional terrain adapter preserves source attribution and datum metadata.
The chart renderer uses exact active coverage and chart features for
authoritative nautical portrayal.
[Regional datum handling](relief-datum-boundaries.md) · [Source policy and licensing](world-relief-providers.md) · [Packaged data notice](../assets/GEBCO-NOTICE.md)

## Selection and rendering

CDLOD starts with a coarse world tile. The quadtree selects a child if its
visible bounds enter its distance band and the source supports finer sampling.
Each finer band's outer radius halves. The virtual observer for the
orthographic chart camera uses the view center, tilt, rotation, and target
on-screen grid spacing. Selection measures distance above the chart reference
plane so different datums and exaggeration settings share a consistent LOD
function.

The vertex shader moves odd grid positions toward even parent-grid positions
over the outer quarter of the band. It samples the resident parent elevation
when morphing toward the coarser representation. At full morph, the redundant
triangles degenerate and the grid coincides with the parent. Shared edge
rules keep neighboring grids attached when only one side has a resident
child. The renderer also morphs newly resident tiles into view starting
from the coverage that was already available.

Hysteresis retains a tile briefly past its outer radius so it can complete
the distance morph before coarsening. An available ancestor fills every
quadrant with a missing child. The engine cancels obsolete jobs and prioritizes
coarse coverage ahead of refinement. The renderer uses reusable indexes and
ordinary RGBA8 sampled images. Height halos supply gradients, and Vulkan
resources retire after their submissions finish. Neither a special graphics
stage nor a provider-specific shader is required.

Land and seabed have separate exaggeration strengths. Both use a continuous
curve driven by ground metres per pixel. The curve changes slowly at harbor
scales and brings out terrain structure at broader scales. The renderer and
its culling calculations use the same
projection and bound extreme displacements by the viewport height.
Source elevations and CDLOD distances retain their own references.

Standard and shaded modes use a top-down view. Shaded relief
modulates nautical colors. Three-dimensional nautical portrayal retains
selected chart features and authoritative coverage. If an active coverage
page is waiting for GPU resources, terrain yields to the chart coverage.
Exploration offers a terrain-focused view. Mode and terrain controls are
accessible via Layers.

## Algorithm and format tradeoffs

Geometry clipmaps have a predictable workload and regular streaming pattern.
The chart uses CDLOD distance ranges and the quadtree's independently
streamed quadrants for sparse regional coverage. Chunked LOD and adaptive triangulation remain
appropriate for coastlines and constrained observations where a regular
heightfield would discard geometry. Per-tile CPU meshes incur unique vertex
storage, transfer and processing costs on ordinary heightfields.
[Geometry clipmaps](https://hhoppe.com/proj/geomclipmap/) · [CDLOD](https://doi.org/10.1080/2151237X.2009.10129287) · [Chunked LOD](https://tulrich.com/geekstuff/sig-notes.pdf) · [RTIN](https://github.com/mapbox/martini)

The storage experiments compare tiled and cloud-optimized GeoTIFF, fixed
blocks, mapping, indexed external blocks, and SQLite Zstandard blocks.
Persistent tiles need small transactions for many independent updates.
The implementation uses the SQLite already required by the engine, with
one database and separately decodable blocks. The packaged grid remains
compact. Regional range requests continue to use the original provider
formats. [Cloud Optimized GeoTIFF](https://www.ogc.org/standards/ogc-cloud-optimized-geotiff/) · [Benchmark results](terrain-benchmarks.md)

## Embedding and current scope

`TerrainCanvas` is the native application entry point for viewport updates,
chart registration, coverage diagnostics, and cancellation. The
host supplies the shared worker pool, resource manager, data policy, and a
wake callback. Call `update` from the canvas thread and pass the resulting
height tiles to the renderer. The application supplies charts independently.
Pass shared references to the active chart set with `setCharts`. The worker
pool must outlive the canvas. Calling `cancel` ends streaming for that canvas. `prepareWorldTerrain` prewarms the same normalized store for a
headless view.

Compatible GEBCO, ETOPO, AusBathyTopo and NOAA coastal relief crops can refine
terrain where exact active ENC coverage leaves gaps. A worker can skip a
regional tile when the active chart coverage triangles fully cover it. When
coverage is partial or cannot be established, the tile remains eligible and
the renderer protects the actual ENC fills. A covered child leaves a resident
regional parent available to uncovered siblings.

The normalizer can use complementary crops of the same product and datum when
sampled overlaps agree. Sparse detail fades into the fallback near no-data and
land-water boundaries. It preserves edge samples and their normal halos. The
result carries approximate visual provenance. The currently presented fallback
remains usable while a regional tile decodes or uploads. The persistent key
tracks the ordered source identities.

Offline `--prepare-cached-relief` and `--prepare-relief --view` use the same
normalizer and store independently of the installed ENC extent. A warm run
opens the persisted heightfields by their source generation.
The GEBCO path keeps its native NetCDF grid registration. It uses pointwise
bilinear samples so independently warped crops agree on the shared lattice.
Each cached GEBCO heightfield holds those signed samples alongside its
fallback blend. When the renderer draws two whole tiles at the same level,
it exposes the native border only if the edge and both rows used to compute
its normal match exactly. Four compatible tiles share one admission at a
corner. Missing tiles, incompatible samples and mixed levels use the fallback
transition. [GDAL warp sampling](https://gdal.org/en/stable/api/gdalwarp_cpp.html)

An optional GEBCO type identifier companion stays available for source
precedence where providers overlap. It leaves the visual heightfield unchanged.
Copernicus GLO-30, or GLO-90 when GLO-30 cannot contribute, can add land detail
inside a complete native GEBCO tile. The normalizer uses positive land samples
and tapers the adjustment near shorelines, missing samples and the tile edge.
GEBCO continues to supply the seabed, surface classifications and shared edge
samples. The normalized tile records the contributing Copernicus product.
Other regional rasters remain in the source cache until a compatible adapter
can normalize them. Their views keep the worldwide heightfield. A fresh
session can select a newly installed worldwide grid.

The transition can still be visible at the boundary of native data in steep
terrain. Regional providers need compatible shared samples to remove their
internal tile transitions.

### Terrain-anchored overlays

Use `OverlayDepth::terrain` to attach geographic vertices to the drawn surface.
Placement follows resident CDLOD patches, including parent morphing and joined
GEBCO edges. Long path segments use their supplied vertices. Densify them when
they need to follow smaller terrain features. The exact nautical-chart surface
uses sea level in nautical 3D.

```cpp
renderer.applyOverlayBatch({
    .upsert = {{.id = 701,
                .geometry = chart::OverlayPoint{{-155.60, 19.48}},
                .policy = {.depth = chart::OverlayDepth::terrain}}},
    .remove = {},
});
```

![The magenta marker rises to a synthetic joined GEBCO edge. The cyan and gold controls stay in place.](terrain-overlay-shared-edge.png)

Use the matched render and stress harness for repeatable software results.
Use the Pi guard in the benchmark tool on physical Pi 4 and Pi 5 systems to
measure VideoCore frame time, first presentation, resource use and storage
behavior. [Benchmark commands and results](terrain-benchmarks.md)
