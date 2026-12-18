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
