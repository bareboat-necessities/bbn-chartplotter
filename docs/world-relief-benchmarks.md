# Worldwide relief benchmarks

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

## Reproduce the comparisons

Run the capture tool in an X11 environment with Vulkan. The workflow publishes PNGs, renderer profiles, provider transfer durations and individual logs. It captures each view with a clean baseline cache, an installed draft, one local ETOPO tile, four adjacent ETOPO tiles and the prepared cache reopened in a new process. The refined and reopened snapshots must match, and the second process must leave the prepared mesh files unchanged. The Hawaii case tests a corrupt local raster and checks that the draft stays available.

```sh
xvfb-run -a python3 tools/render_world_relief.py ./build/chartplotter ./world-relief-visuals \
  --baseline /path/to/baseline/chartplotter --all-geographies --stress
```

The interactive replay tilts past 60°, waits for draft geometry to be presented, then pans, zooms, rotates and repeatedly crosses the tilt threshold under constrained memory budgets before closing. Use the Vulkan validation layer to verify synchronization during the replay. Each snapshot tests the cache contents visible in a distinct launch. Measuring network-on refinement requires a separate live run.

The extended viewpoints cover North America, Europe, Latin America, the Caribbean, Australia, New Zealand, the Mariana Trench, the Arctic and Antarctic, the Mid-Atlantic Ridge and the Rhine and Mississippi rivers. These additional captures exercise the offline world grid. Regional source coverage and ENC alignment require tests with the relevant local data. Run `tools/benchmark_preparation.py` with the same pair of builds and a representative local cache to compare preparation throughput with real regional data and ENC constraints.
