# Offline regional validation

## Actual chart probes

The two Inland ENC runs used a hypothetical 10 m × 3 m vessel, draft 1 m
and air draft 3 m, with explicitly zero additional allowances, no turns
required by the profile and no environmental adjustments. This diagnostic
profile is not an operating recommendation. Coordinates are longitude first.
Figures are single runs on Debian 13 amd64 with GDAL 3.10.3, GCC 14,
optimization disabled, four shared cores and concurrent compilation. The
database was already on disk. No physical Raspberry Pi was tested.

| Region | Cell, edition / update | Vessel | Status | NM | Points | Validated depth | Overhead margin | Prepared ms | Peak KiB |
| --- | --- | --- | --- | --- | --- | --- | --- | ---: | ---: |
| [Rhine](screenshots/elwis.png) | ELWIS 1W7RH580, 11 / 0 | 10 × 3 | Insufficient evidence | — | — | — | — | 413 | 47124 |
| [Mississippi](screenshots/usace.png) | USACE U37UM155, 102 / 1 | 10 × 3 | Insufficient evidence | — | — | — | — | 4862 | 59092 |

The linked images are offscreen Vulkan chart snapshots. Neither has an
approved route overlay. The coordinates and run results refer to the
chart snapshots acquired for this test. Provider updates can change them.

| Region | Direct check ms | Initial auto ms | Prepared auto ms | Repeat auto ms | Index bytes | Triangles |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Rhine | 207 | 338 | 413 | 703 | 1429504 | 20601 |
| Mississippi | 3607 | 7149 | 4862 | 5754 | 20934656 | 362281 |

These are engine timings from the adaptive graph build. Both direct checks
failed. Automatic calculation evaluated the direct track and departure cap,
then stopped before graph search. Each reported two validation passes, zero
graph vertices and zero expansions. There was no verified detour, GPX,
passage time or hazard-avoidance count. Initial and repeated runs use
separate processes with shared filesystem caches. No speedup is inferred.
Chart preparation took 23.34 s and 51.24 s, with peak RSS 152376 KiB and
151184 KiB respectively. See [graph measurements](benchmarks.md) for first
build and storage costs.

### Rhine

From 7.59382932764072,50.307 to 7.59118766586484,50.312. The departure
lies in DEPARE 1F306A6B70FF0088. DRVAL1 is 2.1 m relative to equivalent
water level, code 34. A lower actual river stage is possible. The local
gauge relationship and complete national attribute support are missing.

### St. Louis

From −90.183826,38.615241 to −90.18201,38.620146. Departure DEPARE
02296070AC2F0001 has DRVAL1 2.74 m and SORDAT 20240521 against local
datum 31. The direct track also intersects the following objects.

* The Poplar Street Bridge, object 0229530A87C70001, has a polygon for
  the primary navigation span. HORCLR is 176.8 m and VERCLR is 27.9 m.
  INFORM requires subtraction of the St. Louis gauge. PICREP U3UM179201.JPG
  confirms a 580 ft channel span and 91.6 ft minus the gauge. The profile
  is marked “not to scale”. The separate 30 m note on 0229530A87C90001
  cannot be applied to this crossing.
* Cable 0229530A8F3C0001 encodes VERCLR 38 m and INFORM 138000V.
  The physical height does not establish safe electrical clearance.

A numerical datum match, a passage through the polygon or a successful
mesh preparation cannot resolve these limitations. See [vertical
references](inland-datums.md).

### Haverstraw to western Long Island Sound

The `haverstraw-sound` probe uses points in the Hudson and western Sound
at −73.935,41.19 and −73.65,40.94. The live workflow requests one proposal
for an 8.5344 m sailing vessel with 2.7432 m beam, 1.3716 m draft and
12.192 m air draft. Its margins are 0.5 m under keel, 1 m overhead, 2 m
lateral and 10 m cross-track, with no minimum turn radius. It covers the
Battery and East River as well as the endpoint rectangle.

With the NOAA cells of December 2026 and these margins both directions
validate, since the [best available scale](../routing.md#best-scale-and-activity-restrictions)
decides at each place and rules that do not forbid the passage are listed as
advisories. These are single runs on a 4-core x86-64 virtual machine, with
three calculations at once.

| Direction | NM | Lowest charted depth | Spans and cables | Advisories | Time |
| --- | ---: | ---: | ---: | ---: | ---: |
| Haverstraw to western Sound | 55.8 | 2.0 m | 12 | 15 | 42.8 s |
| Return | 57.1 | 2.0 m | 13 | 14 | 17.5 s |

Before that change an offline NOAA East pack test in both directions remained
blocked. US3NY1BE and US2ATLPC generalize land across the departure area, and
no-discharge zones counted as unresolved restrictions. The search showed only
an [unchecked sketch](pathfinding.md#regional-grid). Chart revisions can change
these results.

The independent offline `hudson` fixture uses a synthetic channel and a
low bridge over the shorter branch. It requires validated detours around
the bend in both directions. The benchmark reopens each GPX in a new
process. The fixture does not establish safe passage on real charts.

## Reproduction

Prepare the two provider caches independently, with a network connection.
Keep the original edition, updates and supplementary records together.

```sh
build/chartplotter --chart-provider elwis --area=7.58,50.298,7.61,50.32 \
  --cache-dir caches/elwis --prepare-jobs 2 --prepare-only --no-relief
build/chartplotter --chart-provider usace --area=-90.2,38.60,-90.16,38.63 \
  --cache-dir caches/usace --prepare-jobs 2 --prepare-only --no-relief
python3 tests/routing_regions.py build/chartplotter caches fresh-results \
  --ukc 0 --overhead 0 --lateral 0 --turn 0
```

The Linux script uses Python 3 and GNU time. It performs no acquisition.
Each region needs a cache subdirectory matching its name in
[the probe list](../../tests/routing_regions.csv). Use `--region NAME`
to restrict the run. Review proposed coordinates against the actual chart
before interpreting any result. The script tests a direct GPX, requests up
to three proposals, prepares and verifies the graph, then repeats twice.
It reopens every exported preferred GPX in an independent process. Preserve
the JSON, logs, timing files and source fingerprints.

### Pending chart coverage

The remaining probe coordinates are unverified starting points. Review the [NOAA ENC agreement](https://charts.noaa.gov/ENCs/Agreement.shtml)
before acquisition. No validation result is available for Lower Bay, New
York Harbor, the individual East River, Hudson and Long Island Sound probes, Boston, Chesapeake Bay,
the Intracoastal Waterway, Florida Keys, Miami, San Francisco, Puget Sound
or the Great Lakes in this run. Earlier published checks and the separate
[synthetic gallery](geometry.md) cannot establish results in these regions.

## Optional live workflow and screenshots

The manual Live regional passage probe workflow prepares one region, then
uses the offline regression runner. NOAA cases require an affirmative
agreement input. Its short-lived report artifact excludes the chart cache.
It is separate from pull-request tests. To repeat with an existing inland
cache on Linux, install GNU time, Xvfb and a Vulkan driver, then run

```sh
python3 tests/routing_live.py build/chartplotter caches new-report usace --offline
```

This additional profile has 0.5 m under-keel and overhead margins and 2 m
lateral allowance. Its turn radius and remaining allowances are zero.
The script isolates its temporary vessel settings with XDG_DATA_HOME.
The viewer accepts `--snapshot-route FILE.gpx` alongside `--offline`
and `--snapshot FILE.png`. It validates the imported track again under
the selected profile, labels rejected geometry UNVERIFIED GPX, and shows
the swept corridor for an accepted candidate. A rendered PNG by itself
does not indicate a successful assessment.

The additional profile was tested offline with the geographic forecast
build against both previously downloaded regions. BBN rendered the two
direct tracks through the viewer. The red lines are rejected proposals.
The same failure status persisted after preparation and repetition.

| BBN screenshot | Direct ms | Prepared ms | Repeat ms | Prepared peak KiB |
| --- | ---: | ---: | ---: | ---: |
| [Rhine direct track](screenshots/elwis-direct.png) | 269 | 402 | 455 | 47392 |
| [St. Louis direct track](screenshots/usace-direct.png) | 4412 | 6058 | 6029 | 60048 |
