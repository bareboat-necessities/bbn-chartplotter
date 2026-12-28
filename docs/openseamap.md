# OpenSeaMap community charts

**For evaluation only. Unsafe for navigation.** The staggered blue dashes
mark water with unknown depth. Community coverage cannot establish hydrographic survey coverage in a
navigation query. Optional charted depths are experimental and do not constitute an official ENC. The source model
uses S-101 feature names and has provisional mappings.

For ready-to-use offline charts, choose a region in [Packs](packs.md). For on-demand access, start the viewer with `--online`. New viewer profiles use [packs-only mode](user-guide.md#first-launch-and-network-access), so panning alone does not fetch missing tiles.

The [prepared pack format](packs.md#pack-compatibility) and the source tile format have separate version numbers. The `openseamap` provider reads three independent OSEA v7 catalogs. Choose a region for a full download, or combine the options. Add `--offline` to check the saved catalogs and packs.

| Catalog | Download option |
| --- | --- |
| [Europe](https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/tiles-europe-catalog-v7/charts.json.zst) | `--download-osea-europe` |
| [Australia](https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/tiles-australia-catalog-v7/charts.json.zst) | `--download-osea-australia` |
| [Japan](https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/tiles-japan-catalog-v7/charts.json.zst) | `--download-osea-japan` |

The viewer combines available regions. Each catalog has independent refresh state.
Each pack belongs to one 15° by 15° area. The downloader builds its address
from the release name, the tile location and the pack digest. For
example, Amsterdam uses `tiles-europe-v7-n45-e0`. Sydney uses `tiles-australia-v7-s45-e150` and Tokyo uses `tiles-japan-v7-n30-e135`.
The catalog determines coverage. The European coastal plan includes areas that
may have no published tiles yet. Even a complete shoreline in a tile does not
guarantee complete nautical data.

## How to open a chart

With the default providers, pan or zoom into a covered area. The viewer selects one band per location, with a small hysteresis when zooming near a threshold. Where that band has no published tile, or its tile cannot be loaded, the next broader chart stays on screen with its depth contours. The scale limits within each chart still govern individual features.

| Band | Display denominator | Grid |
| --- | ---: | ---: |
| 1 Overview | > 2,000,000 | 15° |
| 2 General | > 700,000 to 2,000,000 | 5° |
| 3 Coastal | > 200,000 to 700,000 | 1.25° |
| 4 Approach | > 65,000 to 200,000 | 0.25° |
| 5 Harbor | ≤ 65,000 | 0.25° |

Coverage varies by location and band. An overview does not guarantee a published Approach or Harbor chart. The [reader](../src/third_party/osea/reader.hpp) defines five bands. Harbor remains active at closer zooms. An installed region can also clip a shared cell at the [pack boundary](packs.md).

Each quarter-degree cell shares one compressed slice across its available detail views. Changing between those views can reuse one download. The logical cell ID keeps a distinct band number for selection, feature search and prepared meshes. Official vector coverage takes
priority, including more detailed cells that fill gaps. Community tiles draw
underneath. Use repeated `--chart-provider` arguments to choose a specific set.

```sh
chartplotter --list-chart-providers
chartplotter --online --chart-provider elwis --chart-provider openseamap --view=12.33,53.43,12.48,53.51
chartplotter --online --chart-provider openseamap --area=12.315,45.402,12.37,45.45
chartplotter --online --chart-provider openseamap --chart-cell openseamap:b5_247500000_600000000
```

In online mode the viewer downloads the catalog and the source data needed by the view
in the background. The visible surface and the reach of lights and symbols
are separate selection criteria. A neighboring light may enter the view
without claiming the local shoreline.

On an empty screen with parallel downloads enabled, the viewer can fetch a
small Overview or General pack (up to 1 MiB) covering the center while the
detailed packs arrive. The preview stays visible if detail fails to load or
exceeds the memory budget. It disappears once the requested tiles are ready
and never counts toward complete coverage.

Europe, Australia and Japan share the same background download, decoding and mesh preparation queues. Regional download flags are optional.

After visible work finishes, the viewer can prepare up to four nearby tiles
within the prefetch radius. A pan favors the next grid step in the direction
of travel. Zooming favors the adjacent band over the current view. At rest,
read-ahead uses cached packs. During movement it can download one additional
pack of up to 32 MiB per settled view. Use `--prefetch-nm 0` to disable both
the preview and read-ahead.

## Cache and updates

For offline use, [download a radius and prepare the cache](../README.md#openseamap-community-tiles).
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
packages are under `providers/openseamap` in that directory. The catalog files are `europe-catalog-v7.json.zst`, `australia-catalog-v7.json.zst` and `japan-catalog-v7.json.zst`. Each has independent refresh state.

BBN verifies each selected slice against its SHA-256 digest. The OSEA 7 reader streams geometry, thematic records and inspection data into the feature store and prepared mesh. Each band has its own chart identity. Prepared views can share verified source bytes on filesystems with hard links.

Use separate caches for incompatible versions. If only obsolete sources or unmatched packs remain, `--prepare-cached` reports that a download is required. Download the needed areas online before preparing them offline. For an incompatible feature index or inventory see [rebuild instructions](feature-storage.md#format-and-rebuild).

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
visible row of buildings in dense waterfronts. The [selection rules](https://github.com/bareboat-necessities/osm-chart-tiles/blob/ba812db4b49bc4435f496c48a3ee8dd82d0a86d1/docs/model.md#dense-waterfronts)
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

## Limits at sea

OSEA tiles built since December 2026 carry the limits OpenStreetMap maps with `maritime=yes`. The S-101 catalogue draws all of them as the same grey dash. For community tiles, BBN separates national limits from internal ones:

| Limit | Line |
| --- | --- |
| Territorial sea, including the border between two countries | Heavy dash-dot |
| Contiguous zone, exclusive economic zone, continental shelf | Thin dash-dot |
| Territorial sea baseline | Thin grey dash |
| State, provincial and municipal limits at sea | Fine grey dots |

Territorial seas are visible from 1:4,999,999. Inspect a line for its OSM tags, which often name the neighbouring countries. The lines are community data without legal authority. They can be missing, outdated or disputed, and a gap does not mean that a limit ends there. Official charts keep the catalogue portrayal.

Military practice areas, dumping grounds and minefields have dashed magenta
edges. Unexploded ordnance is a CautionArea with a dashed edge. Marsh, sand and
reeds have a fine dashed edge, since OSM gives no surveyed limit. A cave has an
arch mark and its name, or the word Cave when it has none.

## Community objects

OpenStreetMap holds objects that S-101 has no class for. OSEA 7 gives them their
own classes, and BBN draws every one. Framed magenta marks show services and
leisure, green marks show safety equipment, and waterway signs keep the colours
of the board. The name is below the mark, and a value such as a speed limit is
under it. Inspect an object for its tags and for limits such as the maximum stay.

| Objects | Drawn as |
| --- | --- |
| Notice marks | The CEVNI board, up to four side by side, with its limit below. BBN has marks for all 77 categories |
| Groceries, pharmacy, doctor, hospital, laundry, showers, toilets, water, bottled gas, waste and transport | Framed mark for each |
| Life ring, throw line, rescue equipment, defibrillator, first aid and emergency phone | Green mark for each |
| Webcams, water level gauges and weather stations | Framed mark. Inspection shows the address of the feed. BBN does not open it |
| Moorings, fuel, dive sites, fishing, campsites, paddle access, portages | Mark and a dashed outline or route |
| Kitesurfing, windsurfing, surfing, rowing, water ski, jet ski, paddling and sailing areas | Mark for the sport and a dashed outline |
| Turning basins | Mark with the maximum length |
| Whitewater, fords, ice roads, cable crossings | Mark along the line. Whitewater shows its grade |
| Shoals and coastal rocks without a depth | Rock or shoal mark with a dotted edge. Never evidence of a depth |
| Waterways, tidal flats, shore sediment, other water | Fine line in the matching colour |

An object of a class that BBN does not know yet is drawn with a small diamond
and its name or kind.

These captures use synthetic objects. The labels name each category.

![Waterway signs drawn as CEVNI boards](openseamap/notice-marks.png)

![Services, safety equipment, sports and other community objects](openseamap/object-marks.png)

## Incompletely surveyed water

BBN applies the S-101 `PRTSUR01` incompletely surveyed area pattern to every
community water polygon, including offshore tiles. The OSEA preview's optional
`reducePattern` hint never supplies a measured depth. The feature store retains
`UnsurveyedArea` as a conservative background. An independent depth observation or interval carries its own source and vertical reference.

The renderer reads the `PRTSUR01P` glyph and row spacing from the IHO portrayal
catalogue. The community palette uses a blue tint for this glyph. Vulkan repeats
it in chart coordinates, so the dashes meet across tile boundaries and follow
the chart during rotation and panning. The pattern is clipped to the water
triangles. OSEA depth and dredged areas use the same pattern phase with
their own palette colors. Contour lines and sounding labels remain above
the pattern. No extra water polygon or separate pattern mesh is required.
Historical MSL contours use scale-dependent detail. Short paths become
visible on zoom and paths touching a tile edge retain their original limit.
Contours carry their depth in metres, feet or fathoms, whichever sounding unit
is selected, and change with it at runtime (`U`). Tiles store metres. Feet are
rounded down, so a label never overstates the depth. Labels repeat along long
contours, and one on each names the reference, such as MSL or model. Inspection
retains the original geometry at all scales. Land, the separate OSM basemap and official chart fills keep their
own portrayal rules.

## German contour comparisons

Open each image for a 1200 × 800 Vulkan capture. Both columns use
the same Harbor view and camera. German sounding points are disabled.
Unknown-depth markings remain visible. **Not for navigation.**

| Location | Geography only | Historical MSL contours |
| --- | --- | --- |
| Helgoland | [![Helgoland before](openseamap/helgoland-before.png)](openseamap/helgoland-before.png) | [![Helgoland after](openseamap/helgoland-after.png)](openseamap/helgoland-after.png) |
| West of Sylt | [![Sylt before](openseamap/sylt-before.png)](openseamap/sylt-before.png) | [![Sylt after](openseamap/sylt-after.png)](openseamap/sylt-after.png) |

© [OpenStreetMap contributors](https://www.openstreetmap.org/copyright),
ODbL 1.0, OpenSeaMap, OpenCPN OSMSHP. One-metre contours derived from
the June 2023 grids by Keller, Mohrmann, Stauffer and Baban (2025),
[PANGAEA.972152](https://doi.org/10.1594/PANGAEA.972152) and
[PANGAEA.972153](https://doi.org/10.1594/PANGAEA.972153),
[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
See [source and modification notices](OSEA-NOTICES.md) and the [source provenance and licensing review](OSEA-DATA-PROVENANCE.md).
The views use `--view=7.854,54.117,7.950,54.155` and
`--view=7.932,55.021,7.971,55.036` respectively.

## Earlier Vulkan examples

These screenshots and the [README gallery](../README.md#openseamap-community-tiles)
use earlier OSEA tiles generated locally with [osm-chart-tiles #44](https://github.com/bareboat-necessities/osm-chart-tiles/pull/44).
The source extracts cover Uusimaa and Veneto (December 17, 2026), the Balearic
Islands (December 16) and Amsterdam (December 12). The published European
packs can differ in coverage and source dates.

The views below use software Vulkan, the day palette and no separately
installed basemap. After caching Helsinki and Venice, run these commands
to open the same areas and save screenshots.

```sh
chartplotter --chart-provider openseamap --no-relief --offline --size 980x636 \
  --view=24.79,60.07,25.21,60.204 --snapshot helsinki-approach.png
chartplotter --chart-provider openseamap --no-relief --offline --size 980x636 \
  --view=24.89,60.115,25.08,60.175 --snapshot helsinki-regional.png
chartplotter --chart-provider openseamap --no-relief --offline --size 980x636 \
  --view=24.965,60.141,24.983,60.152 --snapshot suomenlinna.png
chartplotter --chart-provider openseamap --no-relief --offline --size 980x636 \
  --view=12.315,45.402,12.37,45.45 --snapshot venice.png
```

### Helsinki approaches

The approach crosses the 25° E tile boundary.

![Helsinki approaches with offshore marks and islands](openseamap/helsinki-approach.png)

Zoom in on the islands south of Helsinki to see the inner approaches.

![Helsinki with regional coverage, navigation marks and geographic names](openseamap/helsinki-regional.png)

### Suomenlinna

The red and green light sectors west of Suomenlinna are visible alongside
individual marks and light characteristics.

![Suomenlinna harbour and light sectors](openseamap/suomenlinna.png)

### Venice

The wider view shows the Grand Canal, the islands and the channels
across the lagoon. Blue dashes indicate incompletely surveyed water.

![Venice islands and water in the lagoon](openseamap/venice.png)

Maps and adapted database © [OpenStreetMap contributors](https://www.openstreetmap.org/copyright)
under the [ODbL 1.0](https://opendatacommons.org/licenses/odbl/1-0/).
[OpenSeaMap](https://www.openseamap.org/) supplies the seamark vocabulary.
See [upstream source credits and limitations](https://github.com/bareboat-necessities/osm-chart-tiles/blob/main/docs/model.md).

## Viewport range cache

Interactive preparation can fetch a byte range from a content-addressed pack.
Adjacent requested slices can share a transfer up to 2 MiB with gaps up to
16 KiB. At 60% of the pack, the downloader chooses a complete transfer.
Full-region CLI downloads verify complete packs.

A sibling `.ranges` file uses the original pack offsets. Readers take the pack
lock and accept only slices matching the catalog digest. An interrupted write
cannot validate as a complete pack. A valid full response to a range request
can be installed as the pack after whole-file verification. The partial
container is discarded when the complete pack is installed. File length
alone does not indicate the number of valid or physically allocated bytes.

## Depth supplements

When opening a standalone `.osea` file, BBN treats a sibling `.oh7` file as part of the same input. Overview, General and Coastal accept only modeled contours and areas, with a 4 MiB companion limit. A malformed or incompatible companion fails preparation. To open geography alone, place the geographic file in a directory without that companion. For regional downloads, BBN also checks each modeled companion’s digest, source identity and attribution against the catalog.

The viewer can show geography while the depth range downloads. The catalog ties each supplement to a byte range and digest. The prepared generation fingerprint covers both the geography and its attached depth data. An update to a depth slice affects the views using that slice.

### When a detailed chart has no depth supplement

For public catalogs the [downloader](../src/downloader/osea_catalog.cpp) checks the enclosing tile when a chart has no depth attachment of its own.

| Displayed band | Possible source of modeled contours and areas |
| --- | --- |
| Coastal (B3) | Enclosing General (B2) tile |
| Approach (B4) or Harbor (B5) | Enclosing Coastal (B3) tile |

The [importer](../src/enc/osea.cpp) checks that the parent contains the displayed tile, records its ID as `osea:contextTile` and clips the model to local water. A closer zoom cannot increase the source resolution. Where no usable model exists, the incomplete-survey pattern still applies. Model grids do not supply point soundings or establish route clearance.

## Verify the published charts

The [OSEA 7 workflow](../.github/workflows/osea-europe.yml) compares the vendored files and attribution with the pinned upstream checkout. Live checks compare the release inventory and client catalog against the expected grid for Europe, Australia and Japan. The full manual run requires finished releases and checks all five bands with both readers.

For local verification use the workflow’s dependencies and matching `tiles/` checkout. Run from the repository root. The final command downloads every referenced pack and writes results under `report/`.

```sh
bash tools/storage/osea_europe.sh check-pin
bash tools/storage/osea_europe.sh check-live
bash tools/storage/osea_europe.sh verify
```

## Historical survey contours

The Helgoland research pilot is a separate geographic supplement within
OSEA. Its contour lines derive from the 2 m multibeam grid surveyed in
June 2023, referenced to mean sea level. No grid cells become point
soundings. Displayed grid contours retain the source survey and quality
fields, and their attribution distinguishes the grid from Dutch charted
values. Mixed views carry a warning. Depths outside contributed coverage
remain unknown.

Source credit to Keller, Mareike, Jochen Mohrmann, Julian B Stauffer and
Sophie Baban (2025), [HE622 Tiefe Rinne](https://doi.org/10.1594/PANGAEA.972152),
PANGAEA, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
The generator interpolated one-metre contours and transformed projected
coordinates to WGS84. This historical research pilot is unsuitable for
navigation.

### Disable or enable German point soundings at build time

`OSEA_GERMAN_SOUNDINGS` is **OFF by default**. This preserves the existing
behavior for the historical 2016 Sylt point source. BBN drops its pack
reference before scheduling and rejects installed generations carrying
its version marker when the build excludes German points. The switch
leaves Helgoland contours, Rijkswaterstaat soundings and other providers
unchanged. No source files are deleted. Enabling the option requires a
catalog containing the separately generated point pack.

```sh
cmake -S . -B build -DOSEA_GERMAN_SOUNDINGS=ON
cmake --build build --target chartplotter
```

Set `-DOSEA_GERMAN_SOUNDINGS=OFF` and rebuild to turn it off again.
The optional points are research observations relative to Normal Null,
with no present-day chart correction. They are unsuitable for navigation.
The survey dates and method are retained for inspection. See
[Cysewski et al. (2019), PANGAEA.898407](https://doi.org/10.1594/PANGAEA.898407),
[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). OSEA groups
observations by cell and day and delta encodes the coordinates and depths.

For this survey only, portrayal selects the least depth per approximately
20 m geographic bin within each group. The mesh limit stays at 512 MiB.
The original 480,641 points in the eastern test cell remain grouped for
queries. The Harbor test rendered 4,118 sounding candidates with the
option enabled. Opening the same cache with the option disabled gave
zero soundings and retained all 360 other mapped points. The two builds
used the same offline viewport and software Vulkan device.

### Sylt contour source

Keller, Mohrmann, Stauffer and Baban (2025), [HE622 Sylt](https://doi.org/10.1594/PANGAEA.972153),
PANGAEA, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
The generator derived 1 m contours from the June 2023 grid, inverted
elevation, transformed to WGS84 and split paths at 8°E. These remain
available when the separate 2016 Sylt point experiment is off.
Neither survey is suitable for navigation.

## Pacific evaluation layers

The same OSEA provider, pack cache and OH7 decoder serve all regions.
The geographic SHA-256 stays the generation identity until a depth pack
is present. The combined identity hashes the slice and supplement digests.
A changed depth pack affects only the attached views. The existing
incomplete-survey water pattern and palette apply to depth areas.
Grid contours use explicit modeled labels where scale permits.

The supplementary records identify the dataset, edition, native datum
and quality. Source headers are shared at the dataset level. These grids
provide no observed point soundings. The importer rejects modeled blocks
containing points. The NIED vertical reference is unresolved and must
never be presented as MSL or a local chart datum. Unknown coverage and
coarse interpolation make the products unsuitable for navigation, safety
depth or under-keel calculations. See [installed credits](OSEA-NOTICES.md).

### Pacific visual review

These 1280 × 800 captures use a local Debian Trixie build with Vulkan llvmpipe.
Both sides use identical geography and the same executable. The revised palette
mixes one third of the community water color into submerged depth fills
while keeping the incomplete-survey pattern visible.

| View | Geography only | With evaluation depths |
| --- | --- | --- |
| Tokyo Bay | [Before](openseamap/tokyo-day-before.png) | [After](openseamap/tokyo-day-after.png) |
| Japan Trench | [Before](openseamap/trench-day-before.png) | [After](openseamap/trench-day-after.png) |
| Pacific slope, rotated and tilted relief | [Before](openseamap/slope-extra-before.png) | [After](openseamap/slope-extra-after.png) |
| Great Barrier Reef, national compilation | [Before](openseamap/reef-day-before.png) | [After](openseamap/reef-day-after.png) |
| Whitsundays | [Before](openseamap/whitsundays-day-before.png) | [After](openseamap/whitsundays-day-after.png) |
| Rottnest Island | [Before](openseamap/rottnest-day-before.png) | [After](openseamap/rottnest-day-after.png) |
| Fremantle, night | [Before](openseamap/fremantle-extra-before.png) | [After](openseamap/fremantle-extra-after.png) |

These paired captures compare the same camera and geography with and without depth layers. They illustrate portrayal at the time of capture. Check the currently installed chart for coverage, source, resolution and vertical reference.

## European depth evaluation

The same OSEA reader accepts selected Norwegian grid derivatives, Finnish inland contours, EMODnet contextual grid derivatives, TrilaWatt 10 m Wadden Sea derivatives, and the reviewed Fehmarn and SOCIB surveys. All are non-navigational supplements; partial-survey portrayal remains. Inspect a modeled feature for its dataset, edition, quality and nominal resolution in metres where available. The source record retains unverified vertical references. Never infer safe water from these contours. The [European source review](https://github.com/bareboat-necessities/osm-chart-tiles/blob/ba812db4b49bc4435f496c48a3ee8dd82d0a86d1/docs/europe-bathymetry.md) distinguishes regional models from individual surveys and local evaluations.

### Dutch channel elevations

**Partially surveyed. Not for navigation.** These RWS grids are not corrected
by Notices to Mariners. Blue shading and contours show supplementary context
only. They do not establish safe water or under-keel clearance. Gaps and abrupt
edges may indicate the limit of the source data.

The Amsterdam, Vlissingen and Marsdiep models use NAP. The IJmuiden and
Rotterdam approaches use LAT. Inspect the individual feature for the datum,
including where a chart cell contains both references. The original 1 m
channel grids are sampled at roughly 11 by 19 m for display. No raster
samples are converted to chart soundings. See [installed credits](OSEA-NOTICES.md).

## German North Sea and Baltic depth coverage

Where available, OSEA uses BSH 50 m terrain models on Coastal, Approach
and Harbor charts. The displayed values are modeled metres relative to
DHHN2016 (NHN). Do not treat them as low-water depths, individual soundings
or clearance information. The underlying surveys and digitised charts span
1985–2026. Grid spacing does not guarantee accuracy. The partial-survey
pattern remains visible. See [the source notices](OSEA-NOTICES.md).

HE622 survey cells remain independent. In the Baltic, EMODnet data in LAT
can appear alongside BSH data in NHN where the German grid ends. Inspect
the individual feature for its source and datum. Differences along a coverage
edge can reflect different references or dates.

### Source-aware OSEA depth coverage

The generator now enables appropriately generalized layers across the
physical depth bands, with shared Approach/Harbor attachments. The reader
accepts the reviewed source identities, dates, digests and original
vertical-reference strings. Existing portrayal, preparation, and download
interfaces are unchanged. No conversion to chart datum is performed.
Modeled depths stay visible for as long as their chart does, including the
zoom hysteresis at the edge of its band.
The new Baltic 10 m model has an explicitly unverified vertical datum;
the Trave model retains DHHN92; the Australian Peterborough to Port Fairy
grid retains MSL. These are model layers, not surveyed point soundings.
Refer to the [installed attribution](OSEA-NOTICES.md). As before, these
unofficial depths are not for navigation or safety decisions.

The verified Whole Japan NIED Okinawa native-window supplement retains
the mixed-source limitation and unverified vertical reference. Historical
Sydney Harbour overlays preserve EGM2008, not local low-water chart datum.
