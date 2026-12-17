# European OpenSeaMap community charts

**For evaluation only. Unsafe for navigation.** The staggered blue dashes
mark water with unknown depth. Community coverage cannot establish hydrographic survey coverage in a
navigation query. These tiles contain no official soundings. The source model
uses S-101 feature names and has provisional mappings.

The `openseamap` provider reads the
[European catalog](https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/tiles-europe-catalog-v5/catalog.json)
from [osm-chart-tiles](https://github.com/bareboat-necessities/osm-chart-tiles).
Each pack belongs to one 15° by 15° area. The downloader checks its release
tag against the tile location and its filename against the pack digest. For
example, Amsterdam uses `tiles-europe-v5-n45-e0`. Crossing into another area
uses the same catalog and the same cache.
The catalog determines coverage. The European coastal plan includes areas that
may have no published tiles yet. Even a complete shoreline in a tile does not
guarantee complete nautical data.

## How to open a chart

With the default providers, pan or zoom into a covered area. The viewer selects one band per location, with a small hysteresis when zooming near a threshold. The scale limits within each chart still govern individual features.

| Band | Display denominator | Grid |
| --- | ---: | ---: |
| 1 Overview | > 2,000,000 | 15° |
| 2 General | > 700,000 to 2,000,000 | 5° |
| 3 Coastal | > 200,000 to 700,000 | 1.25° |
| 4 Approach | > 65,000 to 200,000 | 0.25° |
| 5 Harbor | > 15,000 to 65,000 | 0.25° |
| 6 Berthing | ≤ 15,000 | 0.25° |

Overview and General include continuous OSMSHP coverage across the European envelope. Coastal, Approach and Harbor follow the verified source grid. Berthing is present at ports, marinas and docks. At closer zoom elsewhere, the viewer keeps Harbor active with the complete local detail. Approach uses a checked subset of the surface vertices. Harbor and Berthing keep full E7 geometry.

Each quarter-degree cell shares one compressed slice across its available detail views. Changing between those views can reuse one download. The logical cell ID keeps a distinct band number for selection, feature search and prepared meshes. Official vector coverage takes
priority, including more detailed cells that fill gaps. Community tiles draw
underneath. Use repeated `--chart-provider` arguments to choose a specific set.

```sh
chartplotter --list-chart-providers
chartplotter --chart-provider elwis --chart-provider openseamap --view=12.33,53.43,12.48,53.51
chartplotter --chart-provider openseamap --area=12.315,45.402,12.37,45.45
chartplotter --chart-provider openseamap --chart-cell openseamap:b6_247500000_600000000
```

The viewer downloads the catalog and the immutable packs needed by the view
in the background. The visible surface and the reach of lights and symbols
are separate selection criteria. A neighboring light may enter the view
without claiming the local shoreline.

On an empty screen with parallel downloads enabled, the viewer can fetch a
small Overview or General pack (up to 1 MiB) covering the center while the
detailed packs arrive. The preview stays visible if detail fails to load or
exceeds the memory budget. It disappears once the requested tiles are ready
and never counts toward complete coverage.

After visible work finishes, the viewer can prepare up to four nearby tiles
within the prefetch radius. A pan favors the next grid step in the direction
of travel. Zooming favors the adjacent band over the current view. At rest,
read-ahead uses cached packs. During movement it can download one additional
pack of up to 32 MiB per settled view. Use `--prefetch-nm 0` to disable both
the preview and read-ahead.

## Cache and updates

For offline use, [download a radius and prepare the cache](../README.md#openseamap-community-tiles-for-europe).
Each download is a complete pack. The command counts distinct packs, so two
tiles can result in a single transfer. The catalog records which byte ranges
are active. The radius download includes every intersecting band. A pack can contain additional tiles outside the requested radius. `--prepare-cached` prepares all active tiles in downloaded packs.

```sh
chartplotter --chart-provider openseamap --no-relief --offline --download-radius=24.96,60.15,4
chartplotter --chart-provider openseamap --no-relief --refresh --download-radius=24.96,60.15,4
```

The first command verifies the cached packs by length and SHA-256. The second
checks the catalog and can replace a damaged download. Use `--cache-dir DIR`
consistently on all commands to select a separate cache. The catalog and
packages are under `providers/openseamap` in that directory. The regional
catalog uses `europe-catalog-v5.json` with its own refresh state. Download
the required areas once online before using this layout offline.

BBN validates each selected tile's SHA-256 and uses the upstream OSEA 5
reader to stream its band-specific surface and thematic records into the feature
store and prepared mesh. This avoids raw OSM imports and a second shoreline
download. Each band has its own cached chart identity. On filesystems supporting hard links, prepared views share the verified source bytes. BBN reads the inspection stream as well as the core geometry so object queries retain nautical tags and revisions. Object timestamps are UTC Unix seconds. Scale limits are numeric and object details omit the generator’s visibility explanations. Minor roads and small isolated lakes may be omitted. OSEA 5 requires a fresh download of each area. Earlier catalog files,
tile packs and installed generations cannot supply offline selection,
search results or rendering. The shared feature index is rebuilt once for schema 8. Other providers keep their downloaded chart files, but preparing their indexes again can take time.

Stop older Chartplotter processes before using this cache with OSEA 5.
Installed tile identities share one inventory across versions. If you run
an older binary again, give it a separate `--cache-dir` so it cannot
replace the active charts in the OSEA 5 cache. When only incompatible
installations or unmatched packs remain, `--prepare-cached` reports a
download requirement and exits with an error. Download the desired areas
online before preparing them offline.

The renderer applies collision handling to community marks, draws only real
polygon edges and places labels on the owning fragment. Geographic names
follow the tile's scale limits even beyond the 1:22,000 cutoff for local
captions. Canal and river axes use a fine dotted line. Retained OSM tags,
identifiers and associations remain available for inspection. Some extension
records have no native portrayal.

Ordinary buildings, major roads, referenced roads and crossings have a 200 m shoreline limit.
Tertiary roads have a 100 m limit, residential and unclassified streets 50 m,
and service roads 30 m. Isolated lakes, reservoirs and ponds below one hectare
are omitted unless there is boating or nautical evidence. From one to five
hectares, names also qualify a water body for inclusion.
It can omit small buildings and unnamed minor roads, and favors the first
visible row of buildings in dense waterfronts. The [selection rules](https://github.com/bareboat-necessities/osm-chart-tiles/blob/b3d6101901d6050831b1fd3fbb11a0e817a3fe48/docs/model.md#dense-waterfronts)
protect landmarks, marine structures, linked features and road references.
Local streets use thin grey lines so waterfront
buildings remain distinct from roads. Churches, forts, airports, runways, beaches, cave
entrances, spot elevations and named islands use their own scale limits.
Small solid triangles mark community spot heights. The renderer favors higher peaks during collisions and suppresses captions with their hidden markers. Heights below 200 m first appear at 1:30,000, heights from 200 m at 1:65,000 and heights from 1,000 m at 1:120,000, subject to tighter source limits. Official chart elevation symbols are unchanged.

Island groups and water bodies can supply a label even when the source only
has a point or an axis. Mooring fields, explicit anchoring restrictions and
bottom materials can share an anchor without repeating the place name.
An area designation alone supplies no anchoring prohibition. The presence
of an elevation on land supplies no depth information about nearby water.

## Incompletely surveyed water

BBN applies the S-101 `PRTSUR01` incompletely surveyed area pattern to every
community water polygon, including offshore tiles. The OSEA preview's optional
`reducePattern` hint never supplies a measured depth. The feature store retains
`UnsurveyedArea` and depth queries continue to report unknown depth.

The renderer reads the `PRTSUR01P` glyph and row spacing from the IHO portrayal
catalogue. The community palette uses a blue tint for this glyph. Vulkan repeats
it in chart coordinates, so the dashes meet across tile boundaries and follow
the chart during rotation and panning. The pattern is clipped to the water
triangles. Land, the separate OSM basemap and official chart fills keep their
own portrayal rules.

## Vulkan examples

The release snapshots below use the December 14, 2026 validation tiles, the day
palette, 980 × 636 pixels and software Vulkan on amd64. These views have no
separately installed OSM basemap. Run the following commands after caching
the Helsinki and Venice packs to reproduce them.

```sh
chartplotter --chart-provider openseamap --no-relief --offline --size 980x636 \
  --view=24.79,60.07,25.21,60.204 --snapshot helsinki-approach.png
chartplotter --chart-provider openseamap --no-relief --offline --size 980x636 \
  --view=24.965,60.141,24.983,60.152 --snapshot suomenlinna.png
chartplotter --chart-provider openseamap --no-relief --offline --size 980x636 \
  --view=12.315,45.402,12.37,45.45 --snapshot venice.png
```

### Helsinki approaches

The view spans the 25° E tile boundary. The validation release contains
thematic data from a small sample around Suomenlinna. Shoreline coverage
extends beyond the area sampled for lights, marks and place names.

![Helsinki approaches with offshore marks and islands](openseamap/helsinki-approach.png)

The same view with two locally generated regional tiles shows the difference
in coverage and scale thresholds. This preview used the December 12
[Helsinki extract](https://download.bbbike.org/osm/bbbike/Helsinki/) and
the generator changes from [regional processing](https://github.com/bareboat-necessities/osm-chart-tiles/pull/3)
and [approach visibility](https://github.com/bareboat-necessities/osm-chart-tiles/pull/4).
The download command can reproduce this level of detail only once the
corresponding regional data is published.

![Helsinki with regional coverage, navigation marks and geographic names](openseamap/helsinki-regional.png)

### Suomenlinna

At harbour scale, building footprints, individual marks, light characteristics
and sectors appear. Shared ferry routes use thin strokes.

![Suomenlinna harbour and light sectors](openseamap/suomenlinna.png)

### Venice

The tile supplies land and complementary unsurveyed water polygons, including
the lagoon. In this view 12.340° E, 45.435° N is land and 12.350° E, 45.410° N
is water.

![Venice islands and water in the lagoon](openseamap/venice.png)

Maps and adapted database © [OpenStreetMap contributors](https://www.openstreetmap.org/copyright)
under the [ODbL 1.0](https://opendatacommons.org/licenses/odbl/1-0/).
[OpenSeaMap](https://www.openseamap.org/) supplies the seamark vocabulary.
See [upstream source credits and limitations](https://github.com/bareboat-necessities/osm-chart-tiles/blob/main/docs/model.md).
