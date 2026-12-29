# Routing measurements

## Passages on real charts

The planner on [maps of the charted water](pathfinding.md) replaced a search on
visibility and triangle graphs. Both versions planned the same passages on the
installed `noaa-east` pack (build `20261228212255-2c40ec9ffd89`), with the boat
and margins of the [Haverstraw check](regional-validation.md#installed-noaa-east-pack-with-the-boat-form-allowances).
Each time is one calculation in a fresh process on a 4-core x86-64 virtual
machine at 2.3 GHz with warm file caches, one process at a time.

| Passage | From (longitude,latitude) | To | Before s | Now s | Before NM | Now NM | Before points | Now points |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| New York harbor | −74.038,40.661 | −74.013,40.696 | 4.0 | 0.5 | 2.6 | 2.6 | 6 | 5 |
| East River | −73.9967,40.7036 | −73.9571,40.7495 | 8.8 | 0.5 | 3.6 | 3.6 | 11 | 8 |
| Boston harbor | −71.023,42.343 | −70.897,42.346 | 4.2 | 0.5 | 5.8 | 5.7 | 8 | 8 |
| Boston–Provincetown | −70.9016,42.3312 | −70.1775,42.0861 | 8.5 | 1.0 | 39.2 | 37.5 | 24 | 11 |
| Haverstraw–Long Island Sound | −73.935,41.19 | −73.65,40.94 | 31.8 | 4.0 | 56.1 | 55.6 | 95 | 38 |
| Buzzards Bay–Nantucket | −70.75,41.58 | −70.1,41.32 | 11.3 | 1.8 | 35.7 | 34.4 | 37 | 12 |
| Buzzards Bay | −70.8557,41.5498 | −70.8899,41.4169 | 5.6 | 0.5 | 9.5 | 9.5 | 8 | 5 |
| Casco Bay | −69.83,43.6581 | −70.1905,43.7404 | 9.1 | 1.0 | 18.7 | 18.2 | 34 | 16 |
| Casco Bay | −69.972,43.575 | −70.2492,43.5428 | 5.7 | 0.5 | 13.8 | 13.0 | 23 | 7 |
| Massachusetts Bay | −70.7636,42.2764 | −70.139,42.3867 | 8.7 | 0.7 | 30.6 | 30.6 | 12 | 4 |
| Narragansett Bay | −71.4354,41.359 | −71.3435,41.4431 | 3.3 | 0.3 | 6.9 | 7.0 | 7 | 4 |
| Lower New York Bay | −73.9644,40.4575 | −74.0019,40.5232 | 3.0 | 0.3 | 4.6 | 4.5 | 9 | 3 |
| Peconic Bays | −72.6155,41.1144 | −72.1284,41.1596 | 10.5 | 0.7 | 23.3 | 22.4 | 19 | 5 |
| Penobscot Bay | −68.9225,43.9425 | −68.7571,44.2987 | 10.8 | 1.3 | 25.2 | 24.8 | 22 | 7 |

The median is 9.0 times faster and the range 6.3–17.1.

The rows from the second Buzzards Bay on are pairs of random points in open
water. In a larger set of 83 such pairs the previous version found 77 passages
and the present one 78, with all of the former among them.

| Random pairs | Number | Median factor | Range |
| --- | ---: | ---: | ---: |
| Passage that needed a search | 54 | 8.3 | 4.3–44.1 |
| Direct passage | 23 | 1.7 | 1.4–3.2 |
| Nothing found by the present version | 5 | 5.9 | 4.1–10.7 |

All 83 together took 444 s before and 56 s now. The passages that both found have
448 waypoints instead of 1,038. They are 0.7% shorter on average, between 5.4%
shorter and 3.3% longer. A longer one saves a turn or keeps more distance from a
danger.

Three alternatives for each of the 14 passages in the table took 46 s in total
instead of 201 s, a median factor of 4.3, and gave 37 routes instead of 26. The
previous version counted small shifts in the East River as routes of their own.

The full check takes about a third of the time. When it rejects a proposal, the next
one needs another check. That happens with zero allowances for position, where the
[Haverstraw case](regional-validation.md#haverstraw-to-western-long-island-sound)
takes 8 s instead of 4 s. The previous version took 27 s for it.

A single CPU instead of four gives the same routes and takes the same time
within the noise of one run. No Raspberry Pi was measured. Reading charts from a
slow card that nothing has cached can take longer than the calculation.

## Synthetic charts

`bash tests/routing_benchmark.sh build fresh-directory` plans around synthetic
obstacles, reopens each GPX in a new process and checks it again. All
checks passed. Same machine as above.

| Synthetic case | NM | Points | Calculation ms | Expanded cells | Recheck ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Two island routes | 1.24 | 3 | 33 | 10,691 | 5 |
| 5 NM detour | 5.02 | 3 | 31 | 9,510 | 8 |
| 20 NM detour | 20.00 | 3 | 64 | 34,162 | 8 |
| 100 NM detour | 100.00 | 3 | 103 | 35,220 | 11 |
| 300 NM detour | 300.00 | 3 | 289 | 151,140 | 19 |
| High latitude | 1.61 | 3 | 35 | 2,137 | 13 |
| Date line | 6.02 | 3 | 28 | 9,229 | 7 |
| Bend with a low bridge | 54.22 | 14 | 605 | 203,277 | 31 |
| The same, return | 54.21 | 14 | 514 | 231,300 | 32 |

`python3 tests/routing_reference.py build new-results` compares A* with Dijkstra
on six variants of an island passage on both sides of the equator. The distances
agreed to a relative tolerance of 1e-8. A* expanded 917–1,922 cells and Dijkstra
28,342–29,908.

### Repeating the chart cases

The test executable also writes fixtures with many small depth areas, soundings
and detailed outlines. To compare builds, create these directories once with the new fixture writer and point each
build at them. The CLI also includes engine setup and report writing.
Compare the calculation times in the JSON reports separately from wall time.

```bash
set -eu
root=$(mktemp -d)
for name in many-charts depth-stack soundings small-island detailed-island peninsula; do
    build/navigation-query-tests --routing-fixture "$root/$name" "$name"
    ends=(--route-from -.015,0 --route-to .015,0)
    if [ "$name" = peninsula ]; then
        ends=(--route-from -.15,.1 --route-to .15,.1)
    elif [ "$name" = soundings ]; then
        ends+=(--route-via -.011,0 --route-via .002,0)
    fi
    build/chartplotter "${ends[@]}" --offline --cache-dir "$root/$name" \
        --vessel-length 10 --vessel-beam 3 --vessel-draft 2 --vessel-air-draft 14 \
        --minimum-ukc .5 --minimum-overhead-clearance 1 --route-report "$root/$name.json"
done
echo "$root"
```

## Actual Inland ENC preparation

The cache already contained prepared outlines. The incremental offline build
added triangle connectivity and passed verification. Disk sizes include SQLite
overhead. These are uncompressed files, not release download sizes.

| Area | Outlines only, bytes | With graph, bytes | Triangles | Preparation s | Peak KiB |
| --- | ---: | ---: | ---: | ---: | ---: |
| Rhine | 909312 | 1429504 | 20601 | 1.74 | 44532 |
| St. Louis | 12095488 | 20934656 | 362281 | 19.40 | 106324 |

Both attempts stopped at the departure evidence check. No passage speedup
can be inferred. Builds and tests shared CPU time. No OS page-cache eviction,
physical microSD test or controlled comparison of SQLite page reads was made.


## Graph storage experiment

Run `g++ -std=c++20 -O2 tests/routing_sqlite_benchmark.cpp -lsqlite3 -o bench`
and `/usr/bin/time -v ./bench routing.sqlite new.sqlite blob`. Repeat with
a fresh target and `rows`. Use a verified input. This isolates packing and
retrieval from chart ingestion, triangulation, routing and graph decoding.
Each output uses the same source ID table. The rows variant uses two packed
64-bit node IDs per undirected edge and a source index. The blob variant
stores one record per source geometry. Both account for three edges per
triangle.

| Area | Layout | Bytes | Write ms | First / repeat read ms | SQLite cache misses | Peak KiB |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Rhine | blob | 520192 | 5 | 0.18 / 0.20 | 12 / 0 | 3584 |
| Rhine | rows | 2260992 | 57 | 16.84 / 14.71 | 550 / 0 | 6272 |
| St. Louis | blob | 8765440 | 78 | 5.83 / 7.64 | 43 / 0 | 11720 |
| St. Louis | rows | 40460288 | 2117 | 359.30 / 291.65 | 9874 / 9872 | 19896 |

Reads use a fresh SQLite connection with a 16 MiB page cache and mmap
disabled, then repeat in source order. SQLite cache miss counters can omit
direct reads of overflow pages. They do not count physical disk I/O. The
operating system retained its page cache. The smaller footprint and fewer
SQLite row operations favor compact triangle records.

## Chart lookup costs on real inland data

Each connected edge and node used to reopen a dataset snapshot, locate
the record and preflight its memory individually. The reader now shares one
snapshot for up to 64 keys and joins a bounded input list to the identity
index. Each payload still has its own workspace check. Missing and ambiguous
associations remain unresolved. Record order, key type and duplicates matter.

The optional [SQLite tracer](../../tests/routing_sqlite_trace.cpp) measured
all statement executions and page-cache misses across the CLI process,
including setup and both departure and direct checks for automatic planning.
These runs used the [regional profile](regional-validation.md) with 0.5 m
vertical and 2 m lateral margins. Five SQLite connections opened and closed
in each case. The launcher used dynamically linked SQLite on Debian amd64.

| Case | Statements before | After | Cache misses before | After |
| --- | ---: | ---: | ---: | ---: |
| St. Louis direct | 34983 | 20125 | 3112 | 3058 |
| St. Louis automatic | 69562 | 39910 | 5705 | 5599 |
| Rhine direct | 6609 | 2847 | 345 | 345 |
| Rhine automatic | 12473 | 4949 | 349 | 349 |

The initial, prepared and repeat calculations gave identical counts per
region. Before and after reports agreed on all issues and chart sources.
Both routes remained unverified. Batching reduced statement executions
by 43% and 60% respectively on the automatic probes. SQLite cache misses
are distinct from physical disk reads. Concurrent compilation affected
elapsed times, so these reductions do not imply equivalent wall-time gains.

To trace a single local run, build the optional observer and set LD_PRELOAD
only for the chartplotter process. Use the offline arguments from the
[probe runner](../../tests/routing_regions.py). The observer uses the
SQLite automatic extension interface and replaces connection trace callbacks.
It is only for controlled benchmark processes.

```sh
c++ -std=c++20 -O2 -fPIC -shared tests/routing_sqlite_trace.cpp -lsqlite3 -o trace.so
LD_PRELOAD="$PWD/trace.so" build/chartplotter --verify-routing --offline --cache-dir caches/usace
```
