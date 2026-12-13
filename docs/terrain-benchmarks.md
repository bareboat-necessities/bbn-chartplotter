# Terrain redesign benchmarks

## Current-main baseline

The baseline is commit `2df48d80a5ac8e8265a2129f8173e3b7b6d2dddc` on Debian 13 amd64, GCC 14.2 and GDAL 3.10.3. The executor reports an AMD EPYC 9V74 and roughly 9.7 GiB of RAM. Vulkan captures use Mesa llvmpipe with LLVM 19.1.7 through Xvfb. Physical Raspberry Pi 4 and 5 measurements remain pending.

A fresh offline cache in New York at a 65° tilt rendered 12 flat chart frames and uploaded zero terrain meshes. Importing the 1,843,780-byte GEBCO 2026 raster enabled a first draft frame. The table gives medians from three independent launches with 60 settled frames each at 640 × 400 pixels. The Hawaii outlier reached 172.76 ms on the first launch. These timings include executor scheduling variability.

| View | First draft | CPU frame p50 | CPU frame p95 | CPU frame p99 | Mean software GPU time | Terrain uploaded |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Hawaii | 38.17 ms | 3.31 ms | 5.93 ms | 25.30 ms | 3.31 ms | 0.34 MiB |
| Open Pacific | 29.34 ms | 3.10 ms | 6.34 ms | 15.47 ms | 3.60 ms | 0.34 MiB |
| Antimeridian | 38.91 ms | 3.20 ms | 6.10 ms | 25.82 ms | 3.46 ms | 0.34 MiB |
| New York Harbor | 35.03 ms | 3.19 ms | 5.72 ms | 23.97 ms | 3.25 ms | 0.51 MiB |

The Hawaii viewport replay with a 96 MiB managed CPU and 64 MiB GPU budget passed all ten relief exit and re-entry checkpoints. It issued 154 relief uploads totaling 8.73 MiB in 74 frames. CPU frame p95 was 9.96 ms and p99 was 127.57 ms. A checkpoint observes a rendered frame after a known input sequence. Continuous geometric coverage needs separate assertions or frame capture.

Offline preparation of 16 real ETOPO rasters used two workers and produced 1,252,985 bytes of derived meshes. Six fresh/warm pairs took a median 447 ms to build and 228 ms to reopen. Every warm run reused all 16 files. The caches contained Hawaii, Open Pacific, the antimeridian and New York rasters and exercised the raster path without ENC inputs. A separate 20-run in-process transfer benchmark measured 0.029 ms median to cancel the obsolete request, 10.713 ms to request the replacement, 23.422 ms to observe its cached coarse CPU mesh, and 10.320 ms from release of the simulated response to the refined CPU mesh. CPU publication and presentation time describe different stages.

In a separate synchronization-validation capture, real NOAA cells `US5NYCCF` and `US5NYCCG` in New York plus the cached GEBCO and ETOPO rasters produced a draft frame at 64.08 ms and a detailed frame at 1.49 s. This cold chart run included S-101 portrayal preparation and four regional relief tiles. Two tiles reported unavailable vertical datum conversions. The 30-frame capture log contained zero Vulkan validation errors.

## Earlier screen-space heightfield measurements

![Identical Hawaii camera and GEBCO data on main (left) and the GPU heightfield (right)](terrain-hawaii-matched.png)

These measurements compare the legacy mesh pipeline with the earlier screen-space-selected heightfield. Both binaries used identical GEBCO sources, cameras, and 60 settled frames per launch. The run alternated binaries across three repetitions and kept their derived caches separate. Upload totals include only terrain data sent to Vulkan during each launch.

| View | Baseline first draft | Candidate first draft | Baseline CPU p95 | Candidate CPU p95 | Baseline upload | Candidate upload |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Hawaii | 64.05 ms | 68.49 ms | 10.20 ms | 5.14 ms | 0.34 MiB | 0.07 MiB |
| Open Pacific | 58.22 ms | 49.02 ms | 21.71 ms | 5.50 ms | 0.34 MiB | 0.06 MiB |
| Antimeridian | 39.14 ms | 59.59 ms | 10.82 ms | 7.71 ms | 0.34 MiB | 0.09 MiB |
| New York Harbor | 54.54 ms | 58.77 ms | 7.23 ms | 5.55 ms | 0.51 MiB | 0.04 MiB |

The candidate reduced upload volume and CPU frame p95 in all four matched cases. The first draft arrived earlier in the Open Pacific and later in the other views. Static frame p99 ranged from 33.32 to 54.95 ms in the candidate and from 23.21 to 46.67 ms in the baseline.

Each binary passed all 26 recorded Hawaii checkpoints, including active pan, zoom, rotation, tilt, and ten exits and re-entries. The candidate uploaded 24 textures totaling 0.112 MiB across 108 rendered frames. The baseline uploaded 156 meshes totaling 8.84 MiB across 91 frames. CPU frame p95 was 9.35 ms versus 16.63 ms. These timings include the replay's screenshot checkpoints. Terrain appeared in the sampled active frames. Shorelines in the automatic offline draft still reflect the coarse source.

The packaged offline grid rendered in 26 synchronization-validation captures spanning a worldwide overview, coastal harbors, inland waterways, polar views and the antimeridian. The sequence started with an empty cache and measured 49.91–203.15 ms to first draft across independent launches. The Hawaii image-content check passed. A separate Hawaii camera captured 20 frames each in standard chart, 2D shaded relief, 3D nautical chart, and exploration without Vulkan validation errors. These software Vulkan measurements leave Raspberry Pi performance to the hardware benchmark.

The matched candidate New York ENC run produced a draft in 83.92 ms and detailed relief in 1.58 s. It retained the two missing-conversion reports and presented 30 frames with zero Vulkan validation errors. The baseline and candidate are single observations with background executor work. The retained regional pipeline still dominates the detailed startup in this case.

## CDLOD transition sweep

The live transition benchmark pans a 65° orthographic camera in 8-pixel horizontal steps and reverses the same path. At the default scale of 1,450 projected metres per pixel, the virtual observer places the centre of the screen inside the level-7 distance morph band. Hawaii exercises mixed shoreline terrain. The antimeridian view also exercises wrapped world coordinates.

Each study records separate timing and image passes. The image pass aligns successive frames by the exact horizontal pan, compares the common rectangle, and reports the median maximum-channel change and the changed-pixel fraction above eight sRGB levels. The comparison includes morphing, cache replacement, shading changes and any coverage discontinuities. An SSE-to-itself check produced byte-identical aligned regions with distinct unaligned images and identical first and last frames. Read the aligned differences alongside the captured frames. A gradual morph can produce small changes even when an abrupt switch yields many unchanged intermediate frames.

```sh
python3 tools/benchmark_terrain_transitions.py before/chartplotter after/chartplotter ./cdlod-sweeps \
  --baseline-cache-dir before-cache --candidate-cache-dir after-cache \
  --view hawaii --view antimeridian
```

Use X11 with `xdotool` and Pillow and seed both caches with the same source data. The report contains exact input paths, per-step PNGs and application profiles. The timing pass omits screen reads and PNG encoding. It still waits for each application draw acknowledgement before advancing the reproducible camera path.

At 36 steps per direction with a 1.25 s wait after first draft, the settled comparison on Debian 13 amd64 with llvmpipe measured the following. Both builds used fixed visual exaggeration. Timing and upload totals cover the process, including startup. The RGB metric covers the pan frames only.

| View | Screen-space CPU p95 | CDLOD CPU p95 | Screen-space upload | CDLOD upload | Screen-space largest aligned step | CDLOD largest aligned step |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Hawaii | 3.77 ms | 9.61 ms | 0.098 MiB | 0.257 MiB | 4.90% | 0.01% |
| Antimeridian | 8.05 ms | 9.76 ms | 0.187 MiB | 0.238 MiB | 0.31% | <0.01% |

The settled CDLOD frames changed fewer aligned pixels at the largest step, at the cost of more uploads and CPU time in these two traces. An earlier CDLOD prototype used a 100 ms admission per level. With `--settle-seconds 0.25` that prototype's first step changed 7.52% in Hawaii and 21.24% at the antimeridian. The next steps changed 0.66% and 1.23%. Later steps were below 0.05% in both cases. The short interval samples the early nested admission sequence while navigation begins. The longer interval gives the initial admissions time to finish and still includes replacements triggered by the sweep.

Three matched 60-frame static captures per view compared screen-space selection and CDLOD with fixed visual exaggeration and identical GEBCO sources and cameras. Values are medians. CDLOD ran additional admission frames before the settled capture, so the application wall time was longer even where the first draft arrived sooner.

| View | Screen-space first draft | CDLOD first draft | Screen-space CPU p95 | CDLOD CPU p95 | Screen-space upload | CDLOD upload |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Hawaii | 44.50 ms | 43.09 ms | 7.70 ms | 4.95 ms | 0.07 MiB | 0.13 MiB |
| Open Pacific | 40.80 ms | 39.22 ms | 3.32 ms | 2.83 ms | 0.06 MiB | 0.06 MiB |
| Antimeridian | 41.63 ms | 35.73 ms | 5.62 ms | 5.13 ms | 0.09 MiB | 0.09 MiB |
| New York Harbor | 53.60 ms | 50.72 ms | 2.43 ms | 2.53 ms | 0.04 MiB | 0.04 MiB |

With `--view antimeridian --direction left --steps 12`, the camera center crossed ±180° in both directions. The replay passed Vulkan synchronization validation. The fraction of aligned pixels exceeding the threshold was below 0.005% in every CDLOD step.

The offline regional capture suite exercised Hawaii, Open Pacific, the antimeridian and New York without ENC data. A coarse frame preceded each ETOPO refinement. The refined runs first displayed regional tiles at 415, 447, 475 and 621 ms, respectively, in a single synchronization-validation run on llvmpipe. Warm restarts reproduced the refined images and reused the normalized store. The suite also exercised corrupted-cache recovery and 26 interactive Hawaii checkpoints.

Two additional offline captures exercised the chart-free heightfield handoff with real AusBathyTopo data near Sydney and NOAA coastal relief data near Hawaii. Regional detail appeared at approximately 670 and 694 ms respectively under Vulkan synchronization validation. Both left zero legacy meshes in their caches.

Five alternating matched llvmpipe runs exercised a native GEBCO 2026 regional crop near New York without ENC data. Cold coarse frames arrived in 44 ms with regional meshes and 56 ms with CDLOD. The first settled regional frame took 71 ms versus 547 ms cold and 54 ms versus 521 ms warm. CDLOD eliminated the CPU mesh and took longer to admit the chain of parent grids and finish the final transition. A separate validation capture reopened the same view after adding GEBCO's type identifier raster and reproduced both the image and normalized database byte for byte.

Five alternating cold and warm preparation pairs used the same 16 ETOPO crops and two workers. Median cold wall time was 243 ms in each build. Median warm time fell from 148 to 120 ms. The previous run wrote 1,252,985 bytes of regional meshes and a 32,768-byte worldwide store. The new run wrote a 139,264-byte store with 16 regional and 21 worldwide tiles. Warm runs reused the derived files and row contents. Those storage totals cover terrain products and exclude original rasters and their decoding intermediates.

A New York capture reopened that prepared cache and read four of the already stored regional rows without building meshes. Detail appeared after 679 ms and the viewer preserved all 16 previously prepared regional rows. The renderer added 16 world-only rows selected by the camera.

For new preparation measurements, use two builds with the current normalized-terrain format.

```sh
python3 tools/benchmark_preparation.py cdlod-baseline/chartplotter candidate/chartplotter \
  --cache-dir ./identical-raw-inputs --mode relief --jobs 2 --runs 5
```

## Boston Harbor ENC boundary

![Matched NOAA ENC snapshots with and without regional terrain around the chart boundary](terrain-boston-enc-coverage.png)

The matched 65° Vulkan capture used NOAA ENC US5BOSCD and real GEBCO 2026
crops on Debian Trixie amd64 with Lavapipe. Both builds used the same chart,
crops and camera. Regional detail reached both tiles that contain ENC
coverage and uncovered terrain. In those tiles, 96,681 of 104,520 sampled
pixels outside the ENC changed. All 23,256 sampled ENC interior pixels were
identical. The measurement excludes a four-pixel buffer around the coverage
boundary. Cold and warm normalized-cache images matched byte for byte, with
zero Vulkan synchronization errors. [GEBCO 2026 attribution](../assets/GEBCO-NOTICE.md)

```sh
replay_cache=$(mktemp -d)
chartplotter --cache-dir "$replay_cache" --portrayal native \
  --cell US5BOSCD --prepare-only
chartplotter --cache-dir "$replay_cache" --relief-providers gebco \
  --download-relief-bbox=-71.024,42.326,-70.957,42.36
chartplotter --cache-dir "$replay_cache" --offline --portrayal native \
  --cell US5BOSCD --relief-providers gebco --prefetch-nm 0 \
  --relief-mode 3d --view=-71.10,42.286,-70.872,42.415 \
  --tilt 65 --size 640x400 --frames 20 --snapshot boston-enc-boundary.png
```

## Early adaptive exaggeration measurements

Matched frames used the same GEBCO input, 640 × 400 viewport, 65° tilt, palette, geographic center and scale. The fixed version applied the same stretch at every scale. The adaptive version increased the visual heights at overview scales. The table reports the fraction of corresponding pixels whose largest RGB-channel difference exceeded eight levels.

| View | Ground scale | Pixels changed |
| --- | ---: | ---: |
| Himalayas | 9.59 km/px | 46.91% |
| Andes | 10.02 km/px | 49.95% |
| Mid-Atlantic Ridge | 9.89 km/px | 49.66% |
| Mariana Trench | 10.67 km/px | 57.53% |

At the Himalaya camera, a 4 km height difference projects to about 0.76 px under fixed stretch and 18.01 px under adaptive stretch in the renderer's linear height range. At the Mid-Atlantic camera, a 1.5 km seabed difference projects to about 1.65 px and 9.51 px, respectively. These are projection examples. The matching captures passed Vulkan synchronization validation and produced the same 236 persisted normalized tiles, with identical elevation payloads and provenance fields. A close New York view at approximately 32 ground m/px produced byte-identical fixed and adaptive PNGs.

That early adaptive build completed 26 synchronization-validation captures beginning from an empty offline cache, with first drafts from 47.16 to 174.00 ms. A separate cold New York Harbor run used two real NOAA ENC cells and cached GEBCO and ETOPO data. It presented the draft at 62.25 ms and detailed relief at 1.61 s while reporting unavailable datum conversions and incomplete terrain edges. The 30-frame capture had zero Vulkan validation errors. The current exaggeration curve applies across all zoom levels.

## Geometry prototypes

The repeatable CPU prototype uses 33 × 33 knots, a fixed triangle diagonal and a 257 × 257 signed height crop. It compares full-density grids, square and radial distance bands, projected geometric error, and a highest-error-first selection capped at 65,536 triangles. The square and radial bands approximate the distance criteria used by clipmaps and CDLOD. The live sweep above measures the behavior of the candidate's GPU path.

The model projects the vertical displacement of a 65° orthographic view at 1,000 metres per pixel with 2× land and 12× underwater exaggeration. The selection relaxes the two-pixel target away from its focal point. Error is relative to source samples and excludes geographic transformations, provider boundaries and edge stitching. The RMS calculation counts each crop sample once, including the final row and column. The GEBCO 2026 medium raster dimensions are 5,400 × 2,700.

| Crop | Distance bands triangles | Distance bands peak error | Projected error triangles | Projected error peak | Budgeted triangles | Budgeted peak |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Alps | 88,064 | 13.42 px | 57,344 | 3.18 px | 57,344 | 3.18 px |
| Hawaii | 88,064 | 21.57 px | 131,072 | 0.00 px | 63,488 | 22.13 px |
| New York | 88,064 | 15.53 px | 57,344 | 5.19 px | 57,344 | 5.19 px |
| Open Pacific | 88,064 | 26.44 px | 131,072 | 0.00 px | 63,488 | 26.44 px |
| South Atlantic | 88,064 | 13.75 px | 118,784 | 3.09 px | 63,488 | 13.75 px |

The rough Pacific crop required full source sampling at this scale and exaggeration. The triangle cap trades some local accuracy for a bounded workload. Preparing the prototype interpolation error index took 58–85 ms per crop. Selection traverses the existing index. Precomputed error and bounded refinement are important when coverage includes both flat terrain and rough seabed.

At equal 33 × 33 vertex density, the expanded baseline layout takes 59,424 bytes per patch for 32-byte vertices and tile-local 32-bit indices. A 35 × 35 RGBA8 elevation and classification upload takes 4,900 bytes including the halo. The approximately 12.1× reduction describes per-patch payload only. Shared topology and draw parameters are separate. Draw cost also varies with clipping, projected detail, shading and Vulkan driver behavior.

```sh
gdal_translate -q -of XYZ -srcwin 2728 519 257 257 gebco-medium.nc alps.xyz
gdal_translate -q -of XYZ -srcwin 240 920 257 257 gebco-medium.nc hawaii.xyz
gdal_translate -q -of XYZ -srcwin 1462 610 257 257 gebco-medium.nc new-york.xyz
gdal_translate -q -of XYZ -srcwin 400 1525 257 257 gebco-medium.nc open-pacific.xyz
gdal_translate -q -of XYZ -srcwin 2062 1896 257 257 gebco-medium.nc south-atlantic.xyz
python3 tools/benchmark_terrain_lod.py alps.xyz hawaii.xyz new-york.xyz open-pacific.xyz south-atlantic.xyz
```

## Storage prototypes

The table gives medians of three Linux ext4 runs over 14,112 windows on the medium GEBCO 2026 grid. Every reader returned the same 35 × 35 signed Int16 samples. The readers reopen once per pass. Random order uses a fixed seed. GDAL and SQLite each get a 4 MiB user-space cache. Warm measurements follow sequential and random priming passes. Advised-cold measurements call `fsync` and `POSIX_FADV_DONTNEED` on the relevant files outside the timer. The advisory hint can leave metadata, host and storage-controller caches warm. Other builds were active during these runs.

| Layout | Stored / allocated MB | Files | Write | Warm sequential | Warm random | Advised-cold sequential | Advised-cold random |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Source NetCDF | 29.23 / 29.23 | 1 | — | 58.55 ms | 3,216.59 ms | 257.50 ms | 3,927.77 ms |
| Tiled GeoTIFF, 32 px raw blocks | 29.51 / 29.52 | 1 | 119.95 ms | 36.83 ms | 140.19 ms | 83.37 ms | 428.73 ms |
| COG, 128 px Zstd blocks | 21.44 / 21.44 | 1 | 1,182.88 ms | 77.54 ms | 1,150.94 ms | 49.98 ms | 964.22 ms |
| Fixed blocks, pread | 34.57 / 34.58 | 1 | 183.24 ms | 17.68 ms | 33.65 ms | 14.95 ms | 778.53 ms |
| Fixed blocks, mmap | 34.57 / 34.58 | 1 | 183.24 ms | 11.17 ms | 15.21 ms | 63.07 ms | 68.27 ms |
| External Zstd tiles | 25.21 / 58.13 | 14,112 | 1,138.31 ms | 277.38 ms | 385.79 ms | 2,609.83 ms | 2,820.97 ms |
| SQLite Zstd tiles | 30.75 / 30.75 | 1 | 1,292.38 ms | 432.14 ms | 513.22 ms | 304.57 ms | 1,328.47 ms |

The fixed layouts store a dense rectilinear grid, and `mmap` gives the shortest warm random read pass. This works well for immutable packs with a predictable offset table. Tiled GeoTIFF also performs well for dense rasters. COG's larger compression blocks and random read amplification explain the higher elapsed time for small normalized windows. COG remains valuable for acquiring selected ranges from providers that support it. The normalized store must accept sparse incremental tiles with transactional source metadata. SQLite keeps the tile set in one file and limits the allocation overhead of individual files. Its extra read and decode cost makes decoded residency and reuse important.

The benchmark compares storage access and construction. The GeoTIFF inputs retain their raster grid, while each custom record contains its own duplicated boundary samples. The test SQLite transaction uses its default durability, while the flat-file write figures include closing each output and leave file flushing to the advised-cold setup. Production tiles also carry classification, provenance and source metadata. The provider range-access experiment and larger warm raster windows are described in [the existing worldwide benchmark](world-relief-benchmarks.md). Repeat these tests on each Pi storage medium and compare cold and warm runs locally before drawing SD-card or SSD conclusions.

```sh
c++ -std=c++20 -O3 tools/benchmark_terrain_storage.cpp \
  $(pkg-config --cflags --libs gdal sqlite3 libzstd) -o /tmp/benchmark-terrain-storage
/tmp/benchmark-terrain-storage gebco-medium.nc ./terrain-storage-run --drop-file-cache
```

## Shared GEBCO edges at Mauna Loa

![Mauna Loa at matched camera settings before and after joining native GEBCO edges](terrain-mauna-loa-shared-edges.jpg)

The two captures reused the same six native GEBCO 2026 crops and the same
960 × 600 camera at 65° tilt and 315° rotation. The old per-tile transition
raised a rectangular rim. Joining compatible edges removed that rim from
the replay. Two tested borders, including one between different native
crops, agreed on all 105 edge and halo samples and all 33 slopes across
each edge. At the former ridge, the median error estimated from unshaded
Vulkan pixels against the source grid fell from 336 m to 10 m. Color
quantization limits the precision of that estimate. Cold and warm captures
were byte-identical on llvmpipe with Vulkan synchronization validation.
[GEBCO 2026 attribution](../assets/GEBCO-NOTICE.md)

With the same native GEBCO crops in each offline cache, capture the tilted
view with each executable.

```sh
chartplotter --offline --basemap-only --relief-mode exploration --relief-providers gebco \
  --view=-155.70,19.40,-155.55,19.52 --size 960x600 --rotation 315 --tilt 65 \
  --cache-dir ./mauna-loa-cache --profile --snapshot mauna-loa.png
```

## Matched captures and hardware runs

Use separate caches with identical raw source files to compare a baseline and a candidate. Explicitly import the same coarse raster in both caches for a matched-input run. Test a newly installed package with an empty cache separately to exercise its default offline data.

```sh
baseline/chartplotter --offline --cache-dir before-cache --import-relief-world gebco-coarse.nc
candidate/chartplotter --offline --cache-dir after-cache --import-relief-world gebco-coarse.nc
python3 tools/benchmark_world_relief.py candidate/chartplotter ./terrain-comparison \
  --cache-dir after-cache --baseline baseline/chartplotter --baseline-cache-dir before-cache \
  --runs 5 --frames 120 --all-geographies --stress
```

Add `--expect-pi` when running directly on a Raspberry Pi 4 or 5 with a V3DV desktop session. The guard verifies the board, arm64 userspace and the Vulkan device. The JSON records available RAM, logical CPUs and frequency policies, the cache and output mounts, and terrain dataset sizes before and after the run. It also records the display mode and matching Vulkan driver details when `xrandr` and `vulkaninfo` are installed. Record the board's installed RAM and storage medium alongside the report. Keep validation captures separate from timing runs.

The per-process counters cover chartplotter startup, rendering, PNG output and teardown. Active CPU cores divides user plus system CPU time by process wall time. Peak RSS comes from the kernel. Managed Vulkan peak records allocations tracked by Chartplotter, including attachments and staging. Linux storage I/O is reported in bytes from the kernel's 512-byte accounting units. It includes chartplotter's output writes and may include writes still awaiting writeback. Record each run's page-cache conditions because this tool leaves the OS cache intact. Interactive stress counters include the scripted input and checkpoint waits. Run `tools/benchmark_preparation.py` on original source caches for preparation and cache reuse measurements.

For visual diagnosis, use `--stress --stress-frames --verify-hawaii` in X11 with `xdotool` and Pillow. The script records windows after active pan, zoom, rotation and tilt checkpoints and ten relief exit and re-entry cycles. It writes individual PNGs and a contact sheet. The Hawaii image check requires a visible island and varied water shading. Recording introduces extra waits and window reads, so use the replay without frame capture when profiling the interaction.
