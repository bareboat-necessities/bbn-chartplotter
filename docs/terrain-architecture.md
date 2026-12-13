# Chart canvas terrain

The worldwide surface uses signed elevation tiles with GPU displacement. The
Debian package supplies the GEBCO 2026 draft and its attribution. Switching
terrain on can use the package with an empty chart and relief cache. The
regional adapter continues to use the existing ENC-constrained meshes and
regional datum models.

```mermaid
flowchart TD
  source["Packaged or installed grid"] --> normalize["Normalize shared sample lattice"]
  normalize --> store["Persistent tile store"]
  store --> select["Terrain engine"]
  select --> vram["Vulkan residency and coverage"]
  regional["Regional providers and ENC"] --> patches["Constrained surfaces"]
  patches --> vram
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
`normalized-terrain-v1/world.sqlite3`. SQLite indexes the source generation
and quadtree coordinates. Each Zstandard block has a bounded decoded length
and an integrity check. The database has a 128 MiB default capacity. Incomplete
or corrupt rows can be regenerated from the source. A bounded set of workers
performs source and store I/O. Source identity and the normalization version
determine cache reuse. Pan, rotation, tilt, palettes, exaggeration, lighting,
and chart safety settings reuse the same records.

Worldwide heights model a visual surface. A normalized tile records an
approximate or unverified source datum. Physical depths, drying heights,
least depths and hazard information come from the nautical feature model.
The regional terrain adapter preserves existing datum validation and exact
shoreline constraints through the prepared feature store. Online datum
responses can refine that overlay while worldwide coverage is resident.
[Regional datum handling](relief-datum-boundaries.md) · [Source policy and licensing](world-relief-providers.md) · [Packaged data notice](../assets/GEBCO-NOTICE.md)

## Selection and rendering

Selection starts with a coarse world tile. It evaluates projected sampling
and geometric error, screen distance, source resolution, shoreline
classification and workload bounds. Hysteresis retains the current level
near a threshold. The engine cancels obsolete jobs, retains reusable decoded
tiles, and offers covering ancestors together with newly completed children.
A shared priority admits missing coarse coverage before optional refinement.

The renderer instantiates a shared regular grid using an indexed draw and a
sampled tile image. Signed metre values and classification are encoded in
ordinary RGBA8 images. This path uses core graphics stages and sampled images.
It builds coverage from resident images. A parent draws its remaining
quadrants when individual children become ready. The selection limits
neighbor transitions to one level and interpolates intermediate edge heights
on the coarser grid. Height halos supply gradients for shading. GPU
retirement follows submission fences and uses the shared memory budget.
Regional detail retains its existing protected-fill and survey-edge passes.

The existing navigation camera is orthographic. Projected error and screen
distance drive detail within this camera. Exaggeration and sunlight are view
settings. Standard and shaded modes use a top-down view. Shaded relief
modulates nautical colors. Three-dimensional nautical portrayal retains
selected chart features and authoritative coverage. Exploration offers a
terrain-focused view. Mode and terrain controls are accessible via Layers.

## Algorithm and format tradeoffs

Geometry clipmaps have a predictable workload and regular streaming pattern.
Sparse high-quality regional data and locally variable error favor a
quadtree for this canvas. CDLOD motivated the use of reusable grids and
coarser-edge transitions. Chunked LOD and adaptive triangulation remain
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
chart registration, coverage and datum diagnostics, and cancellation. The
host supplies the shared worker pool, resource manager, data policy, and a
wake callback. Call `update` from the canvas thread and pass the resulting
surfaces to the renderer. The renderer consumes only height tiles,
constrained geometry, and protected chart areas. The worker pool must
outlive the canvas. `prepareWorldTerrain` prewarms the same normalized
store for a headless view.

The regional provider and ENC-constrained adapter still publishes legacy
meshes. It retains its separate preparation and stitch dependencies. Full
regional normalization, replacement of that mesh pipeline, temporal height
morphing, and an atomic worldwide source upgrade during a running session
remain open. A fresh session can select a newly installed world grid. The
cache currently stores visual worldwide tiles and legacy regional geometry.

Use the matched render and stress harness for repeatable software results.
Use the Pi guard in the benchmark tool on physical Pi 4 and Pi 5 systems to
measure VideoCore frame time, first presentation, resource use and storage
behavior. [Benchmark commands and results](terrain-benchmarks.md)
