# Routing measurements

## Choosing a search for large detours

[Song, Guo and Sui (2024)](https://doi.org/10.1038/s41598-024-80712-8)
combine multi-scale nautical rasters and line-of-sight simplification.
[Jeong et al. (2025)](https://doi.org/10.1016/j.ijnaoe.2025.100647)
separate large-scale planning and local work on a coastal quadtree.
BBN can use these ideas with its existing water masks. The
[rough course](pathfinding.md#rough-course) uses an optimistic block
distance followed by a fine search. Detailed chart validation still
decides whether a proposal can be returned. The time-dependent graph in
[Guo et al. (2026)](https://doi.org/10.1016/j.oceaneng.2026.125027) uses
AIS, wind, waves and currents. Those inputs can be unavailable on an
offline plotter. The comparison here covers static chart searches.

### Search experiment

Run the [standalone experiment](../../tests/routing_grid_benchmark.cpp)
on one CPU with a C++20 compiler. It needs no chart downloads.

```sh
g++ -std=c++20 -O3 tests/routing_grid_benchmark.cpp -o grid-bench
./grid-bench
```

The seven 1,024 × 768 masks contain open water, an island, a peninsula,
two staggered barriers, a winding channel, an impassable wall and an
archipelago. All use eight neighbours, the same start and goal and the same
bank penalties. The harness includes block preparation in the search time
and excludes mask generation. These are simplified flat-grid variants,
independent of the chart engine. They test search choices in isolation.

| Estimate | Time across seven maps (ms) | Fine cells expanded including repeats |
| --- | ---: | ---: |
| Dijkstra | 646.0 | 3,485,179 |
| 0.98 × Euclidean distance | 468.5 | 1,630,272 |
| Octile distance | 310.2 | 1,293,329 |
| Octile with disconnected-block rejection | 252.0 | 947,439 |
| Octile with block distance | 247.2 | 905,344 |
| 1.2 × the combined estimate | 261.5 | 893,295 |

Times sum the seven per-map medians on shared Debian 13 amd64, GCC 14.
Each map and algorithm ran three times per invocation, with the median
taken again across five invocations. All variants matched Dijkstra to
0.01 cost units on the six connected maps and rejected the wall.
Multi-scale A* cut the peninsula search from 337,578 to 168,821 expansions
versus the Euclidean estimate. It rejected the wall before any fine
expansion. Dijkstra was faster in the winding channel. The small overall
timing difference between the two unweighted block variants is within
run-to-run variation. The block distance helps on long detours and avoids
the potential cost inflation of a weighted heuristic.

### Calculation with synthetic charts

The baseline was `e42aa40`. On Debian 13 amd64 the routing core used GCC
14 with `-O2`, GDAL 3.10.3, GEOS 3.13.1 and four SQLite shards. Both
executables used CPUs 0–3 on a shared host. Each measured
`routing::calculate` from chart query through the final route result.
A local driver called the internal entry point directly. Times exclude
database creation, engine startup, event dispatch, GPX and rendering.
Three pairs of processes alternated order. Each process discarded one
warm-up and measured two more calls. The table gives the median of six
warm calls per version. Small differences can be dominated by scheduling.

| Fixture | Previous ms | New ms | Previous / new |
| --- | ---: | ---: | ---: |
| many-charts (8 × 110 small depth areas) | 171.6 | 81.9 | 2.10× |
| depth-stack | 1,455.4 | 111.1 | 13.10× |
| soundings | 193.3 | 39.5 | 4.89× |
| small-island (32 vertices) | 96.1 | 107.5 | 0.89× |
| detailed-island (4,000 vertices) | 688.8 | 602.8 | 1.14× |
| peninsula | 1,864.4 | 669.1 | 2.79× |

The small island took 11.4 ms longer in this sample. A separate single-CPU
repeat with 24 warm calls per version measured 74.8 and 72.3 ms respectively.
There is no clear speed gain for that case.

All six results passed the engine validator. Five returned identical
waypoint coordinates. The peninsula detour went from 17 waypoints and
53.7581 NM to 14 and 52.7048 NM. Its minimum depth remained 9.1 m.
The depth-stack case has a complete depth polygon plus 880 smaller ones.
It benefits unusually strongly from avoiding redundant polygon unions.
The sounding case has 400 observations in one multipoint and two via
points. These synthetic charts do not predict performance on installed
regional packs or Raspberry Pi hardware.

In separate Linux runs, a second process woke every 10 ms and sampled
the routing process. For both the peninsula and eight-chart cases the
peak observed routing thread counts were 1, 1, 3 and 8 under affinity
limits of 1, 2, 4 and 9 logical CPUs. Coordinates were identical across
those limits. With four CPUs the 95th percentile wake-up lateness was
0.58 ms on the peninsula exercise and 0.21 ms on the eight-chart case.
Other runs had individual delays up to 92 ms. This measures scheduler
behaviour on one shared machine and cannot guarantee frame latency.

### Repeating the chart cases

The test executable writes the same fixtures used above. To compare builds,
create these directories once with the new fixture writer and point each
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

## Earlier portal measurements

Debian 13 amd64, four shared CPU cores, GCC 14, unoptimized build, GDAL
3.10.3. Results below are individual observations from the adaptive
portal implementation, before adding the optional deeper-water comparison.
Reproduce with `bash tests/routing_benchmark.sh build fresh-directory`.
The script reopens each GPX and performs independent offline validation.

| Synthetic case | Calculation ms | Wall s | Peak KiB | Vertices | Expanded | Visibility tests | Points |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Two island routes | 149 | 0.31 | 43808 | 61 | 32 | 501 | 4 |
| 5 NM detour | 153 | 0.30 | 44916 | 100 | 36 | 744 | 4 |
| 20 NM detour | 150 | 0.37 | 45040 | 132 | 95 | 1130 | 6 |
| 100 NM detour | 434 | 0.60 | 45316 | 428 | 239 | 3723 | 14 |
| 300 NM detour | 1340 | 2.15 | 45936 | 1168 | 599 | 10203 | 34 |
| High latitude | 211 | 0.50 | 45140 | 58 | 15 | 406 | 4 |
| Date line | 75 | 0.29 | 45020 | 61 | 17 | 467 | 4 |

The island test reported five validation passes and the others four.
All GPX checks passed. These small fixtures use visibility search.
These observations cannot predict Raspberry Pi timings.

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

## Sparse reference check

Using the island fixture and the benchmark vessel, request a single
route with `--routing-visibility-vertices 2` and run once with each
`--routing-algorithm`. These measurements used the build with deeper
passage comparison. Both independent GPX rechecks passed.

| Search | Distance NM | Loaded triangles | Vertices | Expanded | Edge checks | Validation passes | Engine ms | RSS KiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| A* | 1.229847 | 2 | 66 | 16 | 107 | 4 | 291 | 45224 |
| Dijkstra | 1.229847 | 2 | 66 | 44 | 179 | 4 | 298 | 45316 |

The count of 66 includes connector samples. Fewer expansions here do not
establish a general timing improvement. The built-in regression also
compares both algorithms on a depth polygon with a hole.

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

## Generated reference comparisons

Run `python3 tests/routing_reference.py build new-results` on Linux with
GNU time and the navigation-query-tests and chartplotter targets. This
offline test offsets both endpoints north and south of the equator,
varies lateral clearance between 0 and 5 m, and sets the visibility limit
to 2 or 2048 vertices. It compares shortest-distance search on identical
inputs, then imports every GPX into a separate validation process.

In the 12 pairs tested, A* and Dijkstra agreed to relative tolerance
1e-8 on distances of 1.20957 to 1.23106 NM. A* expanded 132 nodes in
total and Dijkstra 438. All 24 GPX rechecks passed. This is a deterministic
synthetic check of these graphs only.

## Integrated build rerun

The final local CMake build with metadata batching and forecast ranking
passed 14 local test targets and repeated all 12 search comparisons with
identical distances and expansion counts. The detour script including
GPX revalidation reported these uninstrumented observations.

| Synthetic detour | Engine ms | Wall s | Peak KiB |
| --- | ---: | ---: | ---: |
| 5 NM | 213 | 0.33 | 45400 |
| 20 NM | 225 | 0.37 | 45132 |
| 100 NM | 369 | 0.50 | 45012 |
| 300 NM | 1139 | 1.27 | 45488 |

The following uninstrumented probes used the same cached inland charts
and 0.5 m vertical and 2 m lateral allowances as the trace comparison.
They measure time to reject a proposal for insufficient evidence. CPU
seconds include process startup and shutdown. The initial runs already
had local indexes, and preparation refreshed them before the next runs.

| Probe | Direct ms | Initial auto ms | Prepared ms | Repeat ms | Prepared CPU s | Prepared peak KiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| St. Louis | 2483 | 5570 | 4352 | 4561 | 4.46 | 59616 |
| Rhine | 227 | 571 | 421 | 434 | 0.75 | 47320 |
