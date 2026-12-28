# Worldwide relief benchmarks

The first sections describe historical CPU relief meshes. Current
worldwide source results follow in the [CDLOD source benchmarks](#bootstrap-cache-publication-and-native-reads).
See the terrain benchmark report for renderer timings. [Current renderer benchmarks](terrain-benchmarks.md)

## Test method

The baseline is `da5a8e8` on Debian Trixie amd64, GCC 14 Release, GDAL 3.10.3 and an AMD EPYC 9V74 VM. Visual captures use Vulkan via Mesa Lavapipe on Xvfb. The tests cover CPU preparation, cache reopening and software-rendered frames. Raspberry Pi hardware results and interactive frame rates with a hardware Vulkan driver remain unmeasured.

The preparation runs use two workers and four real NOAA ETOPO 2022 raster subsets per view. The source is the 15 arc-second ERDDAP grid. Larger requests select a stride to keep subsets small. Cold runs start with the downloaded rasters and no prepared meshes. Warm runs reopen the same mesh cache in a new process. Times are wall-clock medians of three runs and include process startup. The operating system's page cache can remain warm across attempts.

| View | Cold | Warm | Cold peak RSS | Warm peak RSS | Built triangles | Prepared mesh bytes |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| New York Harbor | 127 ms | 87 ms | 51.6 MiB | 36.1 MiB | 32,768 | 462,163 |
| Hawaii | 129 ms | 83 ms | 51.5 MiB | 36.0 MiB | 18,432 | 261,808 |
| Open Pacific | 117 ms | 73 ms | 51.4 MiB | 36.0 MiB | 18,432 | 261,990 |

Each warm run reopened all four meshes and rewrote zero mesh files. The figures above use rasters without ENC constraints. The prior offshore decimator saved zero triangles in these crops.

An alternating three-run comparison on the rebased implementation measured 120/112 ms baseline cold/warm versus 137/88 ms candidate in Hawaii, 137/97 versus 165/110 ms in New York and 163/84 versus 127/110 ms in the open Pacific. The existing detailed mesh pipeline had mixed timing changes under concurrent builds. The worldwide draft adds a faster usable fallback where local meshes are unavailable.

Baseline Vulkan snapshots at 640 × 400 pixels and 65° tilt reported zero usable relief tiles for New York Harbor, Hawaii, the open Pacific and the antimeridian with an empty offline relief cache. The three baseline snapshots with the four matching ETOPO rasters published an initial CPU mesh in 36, 49 and 24 ms respectively. These timers start after the renderer and initial application objects have been created. CPU mesh publication and first Vulkan presentation measure different events.

The coarse CEDA GEBCO 2026 subset took 7.84 seconds and transferred 1,843,780 bytes for a 1,350 × 675 Int16 grid in one separate request from the same VM. A fresh CLI installation of the coarse and medium tiers together took 26.30 seconds. The medium tier used 29,229,880 bytes for a 5,400 × 2,700 grid. Offline status and verification took 0.13 and 0.23 seconds on that cache. [GEBCO 2026](https://www.gebco.net/data-products/gridded-bathymetry-data) · [NOAA ETOPO 2022](https://www.ncei.noaa.gov/products/etopo-global-relief-model)

## Worldwide draft and refinement

The installed coarse cache occupied 1,843,780 bytes. The rebased implementation presented an offline draft at each of 25 viewpoints with Vulkan validation enabled. Time from active tilt to first draft frame was 47 ms median and ranged from 38 to 80 ms in that run. An earlier run had a 45 ms median and one 363 ms frame. These are single samples per view with other workspace builds running. The first refined frame uses four ETOPO subsets already on disk and includes any local mesh preparation.

| View | First draft-only frame | First refined frame | First detail frame after restart |
| --- | ---: | ---: | ---: |
| Hawaii | 62 ms | 79 ms | 60 ms |
| Open Pacific | 59 ms | 97 ms | 87 ms |
| Antimeridian | 40 ms | 57 ms | 108 ms |
| New York Harbor | 80 ms | 68 ms | 52 ms |

All four restarts reproduced their refined image and left the prepared mesh files unchanged. A malformed local NetCDF in the Hawaii test allowed the identical draft to render. The rebased Hawaii replay presented 38 frames. CPU frame-time p50, p95 and p99 were 6.8, 40.0 and 41.5 ms, respectively. Software GPU render time averaged 6.7 ms and geometry memory peaked at 2 MiB. Vulkan validation reported zero errors in the captures and interactive replay.

The equatorial Pacific draft used 18,816 triangles across 12 tiles, 23% fewer than the same tiles on the full draft grid. A flat South Atlantic sample used 15,424 across eight tiles, 6% fewer. A constant-depth test fixture used 176 triangles per tile instead of the full draft grid's 2,048. Real terrain simplified less because the error check retains variation.

A live BlueTopo download near the Verrazzano Narrows Bridge found coverage in eight of nine requested regions. Those eight tiles prepared offline in 104 ms at two workers. In a separate chart-free viewport, five prepared NAVD 88 meshes reopened from disk and displayed over the GEBCO draft after 51 ms. The coarse transition remains visible at the edge of that survey crop.

A separate cold offline launch used NOAA ENC cells `US5NYCCF` and `US5NYCCG` alongside BlueTopo. The first draft frame appeared after 82 ms and the first detailed frame after 1.36 seconds in the same launch. The loader reported MLLW as the chart datum and omitted incompatible NAVD 88 samples where the local conversion was unavailable. The Vulkan log showed zero validation errors.

![Matched Hawaii renders before and after the worldwide draft and ETOPO refinement](world-relief-hawaii.png)

### Detail edges and survey metadata

Three alternating warm 60-frame runs used the same 640 × 400 Hawaii viewport at 65° tilt with one ETOPO tile over the GEBCO draft. In 37 rows with an exposed hard edge, the mean adjacent RGB-channel jump on the 0–255 scale fell from 59.3 to 3.9. The mean peak jump across the 12-pixel transition band fell from 60.1 to 17.8. Median run-average GPU render time on Lavapipe was 5.75 ms before feathering and 5.84 ms with feathering. CPU frame-time p50 was 6.05 and 6.36 ms. Geometry uploads occupied 0.466 MiB in both versions.

The review update separates opaque cores from translucent edges to preserve overlapping terrain regardless of submission order. The revised Hawaii image matched the earlier feathered image byte for byte. During a second set of three alternating 60-frame runs with concurrent builds, median run-average Lavapipe GPU render time was 4.82 ms without feathering and 6.21 ms with the revised renderer. CPU frame-time p50 was 5.22 and 6.55 ms. A same-session timing comparison between the two feather implementations remains unavailable.

![Matched Hawaii detail edge before and after the opacity taper](world-relief-boundary.png)

A live New York Harbor request cached one GEBCO elevation crop and its co-registered classification crop in 4.68 seconds. The TID file used 15,148 bytes. The cache verifier reported zero invalid entries.

Within a survey's coverage, the bounded distance ramp reduced the largest adjacent height step in a synthetic 600 m gap fixture from 410.2 m to 288.9 m. The fixture retained 1,044 triangles and neighboring mesh builds agreed at the shared edge. Three alternating runs of 60 warm preparations measured the median `prepareReliefMesh` time of 4.14 ms before the ramp and 4.28 ms after it for a real GMRT Atlantic crop. The triangle count changed from 1,590 to 1,662. In a real CHS Vancouver crop, the times were 5.69 and 5.72 ms with 18,432 triangles in both cases. These are amd64 CPU measurements.

### Sydney Harbour

One desktop CLI run fetched 12 bounded AusBathyTopo crops in 7.51 seconds. The crops occupied 69,434 bytes. Offline preparation built all 12 meshes in 134 ms with two workers, and cache verification found zero invalid entries. The following software Vulkan snapshots use the same offline view at 65° tilt without ENC cells. The initial draft appeared at 88 ms in the draft-only launch. With already prepared Australian crops, the first detailed frame appeared at 67 ms in a separate launch. The two timings are single observations. [Geoscience Australia AusBathyTopo 2023](https://doi.org/10.26186/148758)

| Installed GEBCO draft | Draft with cached AusBathyTopo |
| --- | --- |
| ![Sydney Harbour viewport with the offline GEBCO draft](world-relief-sydney-draft.png) | ![Same Sydney Harbour viewport refined by Australian topography and bathymetry](world-relief-sydney-refined.png) |

## Reproduce the comparisons

Run the capture tool in an X11 environment with Vulkan. The workflow imports the bundled GEBCO coarse grid and publishes PNGs, renderer profiles, provider transfer durations and individual logs. Use `--world-grid PATH` to test a different local NetCDF. A second pass reverses the light to check that terrain shading is visible even when the baseline and draft match. It captures each view with a clean baseline cache, an installed draft, one local ETOPO tile, four adjacent ETOPO tiles and the prepared cache reopened in a new process. The refined and reopened snapshots must match, and the second process must leave the prepared terrain database unchanged. The Hawaii case tests a corrupt local raster and checks that the draft stays available.

```sh
xvfb-run -a python3 tools/render_world_relief.py ./build/chartplotter ./world-relief-visuals \
  --baseline /path/to/baseline/chartplotter --all-geographies --stress
```

The interactive replay tilts past 60°, waits for draft geometry to be presented, then pans, zooms and rotates in rapid bursts under constrained memory budgets. It verifies a rendered frame on each of ten exits and re-entries before closing. Use the Vulkan validation layer to verify synchronization during the replay. Each snapshot tests the cache contents visible in a distinct launch. Measuring network-on refinement requires a separate live run.

The extended viewpoints cover North America, Europe, Latin America, the Caribbean, Australia, New Zealand, the Mariana Trench, the Arctic and Antarctic, the Mid-Atlantic Ridge and the Rhine and Mississippi rivers. These additional captures exercise the offline world grid. Regional source coverage and ENC alignment require tests with the relevant local data. Run `tools/benchmark_preparation.py` with two builds using the current normalized-terrain format and a representative local cache to compare preparation throughput with real regional data and ENC constraints.

## Viewport change during a pending transfer

The opt-in CPU benchmark exercises `ReliefLoader` with two disjoint viewports and an in-process ETOPO transport. It blocks the old request until the provider observes cancellation. It then holds the new exact crop until the loader publishes the new viewport's cached parent mesh. Releasing the response allows the loader to replace that mesh. Each run uses a fresh chartplotter cache and verifies the sequence. The measured intervals exclude HTTP and Vulkan.

Across 20 amd64 runs, the median was 0.023 ms from the viewport change to cancellation observed by the old transport, 8.99 ms to the new request, and 20.44 ms to the first observation of the cached coarse mesh. The refined mesh was observed a median of 10.02 ms after the new response was released.

```sh
cmake --build build --target relief-transfer-benchmark
build/relief-transfer-benchmark --runs 20
```

## Native GEBCO transfer and raster access

CEDA reported a 7,466,018,396-byte NetCDF object with a strong ETag and byte ranges. A 32 MiB byte range transferred in 7.38 seconds at 4.55 MB/s. A regular stream stopped after 32 MiB transferred in 12.07 seconds at 2.78 MB/s. These short default curl probes transferred more slowly than the longer application run. A conditional curl resume at the start of the final 4 MiB returned `206` and reproduced the independently downloaded tail. [GEBCO 2026 source and access](https://www.gebco.net/data-products/gridded-bathymetry-data/gebco2026-grid)

An interrupted `--download-relief-world --relief-resolution full` run retained 115,994,624 bytes after 14 seconds. A second invocation continued from 110.6 MiB in its progress output and appended 167,645,184 bytes in 16 seconds. The stored HTTP validator and first attempt's SHA-256 prefix remained identical. The offline verifier reported the exact 283,639,808-byte partial download and zero invalid entries.

A subsequent transfer reached the exact published file length. The installation attempt exposed a GDAL driver selection issue for HDF5-backed NetCDF under the cache filename. An explicit NetCDF driver probe now opens the file under that name. Regression tests verify the import, cache inspection and offline rendering of a NetCDF4 grid. An interrupted verification keeps the complete body staged for retry. A failed verification retains the body as an invalid cache entry, and `--refresh` replaces it.

The repaired installer resumed from 670,179,328 bytes, transferred the remaining 6,795,839,068 bytes, and atomically published the 7,466,018,396-byte native grid in 420.1 seconds. The HTTP validator stayed unchanged. Full offline verification reported zero invalid entries in two separate runs of 15.94 and 30.41 seconds. A separate offline reopen preserved the file's inode, size and modification time. Matched medium and native captures showed different terrain at Mauna Loa, the Fiji antimeridian, and the Antarctic Peninsula. First native frames appeared after 61, 78, and 117 ms respectively under Lavapipe with Vulkan validation.

GDAL opened the actual native header as a north-up WGS 84 grid with 86,400 × 43,200 signed Int16 elevations and 15 arc-second spacing. The HDF5 elevation array occupies a contiguous extent. Targeted byte ranges reproduced all 64 elevations in each of four windows from independently requested CEDA NetCDF subsets. The windows were in Hawaii, both sides of the antimeridian, and Antarctica. The diagnostic fixture used sparse storage for the unread portions and stayed outside the application cache.

Five alternating runs on the same amd64 executor compared the 5,400 × 2,700 GEBCO medium grid with lossless 256 × 256 tiled GeoTIFF conversions. Each run used 240 identical pseudorandom 256 × 256 sample windows, an 8 MiB GDAL block cache, and warm OS file caches. Every format produced the same signed elevation array. The sequential scan reads one full array. Encode time includes GDAL process startup and is a single sample per output.

| Raster format | Bytes | 240 windows | Sequential scan | Encode |
| --- | ---: | ---: | ---: | ---: |
| Provider NetCDF | 29,229,880 | 208 ms | 16 ms | — |
| Uncompressed tiled GeoTIFF | 31,728,386 | 13 ms | 8 ms | 313 ms |
| Tiled GeoTIFF with Deflate level 6 | 17,758,980 | 255 ms | 87 ms | 842 ms |
| Tiled GeoTIFF with Zstandard level 3 | 17,435,047 | 183 ms | 64 ms | 356 ms |

Native NetCDF supports simple streaming installation and fast sequential verification. Uncompressed tiled GeoTIFF had the shortest warm random reads in this workload. Zstandard used 40% less space than the provider file and decoded faster than Deflate here. Results for native-size windows on SD and SSD storage require separate tests before choosing a different storage format. Geographic subset requests remain the default for small areas.

## Opt-in Raspberry Pi 4 and 5 benchmark

Run the benchmark in a local desktop session with the Pi's Mesa V3DV Vulkan driver. The hardware guard checks the Linux device-tree board model, arm64 userspace and the actual Vulkan device selected by Chartplotter. Hosted arm64 CI checks build and runtime compatibility with software Vulkan. Physical Pi performance remains unmeasured. [Mesa V3D and V3DV documentation](https://docs.mesa3d.org/drivers/v3d.html)

Provision a dedicated cache before timing. For draft-only measurements, install just the coarse world grid. For a second run with detail, use a separate cache containing the same coarse grid and the relevant downloaded rasters. Preprocess the detailed cache once for restart measurements. Preserve both raw and prepared inputs for matched comparisons across boards and binaries.

```sh
chartplotter --cache-dir ./pi-relief-draft --download-relief-world
python3 tools/benchmark_world_relief.py "$(command -v chartplotter)" ./pi-relief-draft-report \
  --cache-dir ./pi-relief-draft --expect-pi --runs 5 --frames 120
```

Run again with `--cache-dir ./pi-relief-detailed` and a new output directory to measure a pre-provisioned detailed cache. Add `--stress` from an X11 session with `xdotool` to replay rapid viewport changes. The report retains per-run Vulkan logs, screenshots, first-draft and first-detail timings, upload and geometry totals, and p50, p95 and p99 frame times. Compare the same window size, case, disk type and worker count. Record board memory, storage medium, cooling and any thermal throttling with the results. Use `tools/benchmark_preparation.py` on the same input cache to measure cold preparation throughput and peak RSS separately from rendering.
## Bootstrap, cache publication, and native reads

On Debian Trixie amd64 with GDAL 3.10.3, five alternating source-level
repetitions measured the time from creating the worldwide source to
retrieving the root. These runs used the normal OS page cache and an
empty derived cache on each cold pass. The medium-grid case copied the
raw sources into the test cache before either run. Viewer startup and
frame presentation are measured separately.

| Source and derived cache | Reviewed root | Packaged bootstrap root |
| --- | ---: | ---: |
| Packaged coarse, cold | 71.9 ms | 5.0 ms |
| Packaged coarse, warm | 1.6 ms | 1.4 ms |
| Packaged coarse and installed medium, cold | 83.7 ms | 41.9 ms |
| Packaged coarse and installed medium, warm | 1.5 ms | 1.3 ms |

The packaged database contains five canonical heightfields in the current
normalized format and adds 45,056 bytes to the package. The first coarse
tile can be returned without registering GDAL or opening a writable terrain
database when the package is the selected source. First access below this
bootstrap set initializes GDAL if it needs to read the raw raster. The
medium-grid cold test still includes metadata validation. The installation
and import commands now prime the worldwide catalog and selected root so
the viewer can reuse them.

The headless worldwide experiment requested 100, 1,000 and 10,000 distinct
tiles from the same installed medium GEBCO NetCDF. The first two groups used
zoom five and the last group used zoom seven. Windows cover the globe in
Morton order, including smooth ocean, rough seabed, land and coasts. Rates
below are medians of five alternating passes at each worker count and
exclude root setup. The allocator and filesystem were shared with other
work in the executor.

| Tiles | Workers | Reviewed cold / warm tiles/s | Batched cold / warm tiles/s |
| ---: | ---: | ---: | ---: |
| 100 | 1 | 929 / 12,507 | 807 / 10,701 |
| 100 | 2 | 1,458 / 10,929 | 929 / 22,353 |
| 100 | 4 | 1,556 / 18,459 | 841 / 15,429 |
| 100 | 8 | 1,064 / 2,712 | 1,255 / 10,308 |
| 1,000 | 1 | 1,130 / 25,251 | 1,977 / 28,024 |
| 1,000 | 2 | 2,392 / 13,925 | 3,181 / 36,689 |
| 1,000 | 4 | 4,685 / 8,853 | 3,929 / 42,151 |
| 1,000 | 8 | 5,778 / 6,985 | 4,179 / 49,995 |
| 10,000 | 1 | 1,772 / 29,176 | 3,707 / 26,550 |
| 10,000 | 2 | 7,477 / 15,051 | 5,594 / 48,068 |
| 10,000 | 4 | 16,536 / 20,767 | 6,486 / 71,592 |
| 10,000 | 8 | 25,061 / 21,252 | 5,459 / 82,076 |

A separate 10,000-tile persistence check counted 2,247 prepared rows
after the reviewed eight-worker run and all 10,000 after the batched run.
The old queue could report usable CPU tiles and drop their cache writes.
The revised eight-worker run took 1.69 s cold and 101 ms warm and incurred
128.3 MB of reported physical writes cold and 0.19 MB warm. It reached
70 MiB RSS cold. In the same check both one-worker runs stored all 10,000
tiles. The batched run took 3.12 s versus 7.17 s and reduced reported
physical writes from 364.9 MB to 123.5 MB. Cache completion and reuse
account for much of the difference between the cold and warm rate tables.
The highest median cold rate for 10,000 tiles was at four workers.

A 1,000-tile profile with the old publishing behavior and eight workers
recorded 1,596 ms of aggregate wait against the NetCDF reader, 187 ms of
raster reads, 462 ms across SQLite connection setup, and 280 ms in cache
publication. These durations overlap across workers. Compression ran for
617 tiles. Headless publication now waits for queue space and flushes the
last partial batch. Interactive publication keeps its nonblocking
best-effort behavior.

The same real medium raster was used to compare 1,000 randomly ordered
zoom-five windows with several raster-reader layouts. All runs prepared
1,000 rows. These whole-pipeline figures include normalization,
compression, and persistent publication. The tiled GeoTIFF and COG used
the formats measured in the storage prototypes.

| Layout | Cold 1 worker | Cold 8 workers | 8-worker syscall reads | 8-worker peak RSS |
| --- | ---: | ---: | ---: | ---: |
| Shared NetCDF | 704 ms | 389 ms | 52 MB | 71 MiB |
| Independent NetCDF handles | 647 ms | 826 ms | 325 MB | 254 MiB |
| 32-pixel uncompressed tiled GeoTIFF | 666 ms | 270 ms | 75 MB | 92 MiB |
| 128-pixel Zstandard COG | 892 ms | 264 ms | 91 MB | 147 MiB |

Each NetCDF driver call still goes through the library's global lock.
Independent handles also duplicate the GDAL block cache. The tiled
formats helped at eight workers and required another file. The native
GEBCO path below uses the original file and avoids that storage cost.
[GDAL raster thread-safety limits](https://gdal.org/en/stable/development/rfc/rfc101_raster_dataset_threadsafety.html#usage-and-design-limitations)

### Native GEBCO elevation windows

The native GEBCO 2026 ice-surface grid downloaded through the normal CLI
was 7,466,018,396 bytes. The amd64 run downloaded and verified it in 8 min
4 sec. Its 86,400 × 43,200 elevation array is signed Int16 and stored
contiguously in HDF5. A 100-window experiment checked identical signed
samples in all three access paths. Reported syscall reads include reading
source metadata. The underlying page cache was uncontrolled between
experiments.

| Reader | Median read time | Syscall reads | Peak RSS |
| --- | ---: | ---: | ---: |
| GDAL classic raster | 1,344 ms | 2,253 MB | 534 MiB |
| GDAL multidimensional hyperslabs | 204 ms | 911 MB | 37 MiB |
| Validated positional reads | 18.6 ms | 11 MB | 36 MiB |

The application checks the GDAL metadata and HDF5 layout before using
positional reads. A matching layout uses the original open file, reads
only the necessary longitude spans, and allows concurrent reads. Other
rasters continue through the GDAL raster reader. Both paths use the
same filtering and sample lattice.

Five alternating source-pipeline passes prepared 100 matched zoom-nine
tiles from the same native grid, with the positional path enabled or
disabled. Timing starts after root setup. Both paths published all 100
tiles. The 101 database rows, including the root, had identical generation,
sample payload and complete provenance at every worker count. The OS
page cache was warm for the paired runs.

| Workers | GDAL cold / warm | Positional cold / warm | Cold syscall reads, GDAL / positional | Cold peak RSS, GDAL / positional |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 717.39 / 5.31 ms | 43.60 / 5.84 ms | 706 / 3.27 MB | 543 / 44 MiB |
| 2 | 452.19 / 2.83 ms | 26.34 / 2.73 ms | 706 / 3.68 MB | 544 / 45 MiB |
| 4 | 451.24 / 3.85 ms | 14.97 / 2.26 ms | 706 / 3.86 MB | 545 / 46 MiB |
| 8 | 533.59 / 6.05 ms | 14.66 / 5.54 ms | 707 / 3.96 MB | 548 / 48 MiB |

At eight workers, cold preparation averaged 3.45 active CPU cores
with positional reads and 1.09 cores through the raster driver.
Observed physical reads were zero in the paired test because pages
were resident. A separate 1,000-tile pass with storage reads took
14.33 s at one worker and fetched 348 MB from storage for 36 MB of
syscall reads. The same workload with resident pages took 132 ms at
eight workers and persisted all 1,000 native tiles. The source is
stored in global scanlines, which scatters cold regional reads across
many filesystem pages. These runs do not establish Raspberry Pi
storage or frame rates.

A single 10,000-tile traversal over the same actual native grid measured a
larger storage-bound workload. The cold column starts with a fresh derived
cache. Kernel page residency varied across the runs and warm reopens also
performed about 23 MB of physical reads apiece. All 10,000 tiles persisted
at every worker count.

| Workers | Cold | Warm | Cold physical reads | Cold physical writes | Cold peak RSS |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 68.60 s | 225 ms | 7.44 GB | 115 MB | 45.7 MiB |
| 2 | 40.90 s | 210 ms | 8.26 GB | 121 MB | 45.8 MiB |
| 4 | 21.92 s | 148 ms | 7.90 GB | 124 MB | 47.6 MiB |
| 8 | 16.93 s | 62 ms | 8.46 GB | 129 MB | 51.7 MiB |

The eight-worker cold run reached 591 tiles per second, 4.05 times the
one-worker rate. The source contains all rows in a single contiguous global
array. Reading small windows across distant regions causes page and read-ahead
traffic well beyond the 484 MB of user-space read syscalls for the
eight-worker run. The workloads keep the original elevation file in place
and persist about 28 MB of bounded normalized data.

#### Verified cold source pages

A separate Debian Trixie amd64 diagnostic ran the same source at zoom 9
on an ext4 workspace and compared traversal and Linux read advice. It
used eight workers confined to five CPU cores. `POSIX_FADV_DONTNEED` and
`mincore` confirmed zero resident pages of the native file before each
process opened it. The derived cache was fresh. The counters begin
after catalog and root setup. `/proc/self/io` reports storage reads
separately from bytes returned to user space, which also include
normalized-cache database traffic. Other renderer processes ran during
part of this diagnostic, so the single-run times describe this host and
workload.

| 10,000 tiles | File advice | Elapsed | Storage read | Syscall read | Storage / syscall | Peak RSS |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Worldwide Morton | Normal | 20.56 s | 9.818 GB | 487.6 MB | 20.14× | 77.6 MiB |
| Worldwide scanline | Normal | 22.47 s | 5.881 GB | 575.2 MB | 10.22× | 79.5 MiB |
| Worldwide Morton | Random | 25.98 s | 3.310 GB | 492.2 MB | 6.72× | 77.8 MiB |
| Worldwide scanline | Random | 22.82 s | 3.310 GB | 566.2 MB | 5.85× | 83.0 MiB |
| Pacific scanline | Normal | 5.53 s | 2.130 GB | 789.2 MB | 2.70× | 85.4 MiB |
| Pacific shuffled | Normal | 5.97 s | 1.061 GB | 759.6 MB | 1.40× | 85.8 MiB |
| Pacific scanline | Random | 9.74 s | 0.533 GB | 811.7 MB | 0.66× | 81.8 MiB |

Scanline order reduced physical reads by 40% with the existing reader.
Random advice reduced them by 66% for the Morton workload and increased
its elapsed time by 26%. For the Pacific rows it reduced physical reads
by 75% and increased elapsed time by 76%. Kernel read-ahead traded extra
bytes for throughput on this disk. A ratio below one is possible when
many sample requests reuse the same source pages. The worldwide variants
persisted identical tile keys, payloads and provenance. The Pacific
variants also matched within their own tile set.

The native worldwide workload requests 327.4 MB of elevation samples, but
those spans intersect 3.310 GB of distinct 4 KiB source pages. This is the
cold read floor for that sparse set on the existing file layout. A
contiguous set of 10,000 Pacific tiles requests 574.0 MB and intersects
0.533 GB of distinct source pages. Reordering or read advice alone cannot
bring scattered cold worldwide accesses down to 2–3× amplification on
global scanlines. Spatially blocked storage would need to repay its first
read and write costs across later reuse. The normalized derived cache
already avoids further source reads for repeated prepared tiles.

#### Bounded native scanline lookahead

The original bounded policy advised random access on its validated positional
handle. When the first read of a narrow window batch took more than
70 µs, it asked Linux for the exact byte ranges of the remaining rows in
that batch. A batch includes at most 72 rows. Tiles still read the
original signed samples through `pread`, and cancellation between rows
also stops lookahead. The advisory path needs no user-space block cache
or second copy of the elevation grid. Full-width verification stays on
ordinary positional reads. Four advised-cold 600-row verification runs
had identical sample sums and medians of 271 ms before and 244 ms with
random advice.

The following results compare the pinned native reader with the same
reader plus bounded lookahead. Each run used eight workers confined to
four cores and the same files on the same Trixie amd64 executor. The
100- and 1,000-tile cases show medians with both observed times as a
range. The 10,000-tile cases are one run per configuration. Source
pages were confirmed cold before each launch, and all prepared tile
keys, payloads and provenance agreed within each workload.

| Cold source and derived cache | Before elapsed | Lookahead elapsed | Before storage reads | Lookahead storage reads |
| --- | ---: | ---: | ---: | ---: |
| 100 worldwide | 244 ms (242–247) | 108 ms (97–119) | 39.36 MB | 39.36 MB |
| 1,000 worldwide | 3.02 s (2.57–3.48) | 0.99 s (0.90–1.09) | 395.41 MB | 393.30 MB |
| 10,000 worldwide | 18.21 s | 9.66 s | 9.577 GB | 3.317 GB |
| 100 Pacific | 187 ms (155–218) | 130 ms (116–143) | 8.24 MB | 7.48 MB |
| 1,000 Pacific | 1.01 s (0.97–1.04) | 0.66 s (0.62–0.70) | 84.95 MB | 51.85 MB |
| 10,000 Pacific | 5.18 s | 6.39 s | 2.130 GB | 0.533 GB |

The 10,000-tile worldwide pass improved from 549 to 1,035 tiles per
second. It reduced physical storage reads by 65% and brought storage
reads per syscall byte from 19.61× to 6.89×. Syscalls read 488.4 MB
before and 481.4 MB with lookahead. Storage writes were 127.9 MB and
133.4 MB, and peak RSS was 78.3 MiB and 77.6 MiB. The equivalent dense
Pacific pass saved 75% of storage reads and took 23% longer. Syscalls
read 790.3 MB and 812.6 MB. Both workloads approached their distinct
native source page floor. Repeat the measurements on Pi SD and SSD
storage to establish the device-specific balance.

The repeated warm cases below incurred no physical reads during these
measured preparation phases. `Resident source` uses a fresh derived
cache. `Warm derived` reopens the rows already published for the workload.

| Workload | Resident source before / lookahead | Warm derived before / lookahead |
| --- | ---: | ---: |
| 100 worldwide | 15.3 / 23.6 ms | 6.9 / 7.0 ms |
| 1,000 worldwide | 175 / 152 ms | 21.3 / 17.6 ms |
| 100 Pacific | 21.4 / 27.0 ms | 7.6 / 6.6 ms |
| 1,000 Pacific | 164 / 185 ms | 17.0 / 15.3 ms |

#### Probing for cold rows within a window

Overlapping tiles can warm the beginning of a source window while later
rows still need storage access. The reader now starts its next probe
eight rows after a fast read. A slow read schedules one bounded batch of
72 rows and defers further probes until that batch ends. The policy uses
local read latency and leaves the shared descriptor's random advice in
place. It needs no shared history, additional file, or resident block
cache. Full-width verification continues to read without lookahead.
[Linux file advice](https://www.man7.org/linux/man-pages/man2/posix_fadvise.2.html)

Five alternating pairs compared the `290ace73` native path with the
updated reader on the 7.47 GB GEBCO grid at zoom 9. Both builds used
eight preparation workers pinned to CPUs 5–8 on Debian Trixie amd64.
Each pass prepared into a fresh derived database. Cold runs started with
`mincore` confirming zero resident source pages. The source stayed on
ext4. The 10,000-tile worldwide pairs also used ext4 for the derived
database, and the Pacific pairs used tmpfs for the derived database.
Each pair accepted only runs that published every requested tile. Tile
keys, compressed samples, error values, and full provenance matched
within each workload.

| Workload | Reviewed median / p95 / p99 | Updated median / p95 / p99 | Reviewed / updated median physical reads |
| --- | ---: | ---: | ---: |
| 10,000 worldwide, verified cold | 9.53 / 9.95 / 9.98 s | 9.20 / 9.42 / 9.44 s | 3.320 / 3.327 GB |
| 10,000 Pacific, verified cold | 5.98 / 6.56 / 6.65 s | 4.38 / 5.13 / 5.20 s | 537.1 / 533.2 MB |
| 1,000 worldwide, primed source | 131 / 140 / 140 ms | 138 / 166 / 170 ms | 0 / 0 MB |
| 1,000 Pacific, primed source | 118 / 181 / 193 ms | 117 / 119 / 119 ms | 0 / 0 MB |

Cold Pacific throughput rose from 1,672 to 2,285 tiles per second.
Median voluntary context switches fell from 178,765 to 101,867 in
the Pacific and from 122,820 to 67,114 worldwide. Peak cold process
RSS was 78.2 to 78.5 MiB worldwide and 80.8 to 80.2 MiB in the
Pacific. The cold Pacific time ranges were 5.37–6.68 s before and
3.60–5.22 s after this change. Worldwide ranges were 9.14–9.99 s
and 7.89–9.45 s. These five runs per configuration give limited
tail resolution.

The primed worldwide median was 7 ms slower. One updated pass
performed 12.3 MB of physical reads, contributing to its higher
tail. A fresh derived database and resident source pages still
require sample reads and probes. An already-normalized tile returns
from the derived database before entering the raster reader.

A single preliminary cold run per policy measured Pacific times
of 5.62 s with 36-row batches and 7.54 s with 144-row batches.
Kernel normal advice took 5.58 s and read 2.134 GB of storage,
approximately four times the 72-row adaptive policy's 0.533 GB.
The repeated comparison kept the adaptive 72-row policy. No
new native format or full-size source copy was needed.

Build the source harness with the same options as the Trixie build.
Build a control without `-DCHART_API_TERRAIN_HDF5` to measure the GDAL raster
reader with the same preparation pipeline.

```sh
c++ -std=c++20 -O3 -DNDEBUG -Isrc -DCHART_API_TERRAIN_HDF5 \
  "-DCHART_API_BUILD_TERRAIN_GRID_PATH=\"$PWD/assets/gebco-2026-coarse.nc\"" \
  '-DCHART_API_PROJ_DATA_DIR="/usr/share/proj"' \
  $(pkg-config --cflags gdal libzstd sqlite3 libcrypto hdf5-serial) \
  tools/benchmark_world_source.cpp \
  src/terrain/{terrain_source,world_elevation_raster,terrain_store,terrain_trace}.cpp \
  src/scheduler/scheduler.cpp src/util/{gdal_registration,zstd_codec,cache_file}.cpp \
  $(pkg-config --libs gdal libzstd sqlite3 libcrypto hdf5-serial) -pthread \
  -o /tmp/benchmark-world-source

cache=$(mktemp -d)
mkdir -p "$cache/world-relief-v1"
ln -s "$native_cache"/world-relief-v1/{coarse,medium,full}.grid "$cache/world-relief-v1/"
taskset -c 5-8 /tmp/benchmark-world-source "$cache" 8 10000 9 spatial --cold-native
taskset -c 5-8 /tmp/benchmark-world-source "$cache" 8 10000 9 spatial
```

Use a fresh derived cache for each worker count, tile count and order.
Repeat with 100, 1,000 and 10,000 tiles. `spatial` is worldwide Morton
order, `rows` groups the same IDs by latitude and longitude, and `random`
shuffles the same IDs. `regional` and `regional-random` do the same local
North Pacific workload in scanline and shuffled order. Place the fresh
cache on the storage medium being measured. Separate resident source
pages from a warm derived cache by running another fresh cache with the
same source links, without `--cold-native`. Use symlinks so changing
link counts does not invalidate the source generation.
The paired cold Pacific runs used `regional` and kept the derived
database on tmpfs. Primed runs used a fresh derived database after
preparing the same 1,000 source tiles in a separate cache. Compare
`cache_rows_after` and ordered terrain rows before accepting a run.

`--cold-native` only advises eviction of the file linked as `full.grid`
and checks its page residency. Omit it to leave OS cache state intact.
The Linux random-advice control adds
`posix_fadvise(fd, 0, 0, POSIX_FADV_RANDOM)` after native layout validation
in the standalone reader build.
Set `CHART_API_TERRAIN_TRACE` for profiling runs. The
`world_native_positional_read` spans count requested native bytes.
Leave tracing disabled for timing comparisons. To regenerate the
packaged bootstrap, point `CHART_API_BUILD_TERRAIN_GRID_PATH` at a temporary
copy of the raw GEBCO coarse asset in a directory without a bootstrap
database. Run the harness with a fresh cache and `--bootstrap`, then
checkpoint and compact its normalized database. It must contain five
canonical rows with the matching raw raster digest.
