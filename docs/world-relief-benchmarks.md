# Worldwide relief benchmarks

These measurements describe historical revisions that used CPU relief meshes.
Use the terrain benchmark report for the current CDLOD implementation. [Current benchmarks](terrain-benchmarks.md)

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

Run the capture tool in an X11 environment with Vulkan. The workflow publishes PNGs, renderer profiles, provider transfer durations and individual logs. It captures each view with a clean baseline cache, an installed draft, one local ETOPO tile, four adjacent ETOPO tiles and the prepared cache reopened in a new process. The refined and reopened snapshots must match, and the second process must leave the prepared terrain database unchanged. The Hawaii case tests a corrupt local raster and checks that the draft stays available.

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
