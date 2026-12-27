# Routing measurements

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
