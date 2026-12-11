# OpenSeaMap and OpenStreetMap vectors

`openseamap` supplies community nautical geography and seamarks in Europe
and eastern and southern Australia. It uses the native Vulkan viewer,
immutable chart generations, and the shared SQLite feature index. Inspection and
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

The same steps apply in Australia. Use `--download-radius=144.905,-37.864,2`
for Melbourne's Hobsons Bay and `--download-radius=138.485,-34.789,2` for
Port Adelaide. Preparation makes the downloaded features available in
`features.sqlite` and records the installed generations in `chart-inventory.sqlite`.

On a fresh cache, `--prepare-catalogue` first requests the signed IHO S-101
2.1.0 ZIP from the IHO Registry. If the registry download fails, BBN fetches a
pinned archive from the IHO's official GitHub repository and checks that
archive against its own SHA-256. Its 1,038 portrayal files match the signed
archive byte for byte. Either source produces the same prepared catalogue
identity. You can also pass either verified ZIP via `--catalogue FILE`.
[IHO Registry download](https://registry.iho.int/cmm/downLoad.do?idx=1138) · [Pinned IHO catalogue source](https://github.com/iho-ohi/S-101_Portrayal-Catalogue/tree/05063500e898544c90078ab78a61efc72b7e62f3/PortrayalCatalog)

## Coverage and source sizes

The provider footprint follows the union of admitted regional extract polygons
from Geofabrik's GeoJSON index. European coverage includes inland waterways,
coastal waters within the extract boundaries, Iceland, the Faroe Islands,
the British Isles and dependencies, Svalbard and Jan Mayen, the Azores and
Madeira, and Mediterranean islands including Cyprus. The footprint excludes
the Canary Islands, Spanish enclaves in Africa, Türkiye, Georgia, and most of
Russia. Kaliningrad is included. Australian coverage uses the Queensland,
New South Wales, Victoria, South Australia, and Tasmania extracts, including
their published coastal waters and inland waterways. The selector can use the
smaller Australian Capital Territory extract for requests it covers.
[Geofabrik index](https://download.geofabrik.de/index-v1.json) · [Australian state extracts](https://download.geofabrik.de/australia-oceania/australia/) · [Geofabrik extract process](https://download.geofabrik.de/technical.html)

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
geography wherever the prepared chart includes it. A radius outside the provider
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
malformed extracts. GDAL can also absorb a separately tagged closed way into
a multipolygon's outer ring when `area=yes` or another polygon tag causes the
driver to classify the way as an area. For recognized seamark areas returned
as lines, BBN builds polygons from already closed source rings. Debian
Trixie's GDAL 3.10.3 uses dynamically sized HSTORE tag output. Preparation
stops if GDAL reports that it truncated source tags, or if a multipolygon
record reaches the legacy 255-tag area-way limit and completeness is
ambiguous. The previous usable generation stays available.

A filename can be reused for refreshed data. Use `--openseamap-id ID` when
successive files have different names and represent the same coverage.
Separate imports can use different IDs.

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
The zone follows mapped coastlines and water polygon rings, including islands.
Eligible street ways include primary, secondary, tertiary, unclassified,
residential, living street, service and pedestrian roads outside tunnels and
underground segments. Building footprints must measure 8–15,000 m² and
span at most 180 m along either axis.
Names, addresses, road classifications and route references, building
descriptions, and business tags are excluded from both classes. Street and
building geometry beyond the shoreline criteria is discarded along with
shops, restaurants, and unrelated service points.

An identified navigation crossing retains its chart attributes and dedicated
structure name. A lighthouse retains its nautical attributes when its OSM
feature also carries building tags. Both stay in the nautical classes.

The filter is versioned as `nautical-4`. Geographic-name admission uses the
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
| Other named summit | 3 km | 220,000 |

Accepted features can keep an ordinary `name` and `name:en`, a maritime
`seamark:name`, or an identified crossing's `bridge:name`. On a road or rail
bridge, the dedicated structure name or seamark name supplies the label.
Numeric `ele` on peaks and numeric `depth` and `maxdraught` are attributed
observations. In European coverage, source objects GDAL exposes with usable
geometry and any `seamark:*`
tag retain the original seamark fields for inspection, including unrecognized
values, numbered light fields, and objects without `seamark:type`. Supported
values also populate normalized nautical attributes. Record size remains
subject to the ingestion memory budget. The original cached file retains the
upstream input. Unused geometry dependencies and unrelated ordinary tags
remain outside the normalized store and search indexes.

### Ordinary OSM tags

Ordinary tags qualify through their nautical context and applicable geometry.
The importer uses mapped coastlines, inland water geometry, and marine water
polygons supplied with the extract to assess that context. Dedicated
seamark fields and supported nautical attributes remain available for
inspection. General street names, addresses, and unrelated retail or building
metadata stay outside the chart index.

| Family | Source tags and chart context |
| --- | --- |
| Coast and water geography | `natural=coastline`, `bay`, `strait` and `place=sea`, `ocean`, `island`, `islet`. Mapped shore geometry and geographic names follow their source classes. |
| Inland and tidal waters | `waterway=river`, `canal`, `stream`, `fairway` and `natural=water` with `water=river`, `canal`, `lake`, `lagoon`, or `reservoir`. Source line and polygon geometry defines the water and banks. |
| Coastal formations and hazards | `natural=reef`, `shoal`, `rock`, `bare_rock`, `cliff`, `mud`, `sand`, `shingle`, `beach`, or `wetland` with `wetland=tidalflat` or `saltmarsh`. A qualifying `historic=wreck` retains a community wreck observation with unknown submergence. |
| Harbours and shoreline structures | `leisure=marina`, `harbour=yes`, `landuse=harbour`, `industrial=port`, and `man_made=pier`, `breakwater`, `groyne`, `quay`, or `embankment`. Mapped harbour areas, structures, and names keep their own identities. |
| Mooring, boat access, and navigation works | `mooring=yes`, `private`, `public`, or `commercial`, `leisure=slipway`, `waterway=lock_gate`, `dam`, `weir`, or `waterfall`, and `lock=yes`. The adapter preserves the actual position and geometry of works or hazards. |
| Marine facilities and rescue | `waterway=fuel`, vessel-accessible `amenity=fuel`, and marine `amenity=boat_rental`, `boat_storage`, `shop=chandlery`, or `emergency=lifeguard`, `marine_rescue`. These classes require a relationship to mapped waters. |
| Bridge and overhead crossings | `bridge=yes`, `movable`, `swing`, `bascule`, or `lift`, `man_made=bridge`, `power=line` or `minor_line`, and tagged `aerialway` crossings. Nautical context and water-crossing geometry determine eligibility. |
| Underwater infrastructure | `man_made=pipeline` and `power=cable` with `location=underwater` or `submarine=yes` retain the explicitly tagged underwater route geometry. |
| Offshore structures and conspicuous landmarks | `man_made=lighthouse`, `offshore_platform`, and `power=generator` with `generator:source=wind` and `location=offshore`. The `man_made` values `water_tower`, `tower`, `chimney`, `mast`, and `flagpole` qualify within 1 km of mapped water. `building=church` and `historic=monument` qualify within 650 m. Named `natural=peak` points use the proximity limits above. |
| Ferries and restricted waters | `route=ferry`, `amenity=ferry_terminal`, `boundary=protected_area` with `marine=yes`, `landuse=military` affecting water, and `access=no` or `boat=no` on mapped water polygons. The original tags supply the scope of the restriction. |

The importer clips overhead lines, aerialways, marine reserves, and ordinary
military areas to mapped water polygons from OSM or supplementary marine data.
Vessel services, ferry landings, moorings, and embankments qualify within
300 m of mapped water or coast. The same distance applies to ordinary shore
hazards and sediments, and to rock or historic wreck observations that lack
an explicit underwater or offshore tag. Reef, shoal, and explicitly tagged
offshore structures qualify on their source classes. A standalone `lock=yes`
feature qualifies within 50 m of mapped water.

On an ordinary highway, railway, or overhead obstruction, BBN retains
`maxheight` as source information. On the lower waterway it can describe
vessel headroom. Clearance for the crossing itself comes from a vessel
clearance tag such as `maxheight:marine` or a seamark bridge clearance.
[OSM `maxheight`](https://wiki.openstreetmap.org/wiki/Key:maxheight) · [Inland navigation tags](https://wiki.openstreetmap.org/wiki/Inland_navigation#Limitations) · [Nautical bridge clearances](https://wiki.openstreetmap.org/wiki/Seamarks/Bridges#Clearances)

### Portrayal mapping

| OSM geometry or seamark family | Native treatment and limits |
| --- | --- |
| Coastlines, islands, land and water polygons, rivers, lakes and canals | Coastline and land palette, blue water polygons, and source names for water bodies. Thin lines follow mapped river and canal banks and their island boundaries. Polygon rings preserve islands and holes where source topology supplies them. |
| Tidal channels, fairways, leading lines and recommended tracks | Thin outlines follow mapped channel and fairway polygons. Navigation lines and recommended tracks retain their source geometry, supported categories, and bearings. Navigation depth stays unknown. |
| Ferry routes, two-way routes, and traffic separation | `ferry_route`, `route=ferry`, `two-way_route`, and the `separation_*` seamark types retain mapped geometry. Shared S-101 rules provide route and area styles. Traffic arrows follow source bearings and rotate with the chart. Missing bearings leave directional information unspecified. |
| Lateral, cardinal, isolated-danger, safe-water and special-purpose marks | Recognized buoy or beacon classes use the shared point-symbol catalogue. Supported shape, colour, pattern and topmark mappings use source values. Explicit non-IALA systems, including CEVNI, retain their attributes and use the community fallback. |
| Lighthouses and major, minor and attached lights | Lighthouses retain landmark geometry and names. Shared light portrayal uses supported characteristics, colours, flash groups, periods, ranges, bearings, and sectors. Numbered light components retain the link to their source object. |
| Wrecks, rocks, obstructions, and restricted waters | Mapped seamarks use the shared chart symbols. Ordinary reef, shoal, rock, and historic wreck tags use outlines or neutral information marks and keep their original source meaning. Intertidal areas use the chart's intertidal colour and sediments use land colours. Sourced restrictions and depth-related fields remain attributable to the community source. |
| Submarine cables and pipelines | `cable_submarine`, `cable_area`, `pipeline_submarine`, and `pipeline_area` use the shared cable and pipeline portrayal where mapped. Inspection retains supplied categories, burial depth, and restrictions. |
| Harbours, marinas, anchorages, piers, and breakwaters | Nautical facilities, point marks, structures and names from chart-relevant tags. |
| Mooring positions | The viewer uses the source subtype where supplied. Ordinary or uncategorized moorings keep their original identity and appear as subdued dots at 1:10,000 and closer. |
| Boat and ship facilities | `small_craft_facility`, `crane`, and mapped harbour and dock types use shared facility symbols for supported categories. Explicit marine fuel, shipyard, repair, supply, sanitation, and slipway tags can also qualify near charted waters. |
| Diving, paddling, and temporary marks | Explicit outdoor dive spots and kayak or canoe access points use an information marker and an eligible name. Temporary race and regatta marks retain source identification, status, and any timing fields. |
| Bridges, locks and inland notices | Source crossing geometry and available navigation clearances, opening properties and marking attributes. Mapped lock basins use the water palette, known gate geometry uses the shared Gate rule, and point or line locks use a generic information symbol with any mapped line. Unmapped inland symbols use the provider fallback. |
| Seas, bays, headlands, islands, terrain and settlements | The ingestion policy retains chart-relevant names and applies proximity and prominence criteria to settlements and terrain. The normal scale hierarchy and decluttering apply to admitted labels. |
| Shoreline streets and building footprints | `OpenSeaMapShorelineRoad` and `OpenSeaMapShorelineBuilding` supply unlabelled context. One-pixel street strokes and muted building areas sit below the navigation aids and use the active chart palette. |
| Unmapped seamarks | The viewer uses an information marker and preserves mapped geometry. Original `seamark:*` attributes remain available for inspection. |

Ordinary tags can qualify certain marine facilities near mapped water.
Fuel needs `waterway=fuel`, explicit boat access, or a diesel supply on a
mapped pier, quay, dock, marina, or mooring. Other eligible facilities
include `waterway=boatyard`, a boat shop explicitly tagged for repair or
parts, a shipyard, a slipway, and a boat-accessible sanitation point. For recreation,
the adapter accepts explicit dive sites and mapped canoe launch or takeout
points. General business and address tags on these objects are discarded.
[OpenSeaMap seamark types](https://wiki.openstreetmap.org/wiki/Seamarks/Seamark_Objects) · [Seamark restrictions](https://wiki.openstreetmap.org/wiki/Seamarks/Restrictions)

BBN presents supported maritime lateral aids using their source colour,
shape, and category. Encoded IALA-A and IALA-B values are preserved. The
stored system remains unspecified when the source omits it.
[OpenSeaMap buoyage systems](https://wiki.openstreetmap.org/wiki/Seamarks/Buoyage_Systems)

OpenSeaMap water has a light-blue background and a darker-blue
`PRTSUR01` incompletely surveyed area pattern in the day palette. Dusk and
night have subdued blue variants. The pattern is a display convention for
OpenSeaMap water with unknown depths. Water-body names and nautical marks
draw above the pattern.
Depth-related tags can describe an individual source object. They supply no
surveyed soundings, contours, safe-water classification, or seabed geometry.
Official chart coverage retains priority over community portrayal. Nearby
and text queries distinguish community and official source records. The
viewer hides community point marks covered by the prepared official chart
and draws identical coincident community annotations once in overlapping
extracts. Community tiles can fill display gaps. Safety-profile preparation
still reports known official cells that are unavailable in those gaps.
[Seamark schema](https://wiki.openstreetmap.org/wiki/Seamarks) · [OpenSeaMap lights](https://wiki.openstreetmap.org/wiki/Seamarks/Lights) · [Bridge attributes](https://wiki.openstreetmap.org/wiki/Seamarks/Bridges)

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
Port of Amsterdam’s North Sea entrance at IJmuiden, Melbourne’s Hobsons Bay
and port approaches, Warnemünde harbour, the Malchow drawbridge and inland
waterway, and Mirower See and its island.
The independent reference uses JOSM 19700 with its standard OpenStreetMap
rendering and the OpenSeaMap INT-1 style. It reads the original snapshot,
including the named streets, addresses, and general-map content. The BBN
panel shows only the eligible near-shore road lines and building footprints
in addition to nautical content. Both panels in each coastal view use the
same pinned land and ocean-water surfaces from FOSSGIS coastline geometry.
The manifest records source digests, effective projected bounds, filter and
renderer versions, and accepted and excluded examples for each view.
[Published comparison gallery](https://github.com/bareboat-necessities/bbn-chartplotter/blob/chart-comparisons/openseamap/README.md) · [Comparison workflow](../.github/workflows/native-portrayal-comparison.yml) · [Opt-in sanitizer suites](runtime-reliability.md)
