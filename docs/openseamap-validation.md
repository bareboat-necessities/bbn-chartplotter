# OpenSeaMap validation

## Helsinki and Amsterdam comparison inputs

Measured `nautical-2` on Debian Trixie amd64 with the portrayal catalogue
already cached and eight preparation workers available. Local import times
use the pinned XML files and any pinned coastal surfaces. Linux child-process
peak RSS covers the entire preparation process. The decoder samples temporary
ingestion storage separately from the size of the finished meshes.

| Case | Cold / warm local import (s) | Cold / warm prepare (s) | Cold peak RSS | Approximate peak ingestion scratch | Prepared meshes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Helsinki, Suomenlinna harbour | 0.481 / 0.176 | 2.823 / 0.190 | 135,564 KiB | 911,980 B | 501,427 B |
| Amsterdam, Amstel and Magere Brug | 0.172 / 0.138 | 1.812 / 0.159 | 120,204 KiB | 2,639,004 B | 482,028 B |

The Helsinki input retained 694 and discarded 4,791 decoded candidates.
It produced 821 indexed records including 144 shoreline roads and 214
building footprints. Amsterdam retained 2,908 and discarded 16,471 decoded
candidates and produced 2,908 indexed records including 365 shoreline roads
and 2,033 building footprints. These counts cover each full extract. Repeat
preparation reused the indexed generation and prepared meshes in both cases.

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

## Inland ENC seeds and limits

The four inland cases prepared real publisher packages, checked the selected
`--feature-db` against the installed inventory, and repeated text search,
nearby search, and object inspection after an offline restart. The
comparison also checked the indexed geometry, serialized record payload,
source identifiers and attributes, unchanged fingerprints, and absence of
warm decoding. The checks ran under ASan and UBSan on the shared Inland ENC
base and also passed on the optimized implementation build. They rendered
overview and rotated detail views. [Opt-in workflow and reproduction](runtime-reliability.md)

| Area | Download and prepare / warm prepare | Identification-only / limited semantics or portrayal / no S-101 mapping |
| --- | ---: | ---: |
| ELWIS Koblenz | 28.810 s / 0.407 s | 80 / 39 / 18 |
| ELWIS Mainz | 31.613 s / 0.301 s | 173 / 64 / 16 |
| USACE Pittsburgh | 52.490 s / 0.956 s | 219 / 19 / 164 |
| USACE Cincinnati | 17.682 s / 0.777 s | 92 / 17 / 100 |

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

## Visual and runtime checks

Monaco and Bremen reopened offline with the Khronos Vulkan instance and
device layers and synchronization validation enabled. The 1200 × 800 engineering
captures showed harbour lights and geographic names. The comparison fixtures
below use the updated blue water palette.
The opt-in OpenSeaMap check also exercises the pinned Warnemünde XML and
Malchow PBF cases, warm offline reuse, overlap, and rejection of malformed
replacement data. The local ASan and UBSan run instrumented the decoder,
ingestion, marine-surface, catalogue, and feature-store translation units
and linked those with the optimized application objects. LeakSanitizer
was disabled for that run because it could not attach in the environment.

The comparison fixtures cover Suomenlinna harbour in Helsinki, the Amstel and
Magere Brug in Amsterdam, Warnemünde harbour, the Malchow drawbridge, and
Mirower See. The manifest pins the original vector inputs and supplemental
surfaces. BBN and the independent JOSM/OpenSeaMap reference use the same
fixture bytes and camera. Local captures passed extent and dimension checks
with 165 indexed geometries in the Warnemünde view, 139 in Malchow, and 25 in
Mirow. The Malchow source road is `Lange Straße` and the retained bridge is
`Drehbrücke Malchow`.

The Amsterdam fixture includes the Amstel lock gates, a completed canal
multipolygon, and the Magere Brug opening span. `Amstel`, `Prinsengracht`,
and `Magere Brug` are searchable. `Kerkstraat` and `Nieuwe Kerkstraat` are
absent from indexed text and serialized records. The `nautical-2` comparison
audit also checks shoreline street way `7370350` and building footprint
way `57856456` for geometry and absence of source names or street and
building attributes. Street way `30196881` and footprint way `267116777`
are over 80 m and 116 m from the nearest mapped bank respectively. The
audit checks that both remain outside the feature store.
[Fixtures and provenance](../tools/fixtures/openseamap/sources.json) · [Comparison workflow](../.github/workflows/native-portrayal-comparison.yml) · [Comparison gallery](https://github.com/bareboat-necessities/bbn-chartplotter/blob/chart-comparisons/openseamap/README.md)
