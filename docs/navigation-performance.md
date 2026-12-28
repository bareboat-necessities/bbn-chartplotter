# Navigation measurements

Build the optional navigation-benchmark target and run it without arguments. It uses a temporary directory, synthetic stations, four cached files and an in-process publisher. The first call is shown separately. Operating system caches were not flushed. These are elapsed microseconds on a shared Linux amd64 executor, GCC 14.2 with -O2. First calls are not cold disk measurements.

| Operation | Samples | First | Median | p95 | Worst |
|---|---:|---:|---:|---:|---:|
| State replace and read | 100000 | 5.779 | 0.090 | 0.101 | 92.731 |
| Ranked stations within 50 km | 5000 | 303.019 | 95.124 | 140.223 | 10206.444 |
| Offline preparation including reopen and checksums | 500 | 2687.679 | 1499.470 | 1727.746 | 3503.084 |
| Two current series | 100000 | 10.256 | 0.250 | 0.280 | 79.641 |
| Tide interpolation and extrema | 10000 | 2.384 | 0.981 | 1.112 | 171.800 |

The R-tree must drive the station join. Letting SQLite start with the product index took 3668 µs median and 6139 µs p95 on the same fixture. After changing join order one outlier still exceeded 2 ms. Ingesting 4000 records took 57.18 ms. The closed database occupied 491520 bytes. These tests measure neither frame presentation nor GPU latency.

[Live NOAA integration](https://github.com/bareboat-necessities/bbn-chartplotter/actions/runs/50396724406) retrieved 3502 tide and 4448 current catalogue records, including separate bins, and reopened eight 576-sample files offline. The process took 3.93 seconds and peaked at 40848 KiB RSS. SQLite occupied 1155072 bytes after close and each file 9216 bytes. [Local harmonic comparison](https://github.com/bareboat-necessities/bbn-chartplotter/actions/runs/50398328271) at The Battery returned 0.00471 m RMS and 0.01327 m maximum absolute difference across 576 points against NOAA predictions. This checks one location and date range only.

## New York Harbor spatial queries

The internal [query benchmark](../examples/navigation.cpp) needs a build with the feature database enabled and an index covering New York Harbor. The optional benchmark run repeats each synchronous lookup 100 times.

```sh
cmake --build build --target navigation-example
build/navigation-example "$CACHE/features.sqlite" --benchmark
```

The [regional run](https://github.com/bareboat-necessities/bbn-chartplotter/actions/runs/50400431588) and [filtered run](https://github.com/bareboat-necessities/bbn-chartplotter/actions/runs/50403916166) used hosted Linux arm64 runners, a Release build and 40.700° N, 74.014° W. The example opened features.sqlite after chart preparation. The first call can benefit from the OS page cache. Subsequent times cover 100 calls at the same coordinate. The first four rows recompute geometry every time. The last two reuse a completed result after checking database revisions.

| Run and operation | First ms | Median ms | p95 ms | Worst ms | Calls/s |
|---|---:|---:|---:|---:|---:|
| Regional depth | 614.616 | 604.600 | 608.629 | 615.353 | 1.65 |
| Regional shore | 191.365 | 191.309 | 192.127 | 192.398 | 5.23 |
| Filtered depth | 79.150 | 75.183 | 76.379 | 76.802 | 13.30 |
| Filtered shore | 55.892 | 56.475 | 56.747 | 56.919 | 17.71 |
| Cached depth | 75.398 | 0.0064 | 0.0073 | 0.0216 | 149291 |
| Cached shore | 56.335 | 0.0063 | 0.0066 | 0.0370 | 149145 |

Peak example RSS was 67080 KiB and 49312 KiB respectively. Both reported four covering charts, two single-point references (7.7 m and 8 m) and 15.963 m to land. Depth coverage was flagged incomplete in both runs. The shore flag changed from incomplete to complete when unrelated attribute resolution was omitted. The flag describes the selected search, without asserting survey completeness. No independent ground truth was used. These measurements predate the subsequent longitude rounding fix. Moving to uncached positions still exceeds the 5 ms and 10 ms targets. This test does not measure Raspberry Pi, cold disk, GPU cost or frame latency.
