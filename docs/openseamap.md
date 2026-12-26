# OpenSeaMap community charts

**For evaluation only. Unsafe for navigation.** The staggered blue dashes
mark water with unknown depth. Community coverage cannot establish hydrographic survey coverage in a
navigation query. Optional charted depths are experimental and do not constitute an official ENC. The source model
uses S-101 feature names and has provisional mappings.

The `openseamap` provider reads three independent OSEA v7 catalogs. Choose a region for a full download, or combine the options. Add `--offline` to check the saved catalogs and packs.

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

Overview and General include continuous OSMSHP coverage across the European envelope. Coastal covers 1.25° cells with published detail. Approach and Harbor concentrate on the coast and selected lower rivers, including the Thames, Rhine delta, Neva and lower Danube. Detailed inland coverage includes Lakes Ladoga, Onega, Peipus and Pskov, selected British and French canal sections and city waterfronts including Paris, Prague, Geneva and Zurich. Elsewhere inland, coverage generally stops at General. A mapped connection to the sea does not establish navigability. The [detail mask](https://github.com/bareboat-necessities/osm-chart-tiles/blob/414b445febb914e1e4f19b8208d13aecf7f68ba4/config/detail-exclusions.json) defines the exclusions from bands 4 and 5. The European catalog and unique packs together are limited to 1 GB. Disk usage can be higher after chart preparation or when older packs remain cached. Harbor includes port, marina, dock and slip detail and stays active at closer zoom. Approach uses a checked subset of the surface vertices. Harbor keeps every surface vertex. Approach and Harbor round coordinates to 0.11 m, Coastal to 1.1 m, General to 2.8 m and Overview to 11 m.

Each quarter-degree cell shares one compressed slice across its available detail views. Changing between those views can reuse one download. The logical cell ID keeps a distinct band number for selection, feature search and prepared meshes. Official vector coverage takes
priority, including more detailed cells that fill gaps. Community tiles draw
underneath. Use repeated `--chart-provider` arguments to choose a specific set.

```sh
chartplotter --list-chart-providers
chartplotter --chart-provider elwis --chart-provider openseamap --view=12.33,53.43,12.48,53.51
chartplotter --chart-provider openseamap --area=12.315,45.402,12.37,45.45
chartplotter --chart-provider openseamap --chart-cell openseamap:b5_247500000_600000000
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
packages are under `providers/openseamap` in that directory. The regional
catalog uses `europe-catalog-v7.json.zst` with its own refresh state. Download
the required areas once online before using this layout offline.

BBN validates each selected tile's SHA-256 and uses the upstream OSEA 7
reader to stream its band-specific surface and thematic records into the feature
store and prepared mesh. This avoids raw OSM imports and a second shoreline
download. Each band has its own cached chart identity. On filesystems supporting hard links, prepared views share the verified source bytes. BBN reads the inspection stream as well as the core geometry so object queries retain nautical tags and UTC Unix timestamps. Each tile carries its own shared shoreline coordinates. Overview, General and Coastal use OpenCPN Low, Medium and High respectively. Scale limits are numeric and object details omit the generator’s visibility explanations. Minor roads and small isolated lakes may be omitted. OSEA 7 requires a fresh download of each area. Earlier catalog files,
tile packs and installed generations cannot supply offline selection,
search results or rendering. For an incompatible feature index or inventory, follow the [fresh database instructions](feature-storage.md#format-and-rebuild).

Stop older Chartplotter processes before using this cache with OSEA 7.
Installed tile identities share one inventory across versions. If you run
an older binary again, give it a separate `--cache-dir` so it cannot
replace the active charts in the OSEA 7 cache. This version does not read
OSEA 6 catalogs, packs or `.osea` files.

When only incompatible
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
visible row of buildings in dense waterfronts. The [selection rules](https://github.com/bareboat-necessities/osm-chart-tiles/blob/414b445febb914e1e4f19b8208d13aecf7f68ba4/docs/model.md#dense-waterfronts)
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
These thresholds are provisional. Full-region CLI downloads retain bulk
pack verification.

A sibling .ranges file uses the original pack offsets. Readers take the pack
lock and accept only slices matching the catalog digest. An interrupted write
cannot validate as a complete pack. A valid full response to a range request
can be installed as the pack after whole-file verification. The partial
container is discarded when the complete pack is installed. File length
alone does not indicate the number of valid or physically allocated bytes.

## Depth supplements

When opening a standalone `.osea` file, BBN treats a sibling `.oh7` file as part of the same input. Overview, General and Coastal accept only modeled contours and areas, with a 4 MiB companion limit. A malformed or incompatible companion fails preparation. To open geography alone, place the geographic file in a directory without that companion. For regional downloads, BBN also checks each modeled companion’s digest, source identity and attribution against the catalog.

Prepared features use the current chart vocabulary. If reverting to an older build, use a fresh cache or restore its matching feature database, inventory and meshes together. Replacing the catalog alone leaves the newer prepared features installed.

Each physical tile may reference a range of a depth pack. Tiles of one 15° area share these packs, so BBN requests only the range it needs. Approach and Harbor share one physical tile.
The reader verifies its size and digest, retains the source as a companion to
the geographic input and includes both files in the prepared generation fingerprint.
The entry is optional. Previews can display geographic data before the refinement
worker obtains depths. The bulk region command processes each depth digest once.
Local evaluation catalogs have no public supplement download path.

For local validation, copy a private candidate catalog into the provider cache
as europe-catalog-v7.json.zst and its geographic and depth packs into packages.
Keep the cache separate from production. Run the product checker directly on
the original catalog with the packs alongside it. For a three-cell offline sample use

```sh
chartplotter --cache-dir "$cache" --offline --prepare-only --prepare-jobs 2 --profile \
  --no-relief --chart-provider openseamap --chart-cell openseamap:b5_47500000_530000000 \
  --chart-cell openseamap:b5_37500000_515000000 --chart-cell openseamap:b5_85000000_537500000
```

The corresponding test cells are Texel, Zeeland and Cuxhaven. Soundings stay grouped
in 3D MultiPoint geometry through feature indexing. Depth areas use native contour
and interval attributes. Separate quality and survey polygons support metadata lookup.
Do not treat a nearby sounding as an observation at the cursor. The base water pattern
remains conservative where coverage cannot be established. Source rights and datum
reconciliation are still under review. These experimental packs are unsuitable for navigation.

### Local candidate measurements, December 21, 2026

Linux amd64, Debian 13, debug build (-O0), two workers, offline. Each cold run
used a fresh cache with the portrayal ZIP and candidate packs installed.
Warm runs immediately repeated the command above. Elapsed time includes
process startup. WAL is the maximum combined file length sampled at 30 ms
intervals, which is different from cumulative writes. Prepared bytes exclude
the provider directory. Each measurement is a single run under variable load.

| Three Harbor cells | Cold s | Warm s | SQLite bytes | Peak WAL bytes | Mesh bytes | Prepared bytes |
|---|---:|---:|---:|---:|---:|---:|
| Geographic base | 13.40 | 0.305 | 9625600 | 8446064 | 5729824 | 22387207 |
| Depths with repeated source headers | 65.17 | 0.425 | 61202432 | 50276424 | 46604959 | 127409065 |
| Depths with shared source headers | 55.62 | 0.363 | 39845888 | 30117264 | 46604959 | 106052527 |

The final run retained 32,238 Texel and 36,392 Zeeland soundings. Cuxhaven
had no depth supplement. A point query at 4.864 E, 53.028 N returned an
incomplete 20–30 m interval. The separate nearest-sounding query reported
a point 29.60 m away, preserving the distinction between position and depth.
These are evaluation results only. They do not establish current depth,
safe passage, Raspberry Pi performance or equivalent full-market coverage.

### Live byte-range transport check

A Linux amd64 test harness linked the BBN download implementation directly.
It supplied the Cuxhaven byte descriptor from the published pre-migration
pack without decoding the old tile. TLS verification used the workspace
CA bundle. The new fetchOseaRange path followed the release redirect and
received HTTP 206 for bytes 15005150–15219020 of 33470175. It checked the
213871-byte payload against the tile SHA-256 and wrote the range container.
This saved 99.36% of body bytes relative to fetching that complete asset.
One cold run took 7.276 s. Three immediate cachedOseaSlice checks took
0.412, 0.167 and 0.137 ms with a warm filesystem cache. These timings
exclude preparation, rendering and catalog retrieval. Live regional
checks remain dependent on production publication.

### Three-cell write audit

These separate runs used two preparation workers on Linux amd64 with
a debug build, the same Texel, Zeeland and Cuxhaven Harbor cells, and a
fresh workspace volume cache for each cold pass. The final rows use
consecutive edges and spatial grouping. An immutable depth pack is hard
linked into staging where supported, with a copy fallback. Warm passes
use the installed generation.

| Input | Cold s | Warm s | Peak RSS MB | WAL writes MB | Linux write_bytes MB | Prepared MB |
|---|---:|---:|---:|---:|---:|---:|
| Geography | 13.45 | 0.350 | 147.58 | 10.93 | 70.08 | 22.39 |
| Initial edges, shared headers | 61.22 | 0.363 | 147.99 | 49.80 | 567.50 | 106.05 |
| Grouped edges, shared headers and staging links | 64.82 | 0.397 | 148.14 | 49.50 | 540.88 | 101.12 |

The process counters were sampled every 10 ms from /proc. The WAL column
counts successful pwrite64 bytes on paths ending in -wal. The final cold
pass wrote 49,503,632 WAL bytes in 31,740 calls with 33 process-wide
fdatasync calls. Peak WAL file size was 30,187,304 bytes. The final warm
pass issued no WAL writes. Linux write_bytes is a sampled kernel counter,
not device-level flash wear. Prepared sizes count apparent file lengths
and exclude the provider directory. Concurrent verification and variable
machine load affect timing. No cold speed improvement is established.

### Offline slice discovery

A second test staged only the Cuxhaven v6 detail slice in a sparse range
container at byte 7,257,299. No complete pack was present. With networking
disabled, --prepare-cached found both Approach and Harbor and completed
2/2 meshes in 5.470 s cold and 0.188 s warm on the debug build. The
application tests also exercise an idle offscreen sweep from a full pack
and from a slice, and reject same-length corruption during discovery.

### Historical survey contours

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

### Full Pacific candidate preparation

[Candidate artifacts](https://github.com/bareboat-necessities/osm-chart-tiles/actions/runs/50862377965)
were checked against their catalog asset digests. Linux amd64 Release
build 849 used four workers, local geographic packs, a fresh feature
database and no relief. Repeat the command with the same cache for
the warm pass. These measurements precede the Sylt option. There were
no depth packs in either Pacific candidate.

```sh
chartplotter --cache-dir "$cache" --feature-db "$cache/features.sqlite" --offline --no-relief --chart-provider openseamap --prepare-cached --profile --prepare-jobs 4
```

| Region | Physical tiles | Logical charts | Pack bytes | Catalog bytes | Cold seconds | Warm seconds | Peak RSS KiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Japan | 908 | 1,633 | 84,166,232 | 481,541 | 58.03 | 0.80 | 291,460 |
| Australia | 2,017 | 3,582 | 79,292,667 | 1,030,499 | 78.87 | 1.64 | 283,212 |

| Region | SQLite bytes | Sampled peak WAL bytes | Mesh bytes | Cold filesystem output bytes | Warm filesystem output bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Japan | 531,324,928 | 279,517,344 | 445,020,539 | 3,300,179,968 | 188,416 |
| Australia | 385,372,160 | 277,708,664 | 459,743,974 | 3,125,301,248 | 294,912 |

Wall time includes process startup. Filesystem output uses Linux child
resource accounting in 512-byte blocks. WAL totals are sampled at
200 ms intervals and measure concurrent file size. Physical microSD
writes and native Pi timings remain unmeasured.

### Release validation for supplements

The product check downloads declared depth packs alongside geographic packs
and requires every referenced companion to be present during extraction.
Ordinary interactive loading can still show geography before a supplement
arrives. The upstream [source review](https://github.com/bareboat-necessities/osm-chart-tiles/blob/414b445febb914e1e4f19b8208d13aecf7f68ba4/docs/hydro-rights.md)
lists the specific licensing and use conditions for the two German BSH
products, the Dutch IENC inputs and both HE622 surveys. The public candidate
includes historical MSL contours from Helgoland and west of Sylt.
Keller, Mohrmann, Stauffer and Baban (2025), [HE622 Sylt](https://doi.org/10.1594/PANGAEA.972153),
PANGAEA, [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
The generator derived 1 m contours from the June 2023 grid, inverted
elevation, transformed to WGS84 and split paths at 8°E. These remain
available when the separate 2016 Sylt point experiment is off.
Neither survey is suitable for navigation.

### Full Europe preparation

Linux amd64, build 852, offline with four jobs and relief disabled.
This test used the complete geography and Helgoland supplement before
the two additional Sylt contour cells. All 19,281 logical charts prepared
in 602.47 s cold and 21.32 s warm. Cold peak RSS was 512,156 KiB.
SQLite files totaled 5,739,089,920 bytes, sampled peak WAL 302,647,024
bytes, meshes 4,670,497,526 bytes. Process block output was 43,576,250,368
bytes cold and 1,155,072 bytes warm (Linux ru_oublock × 512).
These figures exclude source downloads and do not measure SD card wear.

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

### Offline preparation measurements for Pacific depth layers

Single Debian Trixie amd64 runs on a shared executor with tmpfs, four
workers and a 768 MiB preparation budget. Each pair used the same full
geographic inventory. The first pass used empty preparation storage and the
second reused it. Run with the selected region alone in the cache.

```sh
chartplotter --cache-dir "$cache" --offline --chart-provider openseamap \
    --prepare-jobs 4 --prepare-memory-mib 768 --prepare-cached
```

| Metric | Australia geography | Australia with depths | Japan geography | Japan with depths |
| --- | ---: | ---: | ---: | ---: |
| Logical views | 3,582 | 3,582 | 1,633 | 1,633 |
| Cold seconds | 33.43 | 37.92 | 40.43 | 40.00 |
| Cold views per second | 107.2 | 94.5 | 40.4 | 40.8 |
| Warm seconds | 1.034 | 0.913 | 0.461 | 0.684 |
| Cold maximum RSS KiB | 257,668 | 257,956 | 273,040 | 271,636 |
| SQLite feature shards, bytes | 375,496,704 | 456,151,040 | 533,254,144 | 550,248,448 |
| Mesh files, bytes | 459,743,974 | 510,264,646 | 445,020,539 | 458,308,698 |

All four runs used the same local GCC build at `-O1`, including the
water mask and shared metadata. Each cache had one mesh per logical
view. Mesh sizes sum only `.mesh` files. The feature sizes sum the
SQLite database files after closing the process. Elapsed time includes
process startup. The tmpfs runs cannot establish physical disk writes.
Small timing differences are inconclusive. The earlier builds repeated
source details on each feature and used 478,089,216 bytes of feature
storage in Australia and 560,205,824 bytes in Japan.

Removing the supplement for
`b2_900000000_-600000000.osea` and then restoring it changed exactly one
Australian inventory entry on each pass. No Raspberry Pi or Windows timing
is inferred from these runs.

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

The capture script covers 24 Pacific locations plus five alternative views.
The EPSG:3857 bounds matched in all 29 pairs.
Exactly 22 pairs differed in pixel values. Sydney Harbour, Sydney Heads,
Pittwater, Fukuoka, Nagasaki, Kobe and Yokohama were unchanged. A coarser
band may contain depth contours while the harbor view lacks suitable data.
Fukuoka, Nagasaki, Cairns, the Whitsundays and Moreton Bay had rectangular background gaps
in both phases. These remain open geographic coverage issues. The survey
pattern remains visible, including offshore. Deep contour lines can be
unlabeled at overview scale. These captures cannot validate navigational
accuracy or establish complete coverage.

### What the polygons cover

Measured against the mapped water in each logical view of the same
candidate catalogs. The bands overlap geographically, so do not add rows.
Missing polygons include depths below the first admitted contour, inland
water, gaps in source footprints and bands where the grid cannot support
that detail. An area with a model still lacks a verified chart sounding.

| Band | Australia covered | Australia without areas | Japan covered | Japan without areas |
| --- | ---: | ---: | ---: | ---: |
| Overview | 14.68% | 85.32% | 34.83% | 65.17% |
| General | 70.58% | 29.42% | 36.88% | 63.12% |
| Coastal | 78.67% | 21.33% | 90.72% | 9.28% |
| Approach | 2.75% | 97.25% | 0% | 100% |
| Harbor | 2.75% | 97.25% | 0% | 100% |

For each logical view, decode the UnsurveyedArea surface, preserve its
holes and intersect it with the union of DEPARE polygons per source.
Sum spherical areas from longitude and the integral of the sine of
latitude along each linear boundary, using a 6,371.0088 km radius.
Divide by the corresponding sum of water areas. These figures describe
the catalog footprint at each band, including its offshore margins.

| Coastal source | Reference | Water under polygons, km² | Resolution caveat |
| --- | --- | ---: | --- |
| Australia national | MSL | 1,664,519 | 250 m nominal, mixed source quality |
| Perth | MSL | 96,682 | 30 m nominal before resampling |
| Japan GEBCO | MSL | 469,759 | 15 arc seconds with variable native resolution |
| Japan NIED east | Unspecified | 207,043 | Mixed native grids |
| Japan NIED Sea of Japan | Unspecified | 94,141 | Mixed native grids |
| Japan NIED Nankai | Unspecified | 222,443 | Mixed native grids |

The independent rasters and simplified coasts disagree locally. In Coastal
band, roughly 19 km² in Australia and 1,040 km² in Japan fell outside the
decoded water surface. During import, BBN clips modeled contours and areas
to the current view's water polygons using a prepared spatial index.
This leaves both downloadable databases unchanged. The resulting local
geometry is a display aid. No conversion of vertical reference is implied.

### Viewport payloads

These are the exact compressed slice lengths and attached OH6 lengths
from the candidate catalogs for views whose logged preprocessing IDs
accounted for every loaded chart. Count the shared detail slice once.
Network transfers also depend on cache contents, range coalescing, pack
promotion, the catalog and HTTP overhead. The table measures payload
bytes available on disk and excludes those transfer effects.

| View | Physical slices | Geography bytes | Depth bytes |
| --- | ---: | ---: | ---: |
| Sydney | 4 | 1,911,288 | 0 |
| Port Phillip | 2 | 629,502 | 11,228 |
| Whitsundays | 3 | 786,857 | 110,741 |
| Great Barrier Reef | 1 | 63,673 | 110,164 |
| Fremantle | 6 | 936,412 | 140,099 |
| Tokyo Bay | 3 | 754,279 | 79,592 |
| Yokohama | 10 | 3,872,320 | 0 |
| Seto Inland Sea | 4 | 848,773 | 304,530 |
| Okinawa | 4 | 407,959 | 65,953 |
| Japan Trench | 1 | 219,978 | 94,361 |

### European depth evaluation

The same OSEA reader accepts selected Norwegian grid derivatives, Finnish inland contours, EMODnet contextual grid derivatives, TrilaWatt 10 m Wadden Sea derivatives, and the reviewed Fehmarn and SOCIB surveys. All are non-navigational supplements; partial-survey portrayal remains. Inspect a modeled feature for its dataset, edition, quality and nominal resolution in metres where available. The source record retains unverified vertical references. Never infer safe water from these contours. The [European source review](https://github.com/bareboat-necessities/osm-chart-tiles/blob/414b445febb914e1e4f19b8208d13aecf7f68ba4/docs/europe-bathymetry.md) distinguishes regional models from individual surveys and local evaluations.

For SDK and viewer regression checks, use `[osea-published-views]` in the PR description or run `bash tools/storage/osea_views.sh europe --published` in the workflow environment. It checks every chart and depth slice against the matching producer inventory and validates the depth files against the pinned source registry. The after cache retains the released client catalog. This keeps regional rendering and cold and warm preparation measurements independent of the availability of upstream raw survey servers. Both modes acquire released charts online, then compare identical offline viewports. The `[osea-views]` marker takes precedence and additionally regenerates missing model groups from live raw sources.

Run `bash tools/storage/osea_views.sh europe` in the rendering workflow environment for paired offline captures. It requires a complete released geography catalog. The before cache omits depth references. The after cache keeps existing survey supplements and uses the pinned generator for uncovered cells. Compare all views, including the night, rotated and tilted examples, against land and survey boundaries before release.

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
