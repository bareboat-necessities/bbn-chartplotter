# Chart canvas terrain

The terrain surface uses Continuous Distance-Dependent Level of Detail
(CDLOD) over signed elevation tiles. The Debian package supplies the GEBCO
2026 draft and its attribution. Switching terrain on can use the package
with an empty chart and relief cache. The regional adapter also supplies
compatible GEBCO, ETOPO, AusBathyTopo and NOAA coastal relief rasters.
Automatic tilt and terrain exploration keep the heightfield visible under
chart overlays. Only explicit nautical 3D reserves depth for opaque ENC fills
and skips downloads in fully covered tiles.

```mermaid
flowchart TD
  acquisition["Raster acquisition and validation"] --> inventory["Spatial source catalog"]
  world["Packaged and installed worldwide tiers"] --> composition["Heightfield composition"]
  inventory --> composition
  composition --> store["Normalized tile store"]
  store --> residency["CPU residency and CDLOD selection"]
  residency --> gpu["Vulkan residency and transitions"]
  gpu --> canvas["Chart canvas"]
  enc["Exact ENC coverage and features"] --> canvas
```

## Source inventory and normalized tiles

Worldwide sources include the packaged GEBCO draft, optional installed coarse,
medium and native-resolution grids, and supported imported worldwide rasters.
The source chooses a tier at each CDLOD level. It bounds native read windows,
filters downsampled elevations on a globally phased lattice and fills
unavailable samples from lower tiers. The package remains the offline fallback
for coarse views. The world source publishes immutable inventories as
installed sources appear or change. A worker refreshes metadata while the
canvas continues using its existing normalized tiles.

The regional catalog keeps validated raster generations by geographic domain.
Overlapping coarse and fine crops coexist and query independently of the
acquisition viewport. A crop can contribute to multiple descendants and
neighbor halos. Raw validity remains attached to each source and is checked
again when workers read it. Persistent catalog metadata and the raw validation
records allow reuse across processes.

The visual composition policy considers native spacing, provider precedence,
coverage, NoData, surface class and datum compatibility. At each coordinate,
compatible regional observations refine the worldwide surface where available.
Transitions are based on observation support at geographic source or mask
boundaries. The Web Mercator lattice, including the one-knot halo on the 33 ×
33 interior grid, is common to adjacent tiles. The coordinates wrap at the
antimeridian. The Mercator canvas covers approximately 85.05° north and south.

Compatible GEBCO, ETOPO, AusBathyTopo and NOAA Coastal Relief Model rasters
supply combined elevations. Copernicus GLO-30 and GLO-90 contribute above-water
elevations where the composed classification supports land. The tile records
source identities and generations, nominal and effective resolution, datum
status, contributor and sample provenance, and geometric approximation error.
Unspecified source uncertainty remains unspecified. Charted soundings, drying
heights, least depths and hazards continue to come from nautical features.
[Regional datum handling](relief-datum-boundaries.md) · [Source policy and licensing](world-relief-providers.md) · [Packaged data notice](../assets/GEBCO-NOTICE.md)

## Cache and preparation

Derived heightfields live in `normalized-terrain-v5/world.sqlite3`. The key
covers the quadtree coordinates, the normalized format and the input
generations that can contribute to a tile. SQLite stores bounded, checksummed
Zstandard blocks. The 128 MiB default retention budget protects essential
packaged fallback and accounts for repeated access, reconstruction time,
headless preparation and proximity to requests. The store batches access
updates and defers writes if a concurrent reader pins the write-ahead log at
its soft limit. Corrupt derived rows are discarded and rebuilt from the
original sources.

Offline `--prepare-cached-relief` discovers cached acquisitions before
normalizing regions so neighboring and overlapping sources can participate.
`--prepare-jobs` bounds the number of concurrent tile jobs. Regional workers
and worldwide GeoTIFF readers use independent GDAL handles and bounded
working buffers. Worldwide NetCDF readers share decoded blocks and hold a
per-source lock during reads. Filtering runs outside that lock. Prepared
regional tiles and concurrent worldwide results are written in batches. The command reports built, reused, skipped and failed
tiles. Memory-limited work is retried after competing preparation finishes.
The canvas shares the bounded interactive preparation pool and memory
reservations with visible nautical charts. The default interactive pool leaves
CPU capacity for the canvas thread. See the driver and database
concurrency constraints in [GDAL multithreading](https://gdal.org/en/stable/user/multithreading.html)
and [SQLite write-ahead logging](https://www.sqlite.org/wal.html).

## Selection and rendering

CDLOD starts with a coarse world tile. The quadtree selects a child if its
visible bounds enter its distance band and the source supports finer sampling.
Each finer band's outer radius halves. The virtual observer for the
orthographic chart camera uses the view center, tilt, rotation, and target
on-screen grid spacing. The observer leans at most 45°, because an orthographic
view does not enlarge the ground below a lower one. Selection measures distance
above the chart reference plane so different datums and exaggeration settings
share a consistent LOD function.

The vertex shader moves odd grid positions toward even parent-grid positions
over the outer quarter of the band. It samples the resident parent elevation
when morphing toward the coarser representation. At full morph, the redundant
triangles degenerate and the grid coincides with the parent. Shared edge
rules keep neighboring grids attached when only one side has a resident
child. Known sources can decode while their ancestors are pending. A prepared
hierarchy can omit an intermediate admission animation when the projected
difference is subpixel and coverage classes agree. Source replacements retain
the old visible surface and interpolate directly to the uploaded replacement.
Shared edges and corners use coordinated admission. Resources referenced by
earlier Vulkan submissions remain alive until the owning frame completes.

Hysteresis retains a tile briefly past its outer radius so it can complete
the distance morph before coarsening. An available ancestor fills every
quadrant with a missing child. The engine cancels obsolete jobs and prioritizes
coarse coverage ahead of refinement. The distance bands, source spacing and
surface roughness bound the visible selection. A tile matches its parent only
at the end of its band, so a lower limit would make patches pop in and out
during a pan. Chart preparation and full chart caches therefore leave the
visible tiles alone. Resident memory limits them only when it runs out. Visible
tiles and covering ancestors remain eligible for
presentation while distant residency is reclaimed. The renderer uses reusable
indexes and RGBA8 sampled images. The first two channels carry integer
metres, the third carries surface class and the fourth carries the signed
centimetre remainder biased by 128. This retains fractional heights from
chart depths and subdivision through shading, projection and level changes.
It does not change the stored DEM or imply centimetre survey accuracy.

The projected-error cut compares the settled child with its actual parent's
normalized triangles. It measures the maximum and RMS elevation residual,
the largest parent-edge height span, and the largest gradient deviation.
The comparison includes boundary knots and the samples used for halo
gradients. It checks both centered differences and the shader's limited
slopes. Even an exact linear subdivision can change the lighting beside
a flat shoulder. The match is cached for the two immutable tile instances and
computed by the preparation worker when its parent is already available.
An out-of-order parent can complete the comparison during selection. The
match is invalidated on either instance's replacement.

The camera converts the measured error to a conservative drawable-pixel
bound. Derivative bounds include the latitude scale and adaptive land and
seabed projection. The midpoint term also accounts for nonlinear
compression before interpolation of the parent endpoints. Child-to-parent
bounds add along each path. The largest path error controls the whole
subtree. A subtree can enter the coarser cut at 75% of the 0.25 px threshold
and stay there until it reaches the full threshold. Displaced gradient
deviation has a separate 0.008 limit and the same hysteresis. Selection
restores branches whose removal would unbalance a finer edge or corner,
including across the antimeridian.

This cut applies to verified single-generation land and water surfaces.
An additional linear albedo bound protects the terrain color ramp where
the shader responds to sample depth or elevation. Mixed surface classes,
incomplete samples, drying areas, and known regional detail retain the
ordinary distance and source-spacing selection. Coarsening and re-admission
use the existing CDLOD parent morph and shared-edge rules.

### Persistent hierarchical error certificates

A bounded table in the normalized cache stores child-to-parent residuals
independently of the compressed heightfields. It records raw maximum and
RMS residuals, parent-edge height spans, elevation bounds, class, and
gradient bounds. Older records that only measured centered differences
are ignored without invalidating the underlying heightfields. Each record
covers the measured same-source pair,
including its halos. Interactive preparation publishes records from
existing worker comparisons. Headless preparation also compares complete
resident pairs after the requested hierarchy finishes. Neither path
requires a separate global precomputation pass.

An asynchronous source refresh loads an immutable certificate snapshot for
the frame thread. A record is eligible when its source remains the
preferred source for both grid levels. When a finer tier overtakes a
coarser tier, the cross-source edge has no certificate. The selector
checks the current live ancestor and adds the projected pair bounds from
every needed path, including planned descendants whose data have not been
loaded. Missing edges, a budget-truncated traversal, and stale residents
keep the affected path on normal refinement. The balance check still
applies to the proposed cut. Verified omissions happen before tile
submission, so they can avoid cache lookups, source reads, and uploads.
The numerical bounds compare the fixed nested parent and child surfaces.
The renderer's distance morph still governs intermediate geometry and normals.

The table retains up to 8,192 checksum-validated edges. Certificates
survive heightfield eviction and can be reclaimed by explicit cache
pruning. Regional composition retains resident comparisons. For a
worldwide certificate, the selector also checks the regional catalog
using the same halo-padded coverage query as the tile loader.
The frame reuses its decision while the projection, planned tile set,
source snapshot, and resident generations agree.
[Measured views and tradeoffs](terrain-benchmarks.md#projected-error-cut)

The view's ground metres per pixel drive separate continuous land and seabed
exaggeration curves. Each vertex uses its latitude's Web Mercator scale and
the viewport height compressor. The latitude scaling varies continuously with the
projected viewport span to contain polar distortion in basin and worldwide views. Shading uses differences of displaced heights
in the one-knot halos. Each axis uses a monotonized central slope limiter.
It sets the slope to zero at a local extremum and caps its magnitude at
twice the smaller one-sided slope. A flat interval beside a step of at most
one metre uses the centered derivative to keep gentle slopes visible.
This also applies to lake beds above the vertical datum. A steep face
between two flat runs can have zero slope at both ends. In 3D the fragment
shader uses the displaced triangle to light that face where its slope and
the interpolated normal disagree. At charted banks the shader computes the
signed distance gradient from the same four halo samples. Interpolating the
gradient across adjacent faces softens stripes along oblique walls. The
shader blends their light contributions after clamping shadowed faces.
Source transitions interpolate displaced heights and
gradients together. Distance morphs ease into both endpoints, and their normals
account for the changing blend and contraction of odd vertices.

Standard and shaded modes use a top-down view. Shaded relief
modulates nautical colors. Three-dimensional nautical portrayal retains
selected chart features and authoritative coverage. If an active coverage
page is waiting for GPU resources, terrain yields to the chart coverage.
Exploration offers a terrain-focused view. Mode and terrain controls are
accessible via Layers.

### Prepared hierarchy startup

The host can pass the preparation state with `Renderer::setTerrainTiles`.
Initial presentation draws the worldwide root while tiles decode and upload
independently. The application submits the root request before preparing the
drawable and collects any completed root before drawing the first frame. A
validated packaged root can be presented while the optional worldwide source
headers and readers are still opening. The normal catalog root takes over
through the regular source replacement path.
The terrain startup timings include Vulkan swapchain and pipeline preparation.
Worker notifications and the view's preparation state can advance admission
early. A 48 ms staging budget after coarse presentation
allows incremental refinement to proceed when the full hierarchy is still
loading. The interactive engine allows up to four pending jobs per worker,
with a total limit of 16 running or queued jobs. Workers can process cache
hits between viewport updates.

The renderer can admit several resident levels together. It builds a 2:1
balanced cut using the prepared textures, keeping ancestors where a child
is missing or its boundary samples disagree with its neighbor. The zero
phase draws the root. During the handoff, child geometry starts from the
root's existing projected triangles, then interpolates displaced height,
classification and normal information toward the finer surface. Geographic
positions and terrain-anchored overlays use the same grid and phase. A pan
can reveal root coverage outside the staged cut. Late descendants can upload
during the handoff and join the incremental path once it finishes. The
active handoff retains the surfaces it started with. Hiding terrain or
reclaiming its fallback for chart work releases a staged cut.

The coordinated startup phase advances by up to one half per successful
presentation. The source replacement phase advances by up to one third.
Both limits preserve intermediate frames when the renderer misses its
ordinary animation cadence. A visible replacement keeps the previous
texture through the final blended presentation and until its Vulkan fence
allows retirement. Additional source generations queue behind the visible
transition and use the last presented generation as their starting surface.
The coordinated multi-level path also runs after startup if the last
presented cut consists entirely of the worldwide root and one upload batch
makes a visible child and grandchild ready. It interpolates from the same
presented root and keeps the target fixed as later textures arrive. Root-only
coverage remains available when the camera moves outside the target. Cuts
with previously presented detail use CDLOD's incremental parent admission,
including projected equivalence checks for intermediate grids.
The root gives the handoff a single exact origin surface. Consider an
already displayed level-two patch whose edge collapses to its level-one
neighbor. The adjoining level-two tile arrives with matching fine samples.
Both fine patches now warrant a natural edge. If only the new patch
interpolates from its coarse ancestor, the existing patch reveals its fine
edge immediately and the new patch still samples the coarse edge. In the
Vulkan regression fixture that gap would displace the shared odd knot by
33.3 pixels. The incremental path coordinates both sides and the anchored
overlay follows the common edge. Extending the multi-level handoff to
detailed cuts also requires preserving the old distance contractions,
corner phases and source transitions during camera motion.
[Temporal geomorphs](https://hhoppe.com/proj/svdlod/)

A settled camera reuses its visible draw list, clipping decisions and
shared-edge state. Camera, drawable and resident-generation changes
recompute the affected state. Chart uploads and retirement still take
precedence under the shared budget.

## Algorithm and format tradeoffs

Geometry clipmaps have a predictable workload and regular streaming pattern.
The chart uses CDLOD distance ranges and the quadtree's independently
streamed quadrants for sparse regional coverage. Chunked LOD and adaptive triangulation remain
appropriate for coastlines and constrained observations where a regular
heightfield would discard geometry. Per-tile CPU meshes incur unique vertex
storage, transfer and processing costs on ordinary heightfields.
[Geometry clipmaps](https://hhoppe.com/proj/geomclipmap/) · [CDLOD](https://doi.org/10.1080/2151237X.2009.10129287) · [Chunked LOD](https://tulrich.com/geekstuff/sig-notes.pdf) · [RTIN](https://github.com/mapbox/martini)

The pixel error policy follows the use of projected bounds in adaptive
quadtrees. SOAR motivates accumulating error to bound a whole subtree.
Restricted quadtrees and their continuous transitions inform the balance
checks at shared edges. RTIN and ROAM tie refinement to triangle-level errors
and explain how an incremental topology can reduce work as the view moves.
The chart retains the shared regular CDLOD grids and measures omission by
whole patches. [Projected quadtree error](https://www.cs.princeton.edu/courses/archive/spring2001/cs598b/papers/lindstrom96.pdf) ·
[SOAR](https://www.pascucci.org/pdf-papers/vis2001.pdf) ·
[Continuous restricted quadtrees](https://vccimaging.org/Publications/Roettger1998RTG/Roettger1998RTG.pdf) ·
[Right-triangulated irregular networks](https://www.cs.ubc.ca/~will/papers/rtin.pdf) ·
[ROAM](https://www2.cs.sfu.ca/~haoz/teaching/cmpt464/references/97_Duchaineau_ROAM.pdf)

GPU-driven culling and multi-draw need a draw-parameter and texture-binding
strategy shared by the batch. The current implementation records the visible
shared-grid draws on the CPU and can reuse their settled state. The Vulkan
benchmark reports which work dominates on the tested device.
[Khronos indirect drawing sample](https://docs.vulkan.org/samples/latest/samples/performance/multi_draw_indirect/README.html)

The storage experiments compare tiled and cloud-optimized GeoTIFF, fixed
blocks, mapping, indexed external blocks, and SQLite Zstandard blocks.
Persistent tiles need small transactions for many independent updates.
The implementation uses the SQLite already required by the engine, with
one database and separately decodable blocks. The packaged grid remains
compact. Regional range requests continue to use the original provider
formats. [Cloud Optimized GeoTIFF](https://www.ogc.org/standards/ogc-cloud-optimized-geotiff/) · [Benchmark results](terrain-benchmarks.md)

## Embedding and current scope

For applications using the SDK, configure the engine through [options](facade/options.md) and [layers](facade/layers.md). The [rendering adapter](facade/rendering.md) manages the terrain session.

Inside the engine, `TerrainCanvas` handles viewport updates,
chart registration, coverage diagnostics, and cancellation. The
host supplies the shared worker pool, resource manager, data policy, and a
wake callback. Call `update` from the canvas thread and pass the resulting
height tiles to the renderer. The application supplies charts independently.
Pass shared references to the active chart set in draw order with `setCharts`.
Resolve `presentationView(view, display)` before updating the canvas so
the acquisition mode follows the same layer choices as the renderer.
`ChartDisplay::nautical` toggles the entire chart while retaining the individual
layer bits. The `ChartLayer::relief` bit gates terrain independently. The worker
pool must outlive the canvas. Calling `cancel` ends streaming for that canvas. `prepareWorldTerrain` prewarms the same normalized store for a
headless view.

Simultaneous canvases can share a worker pool, cache directory, and resource
manager. Each canvas owns its viewport, source catalog view, and tracked
requests. Cancellation removes its own queued requests and stops its running
requests cooperatively. Leaving relief also removes any queued inventory
refresh for that canvas. Re-entry can schedule a replacement immediately.
If a refresh had already started, the canvas retains its future so changes
published before cancellation still invalidate affected regions on re-entry.
A retained frame keeps its immutable height tiles
alive across source replacement and canvas destruction. Wake callbacks run
on workers and should post a host event and return. The regional presentation
predicate runs on the canvas thread after releasing the publication lock.

The terrain source tests hold the shared worker with a chart job while two
canvases enqueue work. Destroying one leaves the other's coarse tile and
source refresh jobs queued. The surviving canvas resumes loading, re-enters
relief repeatedly, and presents a replaced worldwide source while the
caller still holds the old generation. A regional fixture exercises two
canvases using the same ETOPO cache. The Vulkan test draws two separate
windows against a shared 64 MiB GPU budget, holds the second window's
coarse surface during pressure, and checks refinement after the first
window's renderer releases its allocations. It also checks relief re-entry,
drawable growth, and the release of all tracked GPU memory.

Visible vector ENC geometry also retries when free space grows in the shared
GPU budget. A stationary canvas can recover after another canvas releases
its allocation, even when the waiting canvas has no terrain fence to retire.

The canvas uses active coverage polygons for chart portrayal. Views with partial
coverage, chart holes and uncovered land retain normalized terrain. The interactive viewer keeps regional acquisition independent of chart
coverage and tilt. A provider finishes transfers already underway, then
serves the current viewport before nearby and earlier requests. The backlog
holds tile IDs and admits at most one additional viewport of queued work
at a time. A low-priority worker prepares cached raw anchors and incoming
acquisitions in the shared normalized store. Offline operation suppresses
network transfers. A viewport-only snapshot keeps its original boundaries.
A regional generation refresh affects intersecting tiles. Existing coverage
remains available through loading, upload and transition.

### Regional chart depths in Pack v5

Each vector chart owns its depth data. Its `depths.sqlite` contains a spatial
index of chart feature ordinals, cell fingerprints, class IDs and datums.
Regional relief stores only the terrain and its coverage index. When the
matching chart or a referenced feature is unavailable, the viewer selects
the finest covering `world-3d` tile. Above zoom 9 it samples that tile's
triangles in memory without writing another tile to disk.
The active chart supplies water, land and drying constraints on the refined
world grid. When the vector pack is installed without regional terrain,
levels 12 through 18 also query its depth index. The chart generation keeps
the matching revision open. An unavailable index leaves the world grid and
active outlines in view. An installed regional archive retains its own
coverage decisions. The viewer does not retry the same chart index on
the world fallback outside that archive.

The pack stores each 35 by 35 elevation grid as signed differences with
zigzag encoding, split into low and high byte planes. Each surface class
takes two bits. A checksummed Zstandard frame contains the grid and its
source information. Elevations and the missing-data sentinel are exact.

Workers query the spatial index at levels 12 through 18. For the same
vector pack revision, they use this lookup instead of also caching the
entire active NOAA cell. The active chart still supplies surface masks.
Level 11 also supports local inland depths on land DEMs. Above level 12 workers
can subdivide the installed terrain triangles and sample the original chart
geometry on the finer grid. This preserves nearby soundings that would merge
on the roughly 300 m projected grid at level 12. The grid spacing halves from
9.6 projected metres at level 17 to 4.8 at level 18. Both levels use the
same observation search radius. Actual detail depends on survey coverage.

Soundings and contours constrain the estimate within charted depth areas.
Subdividing a regional tile preserves its source labels but cannot recover
the shape of a channel between the parent samples. At finer levels, chart
observations can refine that interpolated surface regardless of provider.
Directly sampled regional bathymetry and active ENC estimates keep priority.

At each display knot the shallowest compatible sounding assigned to that
knot takes precedence. At other knots a local plane fits up to 16 nearby
soundings and contour samples using inverse squared distance weights. This
is a first-degree [moving least squares](https://doi.org/10.1090/S0025-5718-98-00974-0)
fit with a small slope penalty for samples lined up along a contour.
The search rejects observations across land, unsurveyed areas and
incompatible depth bands. Fewer than three visible samples or a degenerate
fit give a weighted mean. The result stays inside the contributors' depth
range and the chart's depth band.

A charted land polygon can close a submerged part of the
interpolated surface at the local water plane. This preserves islands and
pier footprints even in a finer chart with no additional depth survey.
It supplies no above-water structure height. Within 1.5 grid intervals of
the original polygon edges, the display tile records the nearest distance
in fortieths of an interval. The upper six bits of the material byte carry
this value. The land/water classification supplies the sign. Interpolating
that distance locates the material boundary independently of the depth
beside the bank. A color change alone would leave that line part way down
the slope of a submerged triangle.

Where a chart edge is present, a second shared index layout doubles the
grid along each axis. The high bit selects this layout. Original vertices
stay at the even grid positions. Each additional vertex belongs to one
horizontal, vertical or diagonal triangle edge. When both endpoints have a
chart distance and the signs differ, the renderer places the vertex at the
interpolated zero crossing, at the chart's water level. Other added vertices
collapse onto an endpoint, preserving the original triangle elsewhere.
The renderer evaluates endpoints after the level-of-detail morph. CPU
overlays use the same subdivisions and projected heights. A feature between
all grid knots can still be missed.

A display tile with nonzero reference heights carries an optional second
block of texture rows. Water color uses depth below the local reference,
including where the existing bed already fits a charted range far from
shore. Projection, shading, level of detail and mooring chains use height
relative to the local water surface. The land palette uses absolute elevation.
A zero plane preserves the tidal projection. The rows and shore distances
exist only in memory.

Without nearby observations, a range up to 10 m wide can supply a midpoint
on a global grid or land DEM. Existing water depths within the range retain
their variation. Exclusions, charted land and unsurveyed areas mask estimates.
Community observations are grouped by sounding reference. Unresolved references
are skipped except for the local inland display case below.

A metric S-57 cell with local sounding datum 24 and no absolute reference
can supply **relative visual relief** on a land-only DEM. At each covered
grid knot the display subtracts depth from the DEM surface, preserving
variations along a river. Already sampled bathymetry, drying ground and
previously applied chart depths are ineligible. The search extends up to
1,000 projected metres to reach sparse inland soundings, with a maximum
of 210 grid intervals. Land, unsurveyed areas and incompatible depth bands
still block interpolation. Without nearby observations the display uses
the midpoint of a charted range up to 20 m wide or the shallow bound for
wider or open-ended ranges. Unsurveyed water keeps the DEM elevation and
source with water coloring. No soundings are assigned to that gap. A depth
area with no lower bound and an upper bound of zero can define the outline
of an existing dry wall. It remains a barrier and supplies no bed height.

These heights are marked approximate. A coarse DEM can include a bank or
span a change in pool level at a lock. It cannot establish a local vertical
datum, current water level, gate geometry or clearance.

For NOAA Great Lakes charts reporting S-57 datum 25, the packer checks each
exchange set for an unambiguous low-water plane referenced to IGLD85. The
reader also checks specific cells against [NOAA's low-water datum table](https://tidesandcurrents.noaa.gov/gldatums.html).
In the December 2026 exchange sets, 18 eastern Lake Ontario cells and the
western Lake Superior overview report 176 m. The viewer applies 74.2 m near
Oswego and 183.2 m near Duluth. It also supplies the published lake level for
14 single-lake cells with missing notes. The original records remain in the
pack. River reaches with sloping reference surfaces and ambiguous charts
retain the base elevation outside supported observations and depth areas. A 7 m
sounding on Lake Michigan with a 176 m plane produces a 169 m bed elevation.
This can replace a flat positive Copernicus lake surface. These heights are
approximate visual relief only and cannot establish navigable clearance.

Where a wide lake depth band covers a land DEM, the viewer looks for
compatible chart observations up to 1,000 projected metres away. Without
an observation it can use the installed global bathymetry if the model's
depth falls within the charted band. The model keeps its own provenance.
Explicit lake, river and canal areas can cut through an enclosing land
polygon in the same cell. Their holes stay dry and these separate waters
do not inherit the surrounding Great Lake's depth reference.

The viewer treats the water outline and the bed height separately. Great
Lakes depth polygons can identify water even when the chart gives too wide
a depth range to estimate a height. On elevated land samples, explicit
depth and unsurveyed water polygons also work with unresolved IGLD85,
local and low-water references. On an elevated land DEM, supported
observations can supply relative relief along a sloping river or lake
without a single published level. For unresolved IGLD85 channels, a narrow
depth band (up to 10 m wide) can supply relative relief between observations
on a land DEM or a positive sample mixed with a land DEM. A global bed
alone does not qualify. Datum 13 can also occur on tidal charts,
so this treatment is limited to the NOAA Lakes and Rivers pack for that
datum. Where only the outline is known the
viewer preserves elevation and source. Chart coverage alone supplies no
water classification.
Land, dry walls, datum exclusions, missing samples and drying ground stay
protected.

In OSEA geography cells the viewer intersects lake, river and canal polygons
with the cell's unsurveyed water footprint. This keeps islands and banks
intact and prevents offshore backgrounds and river centrelines from flooding
land. These masks supply no soundings or tidal corrections.

### Lake outlines at overview and detail scales

The near and far ends of a tilted view may use different terrain levels.
From level 3 up, the viewer rasterizes the bundled [Natural Earth lake
outlines](https://www.naturalearthdata.com/downloads/10m-physical-vectors/10m-lakes/)
directly on each tile and its halo. This includes the North America
supplement. Both datasets are [public domain](https://www.naturalearthdata.com/about/terms-of-use/).
The generated table includes polygon holes. Regenerate it with
`python3 tools/build_lake_outlines.py <geojson-directory>`.

These generalized shapes can fill missing water on global grids and land
DEMs, including lakes omitted from overview mainland polygons. They are
approximate and supply no soundings. Detailed chart land, barriers and
drying areas take precedence. For the Great Lakes and Lake St Clair,
the display can reference the underlying global bed to the corresponding
[NOAA low-water datum](https://tidesandcurrents.noaa.gov/gldatums.html).
Where a fine sample interpolates across a land DEM and a bathymetric grid,
the renderer checks which corners contributed before trusting the nearest
source label. Charted depth bounds still constrain the replacement bed.

With the v5 vector, regional relief and world relief packs installed,
`python3 tools/check_inland_relief.py <viewer> <packs> <cache> <output>`
renders the offline camera matrix. Compare against earlier tidal captures
on the same GPU with `--baseline <directory>`. With the OSEA North Sea
chart, use `--harbors` to compare the same cameras with and without regional
relief. Choose a separate output directory for each run.

### Live NOAA harbor depths

At CDLOD levels 12 and above, workers read active NOAA S-57 approach,
harbor and berthing generations from the local feature index. Only metre
observations in cells with a consistent sounding datum of MLLW qualify.
Water masks normally refine to level 15. These cells allow refinement to
level 18 (4.8 projected metres per interval) when the camera requires it.

The sampling window includes the halo and the full observation search
radius. The interpolator uses SOUNDG and DEPCNT inside compatible DEPARE
and DRGARE ranges. It respects coverage holes, land and unsurveyed areas.
Without a nearby observation, the underlying depth remains. Where the
coarse ocean extends underneath charted land the visual shoreline closes
at sea level. These estimates apply to GEBCO, ETOPO, land DEMs and
subdivided regional terrain. They carry separate approximate attribution
and stay out of the persistent terrain cache. A new active chart generation
invalidates affected tiles.

Catalogue strokes retain a map-space centerline with at most 1.5 logical
pixels of width. Projection of their perpendiculars keeps the same limit
under tilt and rotation. Picking and annotation bounds use the same transform.

### Inland water above sea level

A worker samples the active ENC background triangles at the CDLOD knots,
including their halo, after composing the cached elevation sources. The
catalogue identifies water, land and drying areas by palette token. Chart
paint order allows a detailed island to override a broader water polygon.
Hiding chart graphics leaves this geographic information available. Without
a vector chart the original source classification applies.

This changes only the visual material of positive elevations inside water
polygons. The signed height, source metadata and cached elevation tile stay
intact. A changed set of chart contributors invalidates the affected terrain
tiles, keeping their previous coverage available during replacement. Local
measurements are excluded from the shared world error cache.

### Terrain-anchored overlays

On the render thread, use the [overlay API](facade/overlays.md) with `OverlayDepth::terrain` to attach geographic vertices to the drawn surface.
Placement follows resident CDLOD patches, including parent morphing and
source replacement. The overlay samples the same projected vertices,
triangle split and transition phases as the terrain. Long path segments use their supplied vertices. Densify them when
they need to follow smaller terrain features. The exact nautical-chart surface
uses sea level in nautical 3D.

```cpp
auto applied = engine->overlays().apply({
    .upsert = {{.id = 701,
                .geometry = chart_api::chart::OverlayPoint{{-155.60, 19.48}},
                .policy = {.depth = chart_api::chart::OverlayDepth::terrain}}},
    .remove = {},
});
```

![The magenta marker rises to a synthetic joined GEBCO edge. The cyan and gold controls stay in place.](terrain-overlay-shared-edge.png)

### Aids to navigation over the seabed

Chart meshes tag the vertices that stay visible over terrain. Each tag names
a geographic label, a buoy or a lighthouse. Buoys include light floats, light
vessels and mooring buoys, with the lights and topmarks that they carry. A
lighthouse is a lit landmark or building at the position of its light, with
no buoy or beacon. Over a drawn seabed, automatic tilt and exploration omit
untagged content and contour tiles, including the display base. Nautical 3D
keeps them above its opaque chart fills. `ReliefStyle::showAids` hides buoys,
their chains and lighthouses together.

After placement, each accepted buoy samples the drawn surface at its anchor,
with the same CDLOD morph and replacement phases as terrain-anchored overlays.
A buoy over deeper water than one pixel gets a chain quad from the symbol
to the seabed. Its depths use the terrain depth range and projection, so
nearer relief hides the lower links and the chain never hides terrain. The
fragment shader draws alternate face-on and edge-on links with an
antialiased edge.

Use the matched render and stress harness for repeatable software results.
Use the Pi guard in the benchmark tool on physical Pi 4 and Pi 5 systems to
measure VideoCore frame time, first presentation, resource use and storage
behavior. [Benchmark commands and results](terrain-benchmarks.md)
