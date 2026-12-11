# OpenSeaMap validation

## Coastal and inland preparation

Measured `nautical-4` on Debian Trixie amd64 with the portrayal catalogue
already cached and eight preparation workers available. The binary SHA-256
was `1c5884b7af8642ea2cef4373c2c7ae7b6143be6d5a844ba204ec8380c584002e`.
The coastal cases use the pinned OSM XML files and their separate land and
water polygons. The Malchow case uses a 324,856-byte PBF converted from the
pinned comparison XML, with SHA-256
`9a73ed9ca150061899f5e60153b09b6bb9227887879659ecb0011f6fcdaf8094`.
Linux child-process peak RSS covers the entire preparation process. The
decoder samples temporary ingestion storage separately from the size of the
finished meshes. [Pinned inputs](../tools/fixtures/openseamap/sources.json)

| Case | OSM input | Cold / warm local import (s) | Cold / warm prepare (s) | Cold / warm peak preparation RSS | Approximate peak ingestion scratch | Prepared meshes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Helsinki, Suomenlinna harbour | 8,210,482 B | 0.137 / 0.110 | 2.819 / 0.161 | 126,712 / 68,308 KiB | 1,600,459 B | 910,459 B |
| Amsterdam North Sea entrance, IJmuiden | 2,813,945 B | 0.111 / 0.126 | 0.688 / 0.154 | 101,164 / 68,080 KiB | 527,258 B | 339,002 B |
| Malchow inland waterway | 324,856 B | 0.110 / 0.095 | 0.921 / 0.326 | 103,604 / 67,996 KiB | 1,079,719 B | 108,484 B |

| Case | Retained / discarded source candidates | Retained / discarded tag fields | Indexed records |
| --- | ---: | ---: | ---: |
| Helsinki | 1,084 / 4,401 | 1,978 / 15,928 | 1,211 |
| IJmuiden | 904 / 886 | 1,089 / 7,701 | 930 |
| Malchow | 896 / 5,056 | 354 / 17,357 | 896 |

These counts cover each full extract. The indexed totals include derived
components and separately supplied marine geometry. Each warm run reused
the indexed generation and prepared meshes. The feature database and
meshes kept their hashes and modification times.

The OpenSeaMap adapter passes filtered WGS84 objects through the existing
SQLite staging, immutable generation activation, and paged Vulkan mesh
compiler. The provider retains OpenStreetMap identity. The feature index and
shared object inspector use the stored source IDs, attributes, and geometry.
The [provider guide](openseamap.md) documents the CLI, mappings, and SQL query.

## Regional PBF acquisition and preparation

These December 11, 2026 measurements came from an x86-64 AMD EPYC host with
nine logical CPUs exposed. Preparation used the optimized build with the
earlier `nautical-1` policy, a cached IHO catalogue, and
`--offline --prepare-jobs 8 --prepare-cached --chart-provider openseamap`.
Process wall time includes startup. Peak scratch is a sampled staging-file
maximum, which excludes the durable raw source, feature database, and final
mesh. Warm preparation reused the active generation and mesh in both areas.

| Real Geofabrik area | PBF bytes | Radius acquisition cold / warm | Local preparation cold / warm | Cold / warm peak RSS | Sampled cold temporary bytes | Mesh bytes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Monaco harbour | 708,578 | 12.888 s / 0.564 s | 1.297 s / 0.155 s | 118,896 / 77,500 KiB | 606,208 | 124,828 |
| Bremen and the Weser | 21,305,261 | 9.712 s / 0.543 s | 7.687 s / 0.155 s | 242,156 / 77,384 KiB | 60,477,440 | 3,004,939 |

The coastal radius timing starts with the shared marine archive already
cached. The first transfer of that 910,488,199-byte archive took 84.6 seconds
of HTTP transfer time, including one range resume. The coastal preparation
timing includes the separately cropped FOSSGIS land and ocean-water inputs.
The raw Geofabrik PBFs reported a replication timestamp of
`2026-12-10T21:21:06Z`. Both FOSSGIS geometries reported an OSM snapshot of
`2026-12-10T01:00:00Z`. [Water polygons](https://osmdata.openstreetmap.de/data/water-polygons.html) · [Land polygons](https://osmdata.openstreetmap.de/data/land-polygons.html)

| Snapshot | SHA-256 |
| --- | --- |
| [monaco-261210.osm.pbf](https://download.geofabrik.de/europe/monaco/monaco-261210.osm.pbf) | `9428b079853fceb661c149190de8c5741b2a9db809f203a42a66de9208edeb63` |
| [bremen-261210.osm.pbf](https://download.geofabrik.de/europe/germany/bremen/bremen-261210.osm.pbf) | `83c8404b2e335ffcd33aaf65be2683c0ca2f09a2d4cff6e3ce193cee2be0bdbe` |
| FOSSGIS `water-polygons-split-4326.zip` | `e8bce9636c2f813a95ed8bec53bd09aedcd883bbcf137413276fe7f92dcf3800` |
| FOSSGIS `land-polygons-split-4326.zip` | `0a871afa8344762dd042bf67170e818fcf7e4be882e71048d1c9c2332d96f885` |

The `nautical-4` binary `1c5884b7af8642ea` also prepared the same full
Bremen PBF in a fresh cache. Cold preparation took 32.502 seconds with
236,840 KiB peak RSS, 113,219,148 bytes of sampled scratch, and
5,297,691 bytes of meshes. It retained 23,630 source candidates and 14,153
tag fields, discarded 428,812 candidates and 2,072,968 tag fields, and
indexed 23,769 records with geometry. Warm preparation took 0.288 seconds
with 78,160 KiB peak RSS and reused the index and meshes. A project build was
also running during this measurement.

The radius tests selected one regional PBF each for Monaco and Bremen. At
31.57° west, 38° north with a 10 NM radius, the Azores source covered 8.690%
of the requested area and the command reported 91.310% uncovered. The
North American OpenSeaMap-only test selected no sources. Offline NOAA-only
and mixed-provider tests used a cached NOAA fixture and confirmed provider
selection. A 32 MiB disk budget rejected the marine archive with the required
size in the error and left no published partial archive.

## Active geometry and text indexes

| Area | Active generations | Normalized records | Searchable features | Spatially indexed features | Object inspected offline |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| OpenSeaMap Monaco | 1 | 128 | 128 | 128 | `openseamap:node:1420666084` and its linked `:light:0` component, `Fl G (3) 15 s`, 5 NM source range |
| OpenSeaMap Bremen | 1 | 6,370 | 6,370 | 6,370 | `openseamap:node:1911122947`, Schleusenbrücke Bremen, 13.1 m stated clearance and uncertain datum |
| ELWIS Koblenz | 3 | 10,859 | 3,012 | 2,994 | `1F30610A71A10060`, Schleuse Lahnstein |
| ELWIS Mainz | 3 | 16,146 | 4,336 | 4,319 | `1F306A6B6D1E00D8`, Theodor-Heuss-Brücke |
| USACE Pittsburgh | 2 | 54,512 | 16,569 | 16,505 | `0229000016A3000B`, 30th St Bridge (Back Channel) |
| USACE Cincinnati | 1 | 17,657 | 4,463 | 4,444 | `022900032D380001`, Purple People Bridge |

The measured `nautical-1` OpenSeaMap filter accepted 117 objects and discarded 10,676 in
Monaco. It retained 198 tag fields and excluded 44,282. In Bremen it accepted
6,232 objects and discarded 446,213. It retained 10,705 tag fields and
excluded 2,076,436. Counts from the active index also include derived
components and explicit marine surfaces. `Monte-Carlo` and `Bremen` remained
searchable, with navigation structures, waterways, and source identities.
`Boulevard Albert 1er`, `Oldenburger Straße`, and the tested non-nautical road,
building and business attributes were absent from the queryable JSON and
text indexes. A serialized record check also found neither excluded street
name. Point inspection showed the attached light and bridge clearance as
community observations, with unknown chart depth and no official coverage.

A local XML refresh test retained the settlement's OSM identity across a
name change, removed a deleted beacon from the active generation, and
preserved that generation after a malformed successor failed preparation.
Text search returned a single result when the same object appeared in two
active extracts. A deleted object can remain in an independently retained
overlapping extract until that source is refreshed. The raw snapshots do not
provide a cross-extract deletion log.

## Ordinary OSM aliases

The `nautical-4` offline regression verified geometry and source tags for
30 ordinary OSM features, 13 exclusions, and 18 tagged seamarks in the
active spatial, text, and serialized feature indexes. The fixtures cover
coastal formations, intertidal areas, harbours, offshore wind, a moving
bridge, overhead crossings, underwater cables and pipelines, ferry and
vessel services, and access restrictions. The supplemental water case
kept the section of the marine power line over mapped water and discarded
dry or shoreline-only crossings. The power line was absent when prepared
without the water input. The tests kept ordinary vehicle `maxheight` as a
source field and normalized the separate maritime clearance. The historical
wreck returned unknown depth alongside the original attributed `depth=8.2`.
Route-query tests check unknown reef depth and overhead clearance where only
ordinary `maxheight` is supplied. Checks repeated after warm preparation,
refresh, and a failed replacement.
A separate 19-record check of the pinned IHO portrayal catalogue covered
ordinary OSM water, intertidal areas, neutral hazard symbols, straits, and
lock points, lines, basins and gates.
[Fixture](../tests/openseamap_ordinary_tags.osm) · [Database assertions](../tests/check_openseamap_ordinary_tags.py) · [Route-query assertions](../tests/navigation_query_tests.cpp)

```sh
bash tests/openseamap_generations.sh /path/to/chartplotter /path/to/prepared/portrayal
```

The real-data comparison audits inspect ordinary tags and geometry in the
same camera as the original reference. They include Suomenlinna’s ferry
landing, port, bare coastal rock, and cliff, IJmuiden’s intertidal flats and
Kennemerstrand beach, Warnemünde’s lifeguard facility and lighthouse,
Malchow’s boat-rental facility, and Mirow’s church and ferry landing.
[Comparison fixture manifest](../tools/fixtures/openseamap/sources.json)

## Inland ENC seeds and limits

The four inland cases prepared real publisher packages, checked the selected
`--feature-db` against the installed inventory, and repeated text search,
nearby search, and object inspection after an offline restart. The
comparison also checked the indexed geometry, serialized record payload,
source identifiers and attributes, unchanged fingerprints, and absence of
warm decoding. Fresh downloads passed on both optimized and ASan/UBSan
builds, with two offline Vulkan views per case and no validation errors.
When the IHO Registry returned HTTP 404, the application prepared the
catalogue from the verified official fallback. [Opt-in workflow and reproduction](runtime-reliability.md)

A repeat Mainz test on binary `525525589ee8` downloaded and prepared the
same three charts in 26.144 seconds. Warm preparation took 0.177 seconds.
The run verified the same 4,319 indexed spatial objects and repeated its two
offline Vulkan views.

| Area | Download and prepare / warm prepare | Identification-only / limited semantics or portrayal / no S-101 mapping |
| --- | ---: | ---: |
| ELWIS Koblenz | 26.107 s / 0.137 s | 80 / 39 / 18 |
| ELWIS Mainz | 24.559 s / 0.196 s | 173 / 64 / 16 |
| USACE Pittsburgh | 15.690 s / 0.199 s | 219 / 19 / 164 |
| USACE Cincinnati | 14.900 s / 0.152 s | 92 / 17 / 100 |

| Area | Seed package | SHA-256 |
| --- | --- | --- |
| ELWIS Koblenz | `WW28.zip` | `d01ba634946d1dd4d93b39ac54b3edeaccfb0f36e463af44a2183376bc9941ea` |
| ELWIS Koblenz | `WW29.zip` | `d1183e7298d7ba04a7af263469d22a25dd77115320b6db775be39e6c01f95519` |
| ELWIS Koblenz and Mainz | `WW31.zip` | `e440112ec47ecc5306c41b4b1e801dc1277758b6718814d622d0bc47b7bc09e7` |
| ELWIS Mainz | `WW34.zip` | `a57062c3cea4e284535429c2b34a1e0f7e7582e29ced529201f470540357fee6` |
| USACE Pittsburgh | `U37AG001.zip` | `7a302d4382602b6a1ccfaf8acd6857f0e9438641dede0373c2fa4cb5621560ac` |
| USACE Pittsburgh | `U37MN001.zip` | `ecf2246699ddaecb9b0d4e7d0a44df6f437c62e47c0c910d3ce6a190ca537cb7` |
| USACE Cincinnati | `U37OH439.zip` | `9769dc325fb53ea3bb7d7469f617ad3699b7708f9b7c6ccca377073b14a57467` |

GDAL's S-57 dictionaries omitted national attribute 17103 in all four
cases, `wtwdis` in Koblenz and both USACE cases, and `unlocd` in both ELWIS
cases. GDAL also reported `OBJNAM` omissions on some Mainz objects. The
driver decodes the Mainz bridge title `Theodor-Heuss-Brücke` as
`Theodor-Heuss-BrÃ¼cke` because the source contains UTF-8 bytes while its
declared S-57 lexical level is 1. Unmapped source classes and the values
the driver can read remain available for inspection. USACE logged 98
unsupported point portrayals in Pittsburgh and 80 in Cincinnati. Indexed
storage and retrieval coexist with limits in attribute interpretation,
reference levels, and portrayal. [Inland provider limitations](chart-provider-access.md)

## Catalogue fallback and runtime checks

First-time catalogue preparation prefers the signed IHO Registry ZIP with
SHA-256 `33cd0ac8bb883eb4484ab8c7e538f6701247e28ce02abd45326d50412bbbce6c`.
The fallback IHO GitHub archive is pinned to commit
`05063500e898544c90078ab78a61efc72b7e62f3`, with SHA-256
`dba87e1a54bebf2d23bdeca7db0601416cf5978faefef57c87bb5b16b9604112`.
All 1,038 portrayal files were verified byte for byte against the registry
archive. Offline preparation from each ZIP produced identical prepared bundles
and day, dusk, and night atlases. [IHO Registry ZIP](https://registry.iho.int/cmm/downLoad.do?idx=1138) · [Pinned source archive](https://codeload.github.com/iho-ohi/S-101_Portrayal-Catalogue/zip/05063500e898544c90078ab78a61efc72b7e62f3)

The `nautical-3` regression checked 18 indexed objects covering marine fuel,
repair and supply, a sanitation dock, diving and kayaking sites, a temporary
regatta buoy, a restricted area, ferry and traffic routes, and submarine cable
and pipeline ways. It checks type, geometry, supported normalized attributes,
and retained raw `seamark:*` values on recognized and unknown classes. Untyped
seamark-tagged ways and a multipolygon keep geometry and source attributes.
Ordinary fuel stations, unrelated shops, and address metadata remain outside
the index and serialized records. The lateral-aid checks verify explicit IALA B,
explicit CEVNI, and an unqualified mark whose stored system remains unspecified.
[Fixture](../tests/openseamap_nautical_families.osm) · [Database assertions](../tests/check_openseamap_families.py)

Monaco and Bremen reopened offline with the Khronos Vulkan instance and
device layers and synchronization validation enabled. The 1200 × 800 engineering
captures showed harbour lights and geographic names. The comparison fixtures
below use light-blue water with the darker-blue `PRTSUR01` incompletely
surveyed area pattern. Their manifests record water-body name and pattern
checks alongside the retained nautical geometry.
The local full application build configured with
`BBN_SANITIZER=address-undefined` passed the Warnemünde XML and Malchow PBF
cases, the 16-object deterministic fixture, warm offline reuse, overlap,
malformed replacement rejection, and Vulkan captures with the official
fallback catalogue. LeakSanitizer was disabled locally because it could not
attach in the environment. The local Vulkan comparisons ran on amd64 using
llvmpipe. Raspberry Pi and arm64 execution were outside this local run.

The comparison fixtures cover Suomenlinna harbour in Helsinki, the Port of
Amsterdam’s North Sea entrance at IJmuiden, Melbourne’s Hobsons Bay and port
approaches, Warnemünde harbour, the Malchow drawbridge, and Mirower See. The
manifest pins the original vector inputs and supplemental surfaces and records
each case’s preparation and index checks.
BBN and the independent JOSM/OpenSeaMap reference use the same fixture bytes
and camera. The Melbourne checks cover the charted ferry terminal, marina,
channel approach marks, and shoreline structures. `Nelson Place` and the
nearby restaurant name are excluded from SQLite search and stored attributes.
The Malchow source road is `Lange Straße` and the retained bridge is
`Drehbrücke Malchow`.

The five local `nautical-4` captures on binary `1c5884b7af8642ea` passed
extent, image, and Vulkan validation checks. All 15 PNG hashes matched the
manifest. The largest difference between the paired projected bounds was
7.45 × 10⁻⁹ m. The in-view indexes held 363 geometries in Helsinki, 793 at
IJmuiden, 229 in Warnemünde, 562 in Malchow, and 98 in Mirow. The IJmuiden
audit kept the two harbour water bodies, `Oude Buitenhaven` and
`Nieuwe Buitenhaven`, and verified original aid tags and geometry. `Kennemerboulevard` and
`Kwelderpad` stayed absent from indexed names and serialized attributes. A
shoreline section of Kennemerboulevard retained its road geometry as a
geometry-only record.

The Melbourne comparison stored 660 features in SQLite and found 452 indexed
geometries within the matched view. A second offline preparation and the
Vulkan capture reused the same generation and mesh. The two renders matched
projected bounds to within 4.1 × 10⁻⁸ m.

[Fixtures and provenance](../tools/fixtures/openseamap/sources.json) · [Comparison workflow](../.github/workflows/native-portrayal-comparison.yml) · [Comparison gallery](https://github.com/bareboat-necessities/bbn-chartplotter/blob/chart-comparisons/openseamap/README.md) · [Port of Amsterdam waterway information](https://www.portofamsterdam.com/en/shipping/sea-shipping/regulations/waterways)
