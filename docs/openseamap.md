# OpenSeaMap and OpenStreetMap vectors

`openseamap` supplies community nautical geography and seamarks in European
waters. It uses the native Vulkan viewer, immutable chart generations, and
the same SQLite feature index as other vector providers. Inspection and
inventory identify the source as `OpenSeaMap/OSM`. OpenStreetMap attribution
appears when the viewer shows the provider. Data © OpenStreetMap contributors,
distributed under the Open Database License (ODbL). [Data licence and attribution](https://www.openstreetmap.org/copyright) · [OpenSeaMap](https://www.openseamap.org/)

## Download, prepare, and view

These commands use Monaco harbour as an example. Select the
same cache directory in each command. Prepare the IHO portrayal catalogue
while online on a fresh cache.

```sh
chart_cache="$HOME/.cache/bbn-openseamap"
chartplotter --cache-dir "$chart_cache" --list-chart-providers
chartplotter --cache-dir "$chart_cache" --download-radius=7.4262,43.7343,0.15 \
  --chart-provider openseamap --no-relief
chartplotter --cache-dir "$chart_cache" --prepare-catalogue
chartplotter --cache-dir "$chart_cache" --offline --prepare-jobs 8 --prepare-cached
chartplotter --cache-dir "$chart_cache" --offline --chart-provider openseamap \
  --area=7.418,43.728,7.439,43.746
```

The radius selects upstream source files. The unscoped preparation command
processes all eligible cached vector datasets. Add `--chart-provider openseamap`
to preparation to limit it to community data. Repeat the provider option to
combine sources, for example `--chart-provider elwis --chart-provider openseamap`.
`--chart-provider noaa` selects NOAA alone. Leaving out provider options on
a radius download enables automatic selection.

Run the radius command again to reuse cached packages from an overlapping
request. Use `--refresh` to check for newer sources, or `--offline` to check
cached sources without a network connection. The viewer can load prepared
OpenSeaMap data by area from the cache with or without an internet connection.
Dataset provenance preserves the publisher URL and any available source date.

## Coverage and source sizes

The Europe footprint follows the union of admitted regional extract polygons
from Geofabrik's GeoJSON index. It includes covered inland waterways,
coastal waters within the extract boundaries, Iceland, the Faroe Islands,
the British Isles and dependencies, Svalbard and Jan Mayen, the Azores and
Madeira, and Mediterranean islands including Cyprus. The footprint excludes
the Canary Islands, Spanish enclaves in Africa, Türkiye, Georgia, and most of
Russia. Kaliningrad is included. The [Geofabrik index](https://download.geofabrik.de/index-v1.json) describes each regional boundary. [Geofabrik extract process](https://download.geofabrik.de/technical.html)

Geofabrik publishes complete regional `.osm.pbf` files. The selector uses the
catalogue footprints to prefer practical subregion packages. Some requests
need a larger regional package to cover a missing part of the radius. A
country boundary and an extract boundary can differ because Geofabrik keeps
crossing ways and multipolygon members when generating extracts. A small
radius still downloads whole selected packages. Geofabrik's public catalogue
updates daily and its index reports geographic coverage at package granularity.
The adapter has a 2 GiB limit per transfer. If a selected package exceeds
the transfer limit or available disk space, use a smaller extract with the
required nodes and ways and supply it with the local import command.
[Public download catalogue](https://download.geofabrik.de/) · [Monaco package](https://download.geofabrik.de/europe/monaco.html)

The requested circle, the upstream package footprint, and installed geometry
describe different things. Offshore seamarks beyond upstream extract boundaries
may be missing. Source availability and chart coverage are independent of
mapping completeness within the published footprint. OpenSeaMap alone supplies
geography wherever the prepared chart includes it. A radius outside the Europe
footprint selects no OpenSeaMap packages. For a crossing radius the download
reports the share in the provider footprint, the share in the chosen sources,
and the uncovered share. [Footprint generator](../tools/update_openseamap_coverage.py)

FOSSGIS's WGS84 water polygons provide a separate vector source built from
assembled OpenStreetMap coastlines, including coastal islands as holes. The
full archive is shared across coastal requests. Its transfer was about 868 MiB
on December 11, 2026. The source archive can be replaced independently of the
regional PBF snapshot. Preparation uses those assembled polygons to separate
ocean water and land inside the exact regional footprint. Inland water comes
from the OSM extract and is drawn over that land surface. Open coastline lines
remain lines. [Marine water polygon source](https://osmdata.openstreetmap.de/data/water-polygons.html) · [WGS84 split archive](https://osmdata.openstreetmap.de/download/water-polygons-split-4326.zip)

## Import a local extract

The import command caches a raw `.osm.pbf` or OSM XML `.osm` file without
opening a window or contacting a server. Supply complete objects and their
referenced nodes and relation members. The GDAL reader can omit incomplete
multipolygons and connect retained way nodes across missing references in
malformed extracts. A filename can be reused for refreshed
data. Use `--openseamap-id ID` when successive files have different names and
represent the same coverage. Separate imports can use different IDs.

```sh
chartplotter --cache-dir "$chart_cache" --offline \
  --import-openseamap /path/to/region.osm.pbf --openseamap-id my-region
chartplotter --cache-dir "$chart_cache" --offline --prepare-jobs 8 --prepare-cached \
  --chart-provider openseamap
```

For a coastal extract, optionally provide WGS84 vector polygon files with
`--openseamap-water FILE` and `--openseamap-land FILE` in GeoJSON. Keep geographic coverage
and source provenance with those files. The optional surfaces and OSM extract
are staged together for the same preparation path. OSM supports holes in
water and land polygons through closed ways and multipolygon relations. [GDAL OSM reader](https://gdal.org/en/stable/drivers/vector/osm.html) · [FOSSGIS land polygons](https://osmdata.openstreetmap.de/data/land-polygons.html)

Preparation writes normalized records and paged render data with the shared
worker pool. An unchanged input and filter policy reuse the indexed generation
and prepared mesh. A refreshed import becomes visible after the feature index
and render cache validate. The previous usable generation remains available if
refresh or preparation fails. Use `--profile` for preparation worker activity.

## Retained nautical content

The importer selects navigation-related features and useful chart geography
before indexing records. It retains original IDs and accepted source tags for
inspection. At 1:15,000 and closer it draws a limited strip of local streets
and building footprints as shoreline context. The importer clips eligible
street lines to the 50 m shore zone and selects nearby compact building
footprints. It stores these two classes with geometry and OSM identity.
Names, addresses, road classifications and route references, building
descriptions, and business tags are excluded from both classes. Street and
building geometry beyond the shoreline criteria is discarded along with
shops, restaurants, and unrelated service points.

An identified navigation crossing retains its chart attributes and dedicated
structure name. A lighthouse retains its nautical attributes when its OSM
feature also carries building tags. Both stay in the nautical classes.

The filter is versioned as `nautical-2`. Geographic-name admission uses the
object's class and nearby accepted water and coastline geometry. Named seas,
bays, straits, headlands, and islands can be admitted on their geographic
class. Cities, towns, villages, and hamlets are shown at progressively
closer scales. Ordinary settlement and summit names qualify only near
retained waters and coastlines.

| Ordinary named feature | Water or coast proximity | Maximum display scale denominator |
| --- | ---: | ---: |
| City | 12 km | 750,000 |
| Town | 6 km | 350,000 |
| Village | 2.2 km | 130,000 |
| Suburb | 2.2 km | 130,000 |
| Hamlet | 900 m | 50,000 |
| Summit at least 300 m high | 8 km | 220,000 |

Accepted features can keep an ordinary `name` and `name:en`, a maritime
`seamark:name`, or an identified crossing's `bridge:name`. On a road or rail
bridge, the dedicated structure name or seamark name supplies the label. The
retained ordinary tags are selected values of `natural`, `place`, `waterway`,
`water`, `man_made`, and the nautical cases of `landuse`, `leisure`, `lock`,
`ship`, `boat`, `tidal`, `bridge`, and `bridge:movable`. Numeric `ele` on peaks
and numeric `depth` and `maxdraught` are attributed observations. Recognized
seamark namespaces retain a bounded set of classification, identification,
shape, colour, light, visibility, notice, clearance, status, and related
nautical fields. Numbered light fields are subject to the same rules. Raw tag
strings and dependency objects remain outside the normalized store and search
indexes. The original cached file retains the upstream input.

| OSM geometry or seamark family | Native treatment and limits |
| --- | --- |
| Coastlines, islands, land and water polygons, rivers, lakes and canals | Coastline and land palette, blue water polygons, and source names for water bodies. Thin lines follow mapped river and canal banks and their island boundaries. Polygon rings preserve islands and holes where source topology supplies them. |
| Tidal channels, fairways, leading lines and recommended tracks | Thin outlines follow mapped channel and fairway polygons. Navigation lines and recommended tracks retain their source geometry, supported categories, and bearings. Navigation depth stays unknown. |
| Lateral, cardinal, isolated-danger, safe-water and special-purpose marks | Recognized buoy or beacon classes use the shared point-symbol catalogue. Supported shape, colour, pattern and topmark mappings use source values. |
| Lighthouses and major, minor and attached lights | Lighthouses retain landmark geometry and names. Shared light portrayal uses supported characteristics, colours and sectors. Numbered source light attributes are associated with a stable source object. |
| Harbours, marinas, anchorages, piers, and breakwaters | Nautical facilities, point marks, structures and names from chart-relevant tags. |
| Bridges, locks and inland notices | Source crossing geometry and available navigation clearances, opening properties and marking attributes. Unmapped inland symbols use the provider fallback. |
| Seas, bays, headlands, islands, terrain and settlements | The ingestion policy retains chart-relevant names and applies proximity and prominence criteria to settlements and terrain. The normal scale hierarchy and decluttering apply to admitted labels. |
| Shoreline streets and building footprints | `OpenSeaMapShorelineRoad` and `OpenSeaMapShorelineBuilding` supply unlabelled context. One-pixel street strokes and muted building areas sit below the navigation aids and use the active chart palette. |
| Unsupported nautical attributes | Permitted source attributes remain available for inspection where there is no faithful symbol mapping. |

OpenSeaMap water is light blue in the day palette, with subdued blue variants
for dusk and night. Depths are unknown.
Depth-related tags can describe an individual source object. They supply no
surveyed soundings, contours, safe-water classification, or seabed geometry.
Official chart coverage retains priority over community portrayal. Nearby
and text queries distinguish community and official source records. The
viewer hides community point marks covered by the prepared official chart
and draws identical coincident community annotations once in overlapping
extracts. [Seamark schema](https://wiki.openstreetmap.org/wiki/Seamarks) · [OpenSeaMap lights](https://wiki.openstreetmap.org/wiki/Seamarks/Lights) · [Bridge attributes](https://wiki.openstreetmap.org/wiki/Seamarks/Bridges)

## Verify indexing and compare views

The `chart-query` utility reads the installed inventory and actual feature
database. Use your selected `--feature-db` path if you supplied one during
preparation. Here are queries for the Monaco example.

```sh
chart-query "$chart_cache/chart-inventory.sqlite" inventory installed
chart-query "$chart_cache/features.sqlite" search 'Monte Carlo'
chart-query "$chart_cache/features.sqlite" nearby 7.4262 43.7343 1
chart-query "$chart_cache/features.sqlite" point 7.4262 43.7343 --all-pages
```

An analytical point query can return exit status `3` with `coverage-gap` while
still listing community observations and their source attributes. Only
eligible official coverage contributes to the navigation coverage status.

SQLite can independently verify active normalized rows, encoded geometries,
retained attributes, and spatial and text index membership. Run this from the
cache directory with `sqlite3 -readonly features.sqlite`.

```sql
ATTACH 'chart-inventory.sqlite' AS inventory;
SELECT d.cell, d.standard, d.fingerprint, count(*) AS features,
       count(f.geometry) AS geometries, count(e.id) AS spatial_rows,
       count(t.rowid) AS text_rows
FROM inventory.head AS h
JOIN inventory.revision AS r ON r.id = h.active
JOIN dataset AS d ON d.source = r.source AND d.member = r.member
                 AND d.fingerprint = r.fingerprint
JOIN feature AS f ON f.dataset_id = d.id
LEFT JOIN feature_extent AS e ON e.id = f.id
LEFT JOIN feature_text AS t ON t.rowid = f.id
WHERE h.collection = 'installed' AND d.standard = 'OpenSeaMap/OSM'
GROUP BY d.id;
```

The CI comparison archive includes Suomenlinna harbour in Helsinki, the
Amstel and Magere Brug in Amsterdam, Warnemünde harbour, the Malchow drawbridge
and inland waterway, and Mirower See and its island.
The independent reference uses JOSM 19700 with its standard OpenStreetMap
rendering and the OpenSeaMap INT-1 style. It reads the original snapshot,
including the named streets, addresses, and general-map content. The BBN
panel shows only the eligible near-shore road lines and building footprints
in addition to nautical content. The coastal views use the same separately
pinned FOSSGIS land and ocean-water polygon crops in both panels.
The manifest records source digests, effective projected bounds, filter and
renderer versions, and accepted and excluded examples for each view.
[Published comparison gallery](https://github.com/bareboat-necessities/bbn-chartplotter/blob/chart-comparisons/openseamap/README.md) · [Comparison workflow](../.github/workflows/native-portrayal-comparison.yml) · [Opt-in sanitizer suites](runtime-reliability.md)
