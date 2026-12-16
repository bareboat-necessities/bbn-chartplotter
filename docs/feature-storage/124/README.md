# Issue 124 · navigation, inventory and terrain

Debian 13 amd64, GCC 14, Release, SQLite 3.46.1. Baseline c4ed98b9c14994f1eef5b611d7adb1e0275965bb. Navigation 0e7a7b7fc1a130085ba6a7378966e6425d27cd1f, terrain bded46ba05406f862fcddbf90a4a85b8ee141ae0, inventory 70e550aa1687070fb9a6eafc26ca73a138c50a78. No schema or index changes. These are host measurements. Background build activity affects elapsed times, especially tails. No device or SD-card claims.

## Navigation with attached inventory

The median of three alternating runs is shown for each percentile, in microseconds. Each run has 21 warm samples after one warmup. Separate instrumented invocations record SQLite counters. Both builds used the same prepared stores. The ordered result checksums, including coverage, candidate identities, geometry, page flags and link resolution statuses, matched across all measured pages. The text query uses "light". The first page and continuation each accept 25 candidates plus a lookahead.

| Site | Width | Page | p50 old | p50 new | p95 old | p95 new | VM old | VM new |
|---|---|---|---:|---:|---:|---:|---:|---:|
| ny | .004 | first | 610 | 594 | 727 | 1319 | 9858 | 5512 |
| ny | .004 | next | 470 | 437 | 739 | 2471 | 10859 | 6513 |
| ny | .004 | details | 9867 | 9596 | 10848 | 10786 | 157512 | 153166 |
| ny | .004 | text+bounds | 124 | 123 | 249 | 194 | 2616 | 2616 |
| ny | .02 | first | 1409 | 1035 | 1885 | 1780 | 39228 | 23972 |
| ny | .02 | next | 1130 | 937 | 1455 | 1272 | 45232 | 29976 |
| ny | .02 | details | 8762 | 8359 | 11627 | 9557 | 153726 | 138470 |
| ny | .02 | text+bounds | 142 | 150 | 184 | 241 | 2854 | 2854 |
| pittsburgh | .004 | first | 529 | 362 | 849 | 558 | 4754 | 2404 |
| pittsburgh | .004 | next | 381 | 239 | 750 | 384 | 4527 | 2177 |
| pittsburgh | .004 | details | 4745 | 4771 | 5667 | 5257 | 65468 | 63118 |
| pittsburgh | .004 | text+bounds | 299 | 263 | 506 | 384 | 7080 | 7080 |
| pittsburgh | .02 | first | 661 | 522 | 964 | 681 | 13514 | 7404 |
| pittsburgh | .02 | next | 680 | 536 | 1157 | 711 | 16296 | 10186 |
| pittsburgh | .02 | details | 3058 | 3090 | 3720 | 3814 | 44672 | 38562 |
| pittsburgh | .02 | text+bounds | 297 | 334 | 387 | 470 | 7420 | 7420 |
| palma | .004 | first | 1178 | 835 | 1697 | 1408 | 28274 | 8616 |
| palma | .004 | next | 1013 | 677 | 1274 | 3137 | 28822 | 9164 |
| palma | .004 | details | 2764 | 2429 | 3306 | 3318 | 30554 | 10896 |
| palma | .004 | text+bounds | 2041 | 2026 | 2679 | 2437 | 28482 | 28482 |
| palma | .02 | first | 2325 | 684 | 2775 | 1713 | 103376 | 12392 |
| palma | .02 | next | 2802 | 784 | 4719 | 907 | 104564 | 13580 |
| palma | .02 | details | 3741 | 2087 | 4545 | 2501 | 105718 | 14734 |
| palma | .02 | text+bounds | 1985 | 2057 | 2305 | 2670 | 29840 | 29840 |
| gibraltar | .004 | first | 941 | 580 | 1244 | 770 | 23956 | 8358 |
| gibraltar | .004 | next | 819 | 487 | 991 | 653 | 24360 | 8762 |
| gibraltar | .004 | details | 1930 | 1869 | 2541 | 2431 | 26230 | 10632 |
| gibraltar | .004 | text+bounds | 1801 | 1876 | 2342 | 2067 | 27996 | 27996 |
| gibraltar | .02 | first | 6716 | 5439 | 8689 | 6047 | 145524 | 117594 |
| gibraltar | .02 | next | 6484 | 5576 | 9805 | 7509 | 166054 | 138124 |
| gibraltar | .02 | details | 7461 | 6941 | 8895 | 8538 | 147826 | 119896 |
| gibraltar | .02 | text+bounds | 1962 | 1883 | 2333 | 2041 | 28924 | 28924 |
| helsinki | .004 | first | 1242 | 1067 | 1705 | 1514 | 12966 | 9162 |
| helsinki | .004 | next | 1034 | 1054 | 1464 | 1327 | 13736 | 9932 |
| helsinki | .004 | details | 3505 | 3369 | 4281 | 4322 | 15240 | 11436 |
| helsinki | .004 | text+bounds | 1851 | 1811 | 2230 | 2800 | 27134 | 27134 |
| helsinki | .02 | first | 1065 | 904 | 1415 | 1238 | 31198 | 20058 |
| helsinki | .02 | next | 1428 | 1219 | 1818 | 1508 | 33785 | 22645 |
| helsinki | .02 | details | 1669 | 1546 | 2192 | 1920 | 33466 | 22326 |
| helsinki | .02 | text+bounds | 2014 | 1928 | 2577 | 2354 | 29050 | 29050 |

Local trials favored both longitude constraints through 0.02 degrees at all five sites. Wider probes were mixed, including regressions at 0.05 degrees inland and 0.2 degrees around Helsinki. Broad and antimeridian views retain the original plan. The narrow plan adds two R-tree constraints to the latitude pair. Both disjoint branches feed the same ordered limit. The detail lookup, text search and their tail latencies are controls. They did not consistently improve.

Use `bash tools/storage/build-read.sh SOURCE BUILD navigation` against each checkout, then `BUILD/storage-navigation PATH/features.sqlite SITE LONGITUDE LATITUDE WIDTH` with stderr redirected for plans. Sites in order are NY (-74,40.7), Pittsburgh (-79.98,40.45), Palma (2.64,39.55), Gibraltar (-5.35,36.14), Helsinki (24.96,60.15). For the isolated nine-pair SQL sweep run `tools/storage/spatial_probes.py` with Python 3 and the same databases as path,lon,lat triples. Omit arguments for the two synthetic distributions. These use only key columns and replace the first two boxes in every group. Dense returned 7,908 keys on this fixture, spread 54. Full ordered sequences and continuation agreed. The real chart sweep in trials.txt follows the site order above.

## Inventory

Five fresh DBs per build. Compile tools/storage/inventory.cpp against chart-data with the chart-inventory-tests link libraries and -Wl,--wrap=sqlite3_prepare_v2, adding -DORIGINAL on the baseline. The 1,000-row fixture changes one fingerprint for incremental refresh. Changed catalogues still replace all rows atomically. Allocation counts cover C++ new calls. Coverage bytes are returned WKB. The bounds control previously fetched exact data.

| Build | Work | Median ms | Prepares | Allocations | Requested bytes | WKB bytes |
|---|---|---:|---:|---:|---:|---:|
| baseline | full | 86.27 | 5004.0 | 6010.0 | 5683204.0 | 0.0 |
| baseline | unchanged | 1.966 | 1.0 | 5001.0 | 5633000.0 | 0.0 |
| baseline | incremental | 231.953 | 5004.0 | 6010.0 | 5683204.0 | 0.0 |
| baseline | exact | 33.483 | 1001.0 | 6015.0 | 6472322.0 | 4608000.0 |
| baseline | bounds | 26.166 | 1001.0 | 6015.0 | 6472322.0 | 4608000.0 |
| build | full | 41.526 | 10.0 | 6010.0 | 5683204.0 | 0.0 |
| build | unchanged | 0.048 | 1.0 | 0.0 | 0.0 | 0.0 |
| build | incremental | 126.33 | 10.0 | 6010.0 | 5683204.0 | 0.0 |
| build | exact | 9.799 | 2.0 | 6015.0 | 6472322.0 | 4608000.0 |
| build | bounds | 6.415 | 2.0 | 2015.0 | 1672322.0 | 0.0 |

## Terrain

Run tools/storage/prune_probes.py with Python 3. Five alternating runs per bound, 10,000 entries with unequal 512 and 4,096-byte payloads, 128 removals and one protected root. All retained IDs agreed. The simplified file-backed fixture includes per-deletion page checks, excluding vacuum and final checkpoint. At 64 the longest observed transaction was similar to 32 with lower elapsed time and WAL high-water. Normal write-time eviction is unchanged. The actual store tests also exercise a pinned reader, interrupted transaction and a one-byte excess.

~~~
rows total_ms longest_lock_ms wal_bytes (medians)
1 841.074 9.611 547992
8 109.874 8.789 527392
16 55.947 8.345 412032
32 31.13 8.631 292552
64 16.978 8.643 234872
~~~

## Inputs and limits

The input hashes identify five NOAA cells, USACE and ELWIS with updates, the signed portrayal catalogue and 21 verified public OSEA slices from the then incomplete v2 snapshot. The catalog reported 254 pending units of 519, including the high-detail central Amsterdam sample. These inputs cannot certify a Europe-wide release. See the existing feature-storage study for the separate replay, removal, basemap, area geometry and spool probes. The timings here cover the newly measured operations only.

