# Terrain redesign benchmarks

These measurements span several implementations. Use the [terrain architecture](terrain-architecture.md) for current behavior and [integrated replay](#integrated-renderer-replay) for end-to-end measurements.

## Baseline at 2df48d8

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

The repeatable CPU prototype uses 33 × 33 knots, a fixed triangle diagonal and a 257 × 257 signed height crop. It compares full-density grids, square and radial distance bands, weighted and strict projected geometric error, and a highest-error-first selection capped at 65,536 triangles. The square and radial bands approximate the distance criteria used by clipmaps and CDLOD. The live sweep above measures the behavior of the candidate's GPU path.

The model projects the vertical displacement of a 65° orthographic view at 1,000 metres per pixel with 2× land and 12× underwater exaggeration. Weighted selection relaxes the two-pixel target away from its focal point. Strict selection uses two pixels throughout the crop. Error is relative to source samples and excludes geographic transformations, provider boundaries and edge stitching. Each patch's maximum covers its entire boundary. The RMS calculation counts each crop sample once, including the final row and column. The GEBCO 2026 medium raster dimensions are 5,400 × 2,700.

| Crop | Distance bands triangles | Distance bands peak error | Projected error triangles | Projected error peak | Budgeted triangles | Budgeted peak |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Alps | 88,064 | 13.42 px | 57,344 | 3.18 px | 57,344 | 3.18 px |
| Hawaii | 88,064 | 21.57 px | 131,072 | 0.00 px | 63,488 | 22.13 px |
| New York | 88,064 | 15.53 px | 57,344 | 5.19 px | 57,344 | 5.19 px |
| Open Pacific | 88,064 | 26.44 px | 131,072 | 0.00 px | 63,488 | 26.44 px |
| South Atlantic | 88,064 | 13.75 px | 118,784 | 3.09 px | 63,488 | 13.75 px |

The rough Pacific crop required full source sampling at this scale and exaggeration. The triangle cap trades some local accuracy for a bounded workload. The five-run median time to build the prototype interpolation error index ranged from 66 to 89 ms across the five crops above. Selection traverses the existing index. Precomputed error and bounded refinement are important when coverage includes both flat terrain and rough seabed.

Two windows from the same native 15 arc-second GEBCO 2026 open-Pacific subset test the same selection methods on water of similar depth, with and without a seamount. The table reports five-run median CPU selection times, excluding the 80–81 ms median index build. Maximum and RMS error are in model pixels. The seamount rises from approximately 5,200 metres below sea level to 1,860 metres below sea level.

| Native crop | Selection | Triangles | Maximum error | RMS error | CPU selection |
| --- | --- | ---: | ---: | ---: | ---: |
| Abyssal floor | Radial distance | 88,064 | 0.190 | 0.007 | 60.0 µs |
| Abyssal floor | Weighted projected error | 8,192 | 1.422 | 0.042 | 13.8 µs |
| Abyssal floor | Strict projected error | 8,192 | 1.422 | 0.042 | 6.4 µs |
| Seamount | Radial distance | 88,064 | 3.149 | 0.064 | 63.6 µs |
| Seamount | Weighted projected error | 20,480 | 3.295 | 0.132 | 31.1 µs |
| Seamount | Strict projected error | 51,200 | 1.544 | 0.079 | 36.4 µs |

The strict target cuts the sampled abyssal floor's triangle count by 91% and keeps the seamount's error below two pixels with 42% fewer triangles than radial distance bands. This CPU model measures geometry error on source observations. Actual frame time, shading and moving-view transitions require Vulkan replay.

A separate terminal-tile experiment used 617 complete deep-water tiles from the matched worldwide GEBCO cache. It compared projected child knots and shader gradient inputs with their parent-grid interpolants across five camera footprints. At the Pacific-basin camera, 13 level-nine pairs fell below 0.25 px of vertical screen displacement. None also met the conservative 0.004 gradient-difference cutoff. The other cameras had no position-only candidates. The production renderer keeps the terminal tiles and applies the exact projected comparison only when considering an intermediate admission animation.

At equal 33 × 33 vertex density, the expanded baseline layout takes 59,424 bytes per patch for 32-byte vertices and tile-local 32-bit indices. A 35 × 35 RGBA8 elevation and classification upload takes 4,900 bytes including the halo. The approximately 12.1× reduction describes per-patch payload only. Shared topology and draw parameters are separate. Draw cost also varies with clipping, projected detail, shading and Vulkan driver behavior.

```sh
gdal_translate -q -of XYZ -srcwin 2728 519 257 257 gebco-medium.nc alps.xyz
gdal_translate -q -of XYZ -srcwin 240 920 257 257 gebco-medium.nc hawaii.xyz
gdal_translate -q -of XYZ -srcwin 1462 610 257 257 gebco-medium.nc new-york.xyz
gdal_translate -q -of XYZ -srcwin 400 1525 257 257 gebco-medium.nc open-pacific.xyz
gdal_translate -q -of XYZ -srcwin 2062 1896 257 257 gebco-medium.nc south-atlantic.xyz
python3 tools/benchmark_terrain_lod.py alps.xyz hawaii.xyz new-york.xyz open-pacific.xyz south-atlantic.xyz
gdal_translate -q -of XYZ -srcwin 7691 20267 257 257 GEBCO_2026.nc pacific-abyssal.xyz
gdal_translate -q -of XYZ -srcwin 7627 19915 257 257 GEBCO_2026.nc pacific-seamount.xyz
python3 tools/benchmark_terrain_lod.py pacific-abyssal.xyz pacific-seamount.xyz
python3 -B tests/terrain_lod_benchmark_tests.py
```

### GPU work experiments

Scratch runs on llvmpipe measured the whole render pass at 640 × 400 using the final 24 timestamp samples of each launch. The shader and index variants used three fixed logical CPUs, two llvmpipe worker threads and five alternating runs per camera. Final camera output was byte-identical in the three variants. Hawaii submitted 67,072 triangles and New York submitted 42,496 throughout these measured frames.

| Experiment | Hawaii GPU p50, baseline → variant | New York GPU p50, baseline → variant |
| --- | ---: | ---: |
| Constant vertex grid size | 12.20 → 12.60 ms | 8.81 → 8.92 ms |
| Four-cell index strips | 12.11 → 11.95 ms | 9.58 → 9.15 ms |
| Early fragment tests with all materials visible | 12.75 → 12.59 ms | 9.52 → 9.36 ms |
| Diagnostic scissor at 4% of framebuffer area | 12.21 → 5.25 ms | 9.14 → 2.86 ms |

The diagnostic scissor used three repetitions and retained the draw and triangle counts while removing most fragment and raster work. It identifies a large pixel-dependent cost on this software device. The other variants produced small or inconsistent timing changes. Inside-render-pass timestamps can split the graphics job on V3DV, so keep whole-pass timestamps for hardware comparison and use dedicated counter runs for stage attribution. [Khronos timestamp guidance](https://docs.vulkan.org/samples/latest/samples/api/timestamp_queries/README.html) · [Mesa V3DV timestamp implementation](https://chromium.googlesource.com/external/gitlab.freedesktop.org/mesa/mesa/+/69880047d830fb66c848f7ee3a4cf4b9b9ea8e65/src/broadcom/vulkan/v3dv_cmd_buffer.c)

### Production terrain draw reductions

The renderer skips recording a patch when its wrapped, rotated bounds and the full shader height limit put it outside the clip rectangle. It keeps the patch resident and participating in neighbor morphing and overlay sampling. Vulkan fixtures confirm that panning can reveal the clipped tile without a second upload and that a tall patch can enter the tilted viewport from outside its flat footprint.

Five alternating llvmpipe runs isolate clipping against `1bc5833` with two rendering threads pinned to a three-CPU set, 640 × 400 output and 48 settled frames per launch. GPU percentiles use the final 24 whole-pass timestamps. Four separate synchronization-validation snapshot pairs matched byte for byte. The rotated cases use 45° rotation and 78° tilt. Unrotated Hawaii uses 65° tilt.

| View | Terrain draws | Terrain triangles | CPU p95 | GPU p50 | GPU p95 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Rotated Hawaii | 53 → 25 | 96,256 → 45,056 | 25.27 → 18.50 ms | 16.48 → 13.93 ms | 18.82 → 16.38 ms |
| Rotated New York | 12 → 10 | 16,896 → 12,800 | 9.16 → 7.77 ms | 3.96 → 4.03 ms | 5.95 → 4.65 ms |
| Rotated antimeridian | 52 → 38 | 81,920 → 60,928 | 44.25 → 32.12 ms | 22.17 → 23.79 ms | 28.46 → 31.79 ms |
| Unrotated Hawaii | 38 → 38 | 67,072 → 67,072 | 16.61 → 20.13 ms | 11.48 → 11.17 ms | 14.89 → 13.89 ms |

The antimeridian submitted less geometry and had higher GPU p95 in this replay. The unrotated control shows the variability of frame time on the software device. Use the same warmed source inputs with both builds and run the snapshot comparison separately from timing.

```sh
LP_NUM_THREADS=2 taskset -c 0-2 python3 tools/benchmark_world_relief.py \
  build/chartplotter /tmp/terrain-clip --cache-dir /path/to/warm-current-cache \
  --reference /path/to/1bc5833/chartplotter --reference-cache-dir /path/to/warm-reference-cache \
  --view hawaii --view new-york-regional --view antimeridian \
  --size 640x400 --rotation 45 --tilt 78 --frames 48 --runs 5 --timing-only
```

Fully parent-morphed patches also use a shared index range that emits one quarter of the original triangles. The removed triangles already collapse to zero area in the shader. Five real settled comparisons for this change matched byte for byte. A three-tour 960 × 540 Hawaii navigation replay with 32 MiB managed budgets skipped 216,576 degenerate triangles across 50 frames, about 4.9% of the triangles that would have been submitted over the whole replay. The timing sample does not establish a frame-time improvement for this index change alone.

Once the startup hierarchy is displayed, visible requests take priority over guard-band requests when they compete for the same capped upload batch. The regression observes fine detail contributing one rendered frame earlier in an overfilled batch. Five alternating 1,280 × 720 Hawaii six-tour runs with 32 MiB CPU and GPU budgets gave median GPU frame p95 of 31.82 → 30.17 ms. The p95 from CPU residency to upload was 704 → 589 ms, while residency to full admission was 1,443 → 1,582 ms. These spans include periods when the camera is elsewhere. The replay did not establish an overall admission improvement.

The combined renderer changes also ran against `1bc5833` in five alternating cold/warm runs using the same regional rasters, 640 × 400 resolution, 65° tilt, 30 settled frames and four llvmpipe threads. The OS page cache stayed warm and validation ran separately. Values are medians in milliseconds.

| View and derived cache | Coarse | First regional contribution | Admitted detail | Settled | CPU frame p95 | GPU frame p95 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Hawaii cold | 76 → 81 | 133 → 143 | 172 → 185 | 286 → 288 | 10.56 → 10.29 | 10.24 → 9.95 |
| Hawaii warm | 103 → 68 | 158 → 115 | 192 → 160 | 202 → 168 | 12.98 → 15.09 | 12.55 → 12.65 |
| New York cold | 87 → 84 | 141 → 148 | 182 → 185 | 309 → 322 | 8.17 → 9.76 | 7.86 → 9.09 |
| New York warm | 71 → 80 | 116 → 132 | 160 → 175 | 176 → 182 | 13.81 → 13.51 | 13.38 → 13.19 |

The startup results varied by view. Both warm detail medians remained above 150 ms. Separate cold and warm captures with the combined renderer at 45° rotation and 78° tilt matched all eight reference PNGs byte for byte across Hawaii, New York, the antimeridian, and North America. Vulkan synchronization validation reported no errors. Physical V3DV measurements remain outstanding.

### Projected-error cut

The subsequent native GEBCO land and shelf evaluation covers 13 additional or matched views, a finer pixel-threshold sweep, and a numerical audit of 8-, 16- and 32-interval grids. [Projected land and shelf detail](terrain-surface-benchmarks.md)

The live selector compares complete same-source deep-water subtrees to
their actual normalized parent surfaces. It bounds the error of the
displaced geometry and the lighting gradient separately. In a first native
GEBCO 2026 sweep, 0.25, 0.5, 1 and 2 drawable-pixel thresholds omitted the
same number of tiles at seven matched cameras. The 0.25 px threshold is the
default. The larger thresholds retain the same classification, slope and
balance guards. [Selection policy](terrain-architecture.md#selection-and-rendering)

| Camera | Centre | Case zoom | Omitted tiles at all four thresholds |
| --- | --- | ---: | ---: |
| Pacific abyssal | −147.41875°, 5.01875° | 11 | 39 |
| Pacific abyssal | −147.41875°, 5.01875° | 9 | 2 |
| Pacific seamount | −147.6854166°, 6.4854166° | 11 | 5 |
| Pacific seamount | −147.6854166°, 6.4854166° | 9 | 0 |
| Open Pacific | −144.75°, −20.5° | 8 | 0 |
| Hawaii | −155.45°, 19.47° | 7 | 0 |
| Mariana Trench | 142.2°, 11.6° | 8 | 0 |

The follow-up comparison alternated zero and 0.25 px over five launches
per camera using the same release binary, warmed derived cache, two
preparation workers, and llvmpipe LLVM 19.1.7 with two rendering threads.
The drawable was 640 × 400 at 65° tilt and zero rotation. Each launch
ran 48 settled frames and the percentiles come from the final 24 timed
frames. The table reports the median of the five per-launch percentiles.
CPU is the renderer frame scope and GPU is the Vulkan render-pass
timestamp. Other repository workloads shared the executor.

| Camera | Draws | Triangles | CPU p50/p95/p99 (ms) | GPU p50/p95/p99 (ms) | Upper bound (px) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Pacific abyssal close | 24 → 1 | 49,152 → 2,048 | 16.69/30.80/40.39 → 4.06/13.04/15.85 | 16.43/30.45/37.36 → 3.67/9.73/13.74 | 0.001 |
| Pacific abyssal regional | 48 → 48 | 78,336 → 75,264 | 18.22/25.29/27.23 → 17.05/28.50/33.84 | 17.05/24.47/26.45 → 16.83/28.13/32.71 | 0.012 |
| Pacific seamount regional | 42 → 42 | 81,408 → 81,408 | 19.30/30.16/38.61 → 23.51/37.39/51.76 | 19.00/29.92/36.64 → 22.80/35.40/40.95 | — |
| Hawaii | 38 → 38 | 60,928 → 60,928 | 31.41/60.04/87.50 → 34.08/58.80/90.50 | 30.68/55.12/86.18 → 32.24/44.79/87.72 | — |

Close Pacific abyssal CPU p95 ranged from 24.34 to 33.49 ms with the
distance cut and 8.04 to 20.46 ms with the error cut. GPU p95 ranged from
22.99 to 32.89 ms and 7.82 to 16.34 ms, respectively. Regional abyssal
CPU p95 ranged from 22.94 to 28.15 ms and 22.01 to 38.19 ms. Regional
GPU p95 ranged from 22.34 to 26.20 ms and 21.78 to 36.19 ms. The median
selection scope took 14–18 µs in the settled views with the error cut.
The four matched screenshots were byte-identical. At the close abyssal
camera the existing depth compressor already produces solid color.
Geometry decreased 24× in that case. The textured abyssal view decreased
by 3.9%, with timing ranges that overlap. [Matched Vulkan frames](terrain-projected-error-comparison.jpg)

A synchronization-validation replay recorded 142 consecutive reference
frames and 133 consecutive candidate frames at the close abyssal camera.
Each did a 208-pixel out-and-back pan followed by zoom, rotation, tilt and
relief mode changes. No validation errors were reported. All 52 aligned
pan steps per build had a zero RGB delta across the compared region.
The recordings use swapchain readback and are separate from timing runs.
[Candidate consecutive frames at 20 FPS](terrain-projected-error-navigation.webm)

Regional source controls used cached ETOPO surveys and ran matching
Hawaii and New York Vulkan snapshots with synchronization validation.
Both control pairs were byte-identical and both presented regional
contribution. A separate 192-pixel out-and-back pan measured the added
selection scope. In Hawaii, 108 samples measured 12 µs p50 and 77 µs p95.
In New York, 112 samples measured 12 µs p50 and 78 µs p95. The pan sessions
measured 66 and 59 tile pairs on workers. Five and six unavailable-parent
cases completed their pair checks on the canvas thread, all below the
trace's 1 µs resolution. Neither control dropped terrain tiles.

To reproduce the exact close abyssal camera, install the native worldwide
grid and use a warmed cache. Set the error threshold to zero for the
distance and source-spacing reference. Record a trace for each launch
and use the frame IDs to join `renderer_frame`, `terrain_gpu_render_us`,
`terrain_draw_calls`, and `terrain_submitted_triangles` in the last
24 rendered frames.

```sh
for threshold in 0 0.25 0.5 1 2; do
  CHART_API_TERRAIN_PROJECTED_ERROR_PIXELS="$threshold" \
  CHART_API_TERRAIN_TRACE="abyssal-$threshold.json" LP_NUM_THREADS=2 \
  chartplotter --offline --basemap-only --cache-dir "$cache" \
    --view=-147.5410326087,4.9426119600,-147.2964673913,5.0948791558 \
    --size 640x400 --tilt 65 --rotation 0 --prefetch-nm 0 \
    --prepare-jobs 2 --profile --frames 48
done
```

#### Persisted certificates at the close Pacific camera

Headless preparation at the camera above published 43 certificates for 48
normalized tiles. A matched software Vulkan test used two preparation
workers, two Lavapipe workers, four pinned logical CPUs, and five
alternating launches per configuration. The reviewed terrain code and
renderer came from `1657525`, whose terrain code matches `290ace73`. The
focused candidate changed the terrain data and selection path only. For
the empty-heightfield runs, each disposable copy retained the certificate
table and dropped derived heightfields before launch. The runs reused
the same native GEBCO file without dropping its filesystem page cache.

| Metric | Reviewed empty | Certificates empty | Reviewed warm | Certificates warm |
| --- | ---: | ---: | ---: | ---: |
| Tile worker jobs and normalized cache lookups | 48 | 41 | 48 | 41 |
| Elevation normalizations | 48 | 41 | 0 | 0 |
| Native positional window bytes | 600,698 | 592,394 | 0 | 0 |
| GPU upload records | 40 | 33 | 40 | 33 |
| Settled draws / triangles | 1 / 2,048 | 1 / 2,048 | 1 / 2,048 | 1 / 2,048 |
| CPU frame p50 / p95 / p99 (ms) | 2.14 / 2.38 / 3.38 | 2.68 / 3.16 / 4.93 | 2.29 / 2.94 / 4.32 | 1.94 / 2.35 / 3.09 |
| GPU pass p50 / p95 / p99 (ms) | 1.86 / 1.98 / 2.09 | 2.31 / 2.75 / 4.03 | 2.11 / 2.75 / 2.81 | 1.78 / 2.19 / 2.67 |

The seven skipped requests were all level 12. Cache and native byte
counts were stable over five repetitions. An isolation run using the
candidate binary with the certificate table dropped also made 48
requests. Native bytes are requested windows, including filesystem cache
hits. Retaining metadata avoids reads in those windows. The test did
not measure physical disk traffic.

The CPU p95 ranges in the empty runs overlapped at 2.20–2.74 ms for the
reviewed build and 2.15–4.90 ms for certificates. GPU p95 ranged from
1.94–2.38 ms and 1.87–4.64 ms, respectively. The certificate lookup
took 0.41–0.65 ms in a background worker. Settled selection p95
increased from 5 to 14 µs with an empty heightfield cache and held
at 7 µs warm. The empty-heightfield render pass was slower in the median
run even with identical settled geometry. These runs establish reduced
pipeline work, with frame timing varying across launches.

A separate consecutive swapchain readback recorded 31 control frames
and 49 candidate frames, including startup. The final 640 × 400 RGBA
frames were byte-identical. The candidate readback still submitted 41
tile jobs compared with 48 in the control.

To prepare a seed cache, run the same camera command with `--prepare-relief`
and omit `--basemap-only` and `--frames`. Clone only its normalized
SQLite database with SQLite backup, and symlink the installed raw grids
into each disposable cache. To isolate certificate effects, run the
same binary with `terrain_certificates_v1` present and absent. Delete
`terrain_activity` and `terrain_tiles` rows in the disposable caches
for the empty-heightfield comparison. Count `tile_worker`,
`normalized_cache_lookup`, `world_elevation_normalization`, and
`gpu_upload_record` records. Sum the values on
`world_native_positional_read` to reproduce the native window byte count.

#### Close seabed height compression

An isolated Vulkan comparison used the same native GEBCO cameras with the
error cut disabled. The candidate replaced the exponential seabed tail
with a rational tail of the same height ceiling and derivative at the
linear-range boundary. If `H` is the positive magnitude of stretched
seabed height and `L` is the linear-range limit, the scratch variant used
`L * (2 - L/H)` for `H > L`. CPU displacement and the vertex shader used the
same function.

Both close abyssal and close seamount images went from one RGB color to
four. No channel changed by more than 1/255 and the alternative did not
recover visible close terrain detail. It shifted already visible relief
in the regional abyssal and seamount scenes, changing 0.95% and 2.93% of
pixels by more than eight levels. The shape of the regional seamount
remained visible in both images. All five matched cases passed Vulkan
synchronization validation. The production compression curve is retained.
[Matched native Vulkan captures](terrain-seabed-compression-comparison.jpg)

### Exact shader variants

Three exact shader experiments kept the existing terrain draws and used the
`46cec23` Release renderer. One sampled only the parent when a vertex was fully
morphed. One reused the wrapped distance in the morph normal calculation. The
third stored elevations and classes in `R16G16_SINT` texels with a terrain-only
nearest sampler. The signed texture kept four bytes per texel and removed 35
static `Round` instructions from optimized SPIR-V. It passed the Vulkan render
fixtures with synchronization validation and gave byte-identical images in
Hawaii, New York, the antimeridian, and three Pacific views, including two using
native GEBCO observations.

The signed format had mixed timing at 640 × 400 and slower median and p95 GPU
frames in both 1280 × 720 views. The renderer retains RGBA8. All times below
are milliseconds. Each entry is the median percentile over six paired launches
at 640 × 400 or four at 1280 × 720. The Vulkan measurement covers the chart
render pass. The CPU measurement covers the full renderer frame.

| Resolution | Camera | Terrain draws / triangles | GPU p50 / p95 / p99, RGBA8 → signed | CPU p95, RGBA8 → signed |
| --- | --- | ---: | ---: | ---: |
| 640 × 400 | Hawaii | 38 / 67,072 | 12.61 / 15.82 / 19.89 → 11.91 / 18.00 / 32.97 | 16.69 → 18.68 |
| 640 × 400 | New York | 29 / 42,496 | 9.79 / 17.96 / 23.05 → 9.58 / 12.80 / 16.93 | 18.97 → 13.76 |
| 640 × 400 | Native Pacific | 35 / 60,928 | 9.73 / 11.97 / 12.04 → 8.79 / 11.29 / 11.94 | 12.49 → 11.70 |
| 1280 × 720 | Hawaii | 72 / 127,488 | 34.55 / 40.79 / 80.40 → 35.45 / 42.17 / 46.98 | 41.33 → 42.96 |
| 1280 × 720 | Native Pacific | 45 / 87,552 | 23.43 / 28.82 / 31.78 → 24.92 / 33.43 / 40.54 | 29.97 → 33.88 |

The 1280 × 720 Pacific GPU p95 ranged from 25.30 to 42.63 ms with RGBA8
and from 29.55 to 41.34 ms with signed texels. The two shader-only variants
also produced byte-identical 640 × 400 captures in Hawaii, New York, the
antimeridian, and the Pacific. Both raised Hawaii and open-Pacific GPU p50.
In Hawaii, GPU p50 was 15.29 ms with the control, 19.84 ms with parent-only
sampling, and 16.95 ms with shared distance calculations. These experiments
used software Vulkan on a shared executor. Physical Raspberry Pi timing
remains unverified.

Use the same warmed GEBCO and ETOPO cache for both builds. Alternate launch
order, capture only in visual comparisons, and time the last 64 of 82 settled
frames at 640 × 400 or the last 40 of 55 at 1280 × 720. The signed-format runs
used llvmpipe with two workers, two preparation workers, and four fixed
logical CPUs. The 640 × 400 native Pacific replay used
`--view=-147.95208,4.48541,-146.88541,5.55208 --rotation 26`. The Hawaiian
and New York replays used rotation zero with the bounds below. All cases
used `--offline --basemap-only --tilt 65 --prefetch-nm 0 --prepare-jobs 2
--profile`.

| Camera | Bounds |
| --- | --- |
| Hawaii | `-157.4065217391,18.3130678873,-153.4934782609,20.6187320927` |
| New York | `-74.2484714674,40.4643931548,-73.7593410326,40.6965747047` |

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

### Matched cold and warm replay

Use the same compiler, optimization flags and Vulkan device for the pre-PR main
`2df48d8`, the earlier CDLOD revision `7bf67b5`, the reviewed revision
`18540c6`, and the candidate. Build each tree independently. Import the same
GEBCO data once into a source seed. For the regional replay, seed the same
four ETOPO subsets per view and the native GEBCO crop near New York. A cold
run starts with the original elevation and chart inputs. Its warm run reopens
the same trial cache immediately. The operating system page cache remains
active throughout the run. Use `--timing-only` to measure presentation
without snapshot writing.

```sh
candidate/chartplotter --offline --cache-dir ./terrain-inputs \
  --import-relief-world gebco-coarse.nc
candidate/chartplotter --offline --cache-dir ./terrain-inputs \
  --relief-resolution medium --import-relief-world gebco-medium.nc

PYTHONPATH=tools python3 - <<'PYTHON'
from pathlib import Path
from render_world_relief import CASES, fetch_tile
for case in CASES:
    for column, row in case.sample_tiles():
        fetch_tile(case, column, row, Path("terrain-inputs"))
PYTHON
candidate/chartplotter --cache-dir ./terrain-inputs --relief-providers gebco \
  --download-relief-bbox=-74.15,40.53,-73.86,40.63

python3 tools/benchmark_world_relief.py candidate/chartplotter ./regional-replay \
  --baseline pre-pr-main/chartplotter --reviewed earlier-cdlod/chartplotter \
  --reference reviewed-cdlod/chartplotter --timing-only \
  --paired-source-dir ./terrain-inputs --runs 5 --frames 20 \
  --view new-york-regional --view hawaii --view open-pacific --view antimeridian --require-detail

python3 tools/benchmark_world_relief.py candidate/chartplotter ./wide-replay \
  --baseline pre-pr-main/chartplotter --reviewed earlier-cdlod/chartplotter \
  --reference reviewed-cdlod/chartplotter \
  --paired-source-dir ./terrain-inputs --runs 1 --frames 20 \
  --all-geographies --contact-sheet

python3 tools/benchmark_preparation.py reviewed-cdlod/chartplotter candidate/chartplotter \
  --cache-dir ./terrain-inputs --mode relief --jobs 1 --jobs 2 --jobs 4 --jobs 8 \
  --runs 5 --stage-profile
```

Use `--size 1280x720`, `--size 1920x1080`, `--size 2560x1440`, or
`--size 3840x2160` to measure a specific drawable. Use an X11 display that
can contain that drawable. Use `--rotation` and `--tilt` to vary the
projection. Include `--view boston-harbor --cell US5BOSCD` with the original
chart ZIP and signed portrayal resources in the seed for a charted replay.
Use `--stress --stress-frames` on a separate validation run to capture the
low-budget pan, zoom, rotation, tilt, relief re-entry and shutdown sequence.
The Vulkan validation and sanitizer workflows use software Vulkan separately
from timing runs.

The reports identify binaries by SHA-256 and record exact camera bounds,
drawable size, Vulkan device, source filenames and cache state for each
run. A missing counter appears as an em dash. The managed Vulkan estimates
exclude driver allocations. Linux kernel I/O counters measure storage-layer
traffic, including PNG writes. They do not measure bytes fetched from page
cache. The preparation script compares elevation and provenance payloads
across warm runs so SQLite activity updates can occur without triggering a
false terrain rebuild finding.

With a large native grid already installed, add `--link-world-inputs`.
Trials then share the offline worldwide source files through symbolic links
and build separate derived caches.

### Normalized SQLite cache microbenchmark

The standalone cache benchmark writes and reopens 3,000 normalized tile rows.
It uses the same deterministic high-entropy samples on each revision to
isolate encoding and the SQLite transaction path. The results are medians
from seven interleaved repetitions on Debian Trixie amd64 under shared host
load. Each run used a new database and then reopened it with a warm OS page
cache. Read timing covers the tile lookups. Write timing includes opening and
closing the store.

| Cache revision and write mode | Write | Warm read | Final database |
|---|---:|---:|---:|
| Reviewed `7bf67b5`, single tile | 114.5 ms | 82.6 ms | 12,406,784 bytes |
| Current, single tile | 155.8 ms | 65.9 ms | 12,484,608 bytes |
| Current, 16-tile transactions | 107.7 ms | 75.6 ms | 12,484,608 bytes |

Batching reduced publication time by 31% compared with current single-row
writes. The revised store added 0.63% to the database size in this fixture.
These timings isolate the store. Raster normalization, display latency and
Raspberry Pi storage throughput need the preparation and replay benchmarks.

```sh
old=$(mktemp -d)
runs=$(mktemp -d)
git archive 7bf67b5 src | tar -xf - -C "$old"
c++ -std=c++20 -O3 -DNDEBUG -I"$old/src" tools/benchmark_normalized_terrain.cpp \
  "$old/src/terrain/terrain_store.cpp" "$old/src/util/zstd_codec.cpp" \
  -lsqlite3 -lzstd -o "$runs/old"
c++ -std=c++20 -O3 -DNDEBUG -DCHART_API_BENCHMARK_BATCH -Isrc tools/benchmark_normalized_terrain.cpp \
  src/terrain/{terrain_store,terrain_trace}.cpp src/util/zstd_codec.cpp -lsqlite3 -lzstd -o "$runs/current"
for run in 1 2 3 4 5 6 7; do
  "$runs/old" "$runs/old-$run.sqlite" 3000
  "$runs/current" "$runs/single-$run.sqlite" 3000
  "$runs/current" "$runs/batch-$run.sqlite" 3000 batch
done
```

To capture an installed worldwide source arriving during an active frame
sequence, start both caches with the same coarse grid and pass a local medium
GEBCO grid to the transition tool. The replay uses its own source cache for
the installation. It sends each frame checkpoint through the running Vulkan
viewer and retains distinct intermediate PNGs in `source-refresh/` alongside
the elapsed times and changed-pixel fractions.

```sh
python3 tools/benchmark_terrain_transitions.py reviewed-cdlod/chartplotter candidate/chartplotter ./source-refresh \
  --baseline-cache-dir ./reviewed-coarse-cache --candidate-cache-dir ./candidate-coarse-cache \
  --view hawaii --steps 12 --install-world-grid gebco-medium.nc
```

### Live worldwide source installation

![Real Vulkan frames recorded during a live installation of medium GEBCO near Hawaii](terrain-live-gebco-install.jpg)

The installed source was the worldwide 5,400 × 2,700 GEBCO grid. The viewer
started with the 1,350 × 675 raster at the same 65° Hawaii camera. It kept
drawing while a separate process published the medium grid. The core build
(binary SHA-256 beginning `16bdaa85`) recorded four changed frames after
installation. The largest sampled step changed 9.92% of compared pixels by
more than eight RGB levels. The reviewed `7bf67b5` build showed no change in
the same trial. An earlier integrated build showed a four-pixel gap at a
mixed-level boundary in two captured frames. No background-colored pixels
appeared in the core build's captured Hawaii sequence. The times are relative
to launching the installer. The sequence passed Vulkan synchronization
validation on Debian Trixie amd64 with Lavapipe. [GEBCO 2026 attribution](../assets/GEBCO-NOTICE.md)

### Headless worker scaling

Three offline cold/warm pairs per worker count used one native GEBCO crop
and 16 ETOPO inputs in Hawaii, the open Pacific, the antimeridian and New York.
The reviewed build was `7bf67b5`. The candidate was the initial integrated
build with parallel regional preparation. The table reports median process
wall time and maximum observed preparation workers in the three cold runs.

| Requested workers | Reviewed cold / warm (s) | Candidate cold / warm (s) | Reviewed peak | Candidate peak |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 0.402 / 0.159 | 0.416 / 0.204 | 1 | 1 |
| 2 | 0.429 / 0.147 | 0.419 / 0.170 | 2 | 2 |
| 4 | 0.347 / 0.173 | 0.407 / 0.294 | 2 | 4 |
| 8 | 0.427 / 0.141 | 0.414 / 0.131 | 1 | 8 |

The candidate built all 17 regional tiles on every cold run and reused all
17 on warm runs. The 8-worker candidate ran the regional preparation stage
in a median 248 ms cold and 39 ms warm. The small workload showed no
consistent throughput scaling on this shared executor. The derived SQLite
file was 151,552 bytes for the candidate and 143,360 bytes for the reviewed
build. Access metadata caused SQLite writes during warm runs while the
terrain payload fingerprint stayed unchanged.

### Larger regional preparation workload

The fixture generator takes a worldwide GEBCO 2026 NetCDF and extracts
padded, grid-aligned windows without resampling or editing source samples.
It distributes 100, 1,000 or 10,000 distinct level-seven targets across
abyssal plains, ridges and trenches, coasts, islands, mountains and the
antimeridian. Run it with the system Python that provides the GDAL bindings
(the Debian package is `python3-gdal`). A single-resolution GEBCO source
isolates regional raster and normalized-cache work. Use the matched regional
seed above for overlapping provider and mixed-resolution comparisons.

```sh
/usr/bin/python3 tools/seed_benchmark_regional_relief.py gebco-medium.nc ./regional-1000 --tiles 1000
python3 tools/benchmark_preparation.py reviewed/chartplotter candidate/chartplotter \
  --cache-dir ./regional-1000 --mode relief --jobs 1 --jobs 2 --jobs 4 --jobs 8 \
  --runs 5 --stage-profile
```

Five alternating cold/warm pairs on 100 targets measured the following
medians in seconds on the same Debian Trixie amd64 host. Cold preparation
improved at one, two and four workers and regressed slightly at eight.

| Workers | Reviewed `18540c6` cold / warm | Batched preparation cold / warm |
| ---: | ---: | ---: |
| 1 | 1.407 / 0.227 | 1.120 / 0.229 |
| 2 | 0.984 / 0.222 | 0.907 / 0.210 |
| 4 | 0.918 / 0.186 | 0.826 / 0.154 |
| 8 | 0.700 / 0.168 | 0.762 / 0.176 |

The 1,000-target run used 4-arc-minute GEBCO 2026 on Debian Trixie amd64
with an active OS page cache. Each entry is one cold/warm process pair on a
shared host. The candidate pass followed the comparison builds.

| Workers | 18540c6 cold/warm (s) | b61e2db cold/warm (s) | Batched preparation cold/warm (s) | Candidate cold tiles/s | Candidate cold active cores |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 15.15 / 1.35 | 16.71 / 1.20 | 12.85 / 0.93 | 77.85 | 1.05 |
| 2 | 11.67 / 0.80 | 12.14 / 1.75 | 9.04 / 1.12 | 110.64 | 1.71 |
| 4 | 11.55 / 1.08 | 9.14 / 1.18 | 7.34 / 1.03 | 136.30 | 2.52 |
| 8 | 10.47 / 0.92 | 8.74 / 0.67 | 8.02 / 1.55 | 124.67 | 2.91 |

Every cold pair built all 1,000 tiles. Warm preparation reused every tile
with a matching checksum for the normalized payloads. At eight workers,
peak RSS fell from 111.1 MiB to 106.2 MiB and device writes fell from
51.0 MB to 28.8 MB from `b61e2db` to the candidate. The candidate achieved
1.75× cold speedup from one to four workers and showed diminishing gains
above four on this seed. Its eight-worker warm run slowed down while using
4.7 MB of device reads. The corresponding comparison warm runs reported no
device reads.

The 10,000-target runs used eight workers. Each run built all regional
records once and reused them on the warm pass with identical elevation and
provenance payloads. Process I/O includes the SQLite database and WAL.
Filesystem page cache residency differed between runs.

| Build and cache | Wall (s) | Tiles/s | Mean active cores | Peak RSS (MiB) | Device read / write (MB) | Derived DB (MB) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `18540c6` cold | 115.54 | 86.55 | 2.43 | 171.5 | 3.13 / 538.96 | 77.04 |
| Batched preparation cold | 97.26 | 102.82 | 2.33 | 163.3 | 76.79 / 337.08 | 77.05 |
| `18540c6` warm | 14.28 | 700.25 | 1.14 | 137.9 | 41.05 / 2.06 | 77.09 |
| Batched preparation warm | 6.44 | 1,553.09 | 1.66 | 133.5 | 19.65 / 3.22 | 77.09 |

The candidate used 37% fewer cold device write bytes. The warm run was
2.22× faster and wrote 1.16 MB more to storage. These are single
cold/warm pairs on a shared host.

Two candidate processes also prepared the same 100 targets against one
initially empty normalized cache. Each finished within 0.94 s and confirmed
all targets. Two concurrent reopen processes reused every payload. SQLite
quick check passed after both pairs and the normalized payload checksum
matched before and after the warm pair. Concurrent cold processes can still
duplicate raster and normalization work.

A separate interruption test stopped the candidate process after 100 of
1,000 preparations had reported progress. SQLite quick check passed on
reopen. Restarting reused 112 previously committed tiles and built 888.
The next warm run reused all 1,000 records with identical payloads.

### Matched wide-area Vulkan views

![Matched world, basin and bathymetry views in the pre-PR renderer and two CDLOD builds](terrain-matched-wide-replay.jpg)

[Matched coastal, inland and regional Vulkan views](terrain-matched-regional-views.jpg)

The wide replay used an identical 640 × 400 camera at 65° tilt and 0° rotation
for each revision at each location. It used the same installed GEBCO coarse
and medium files. The comparison uses Vulkan snapshots of the elevation
surface. The full suite covered 38 cameras, including the antimeridian, the
Alps, Mauna Loa, Puerto Rico Trench, Norway, the Mediterranean, New England,
Chesapeake Bay, the Rhine, the Mississippi, eastern Australia, New Zealand and
Japan. The wide comparison uses the polished candidate with bounded polar
scale at overview distances. The world row still exposes the finite Mercator
surface at the map boundary. The initial integrated candidate also
completed 26 low-budget live viewport checkpoints with Vulkan synchronization validation enabled. The
replay traced a first, active, tilted terrain view, rapid pan and zoom,
rotation and ten relief exit/re-entry cycles. Timings from this validation
run include the screen capture and validation layers.

The opt-in provider suite used actual NOAA, ELWIS and USACE chart packages.
The ASan and UBSan run at branch-start `1e692af` completed 25 Vulkan captures
across five sites in standard, shaded, nautical 3D and exploration modes. The integrated scheduling tests passed five repetitions per suite
under TSan and five under ASan and UBSan. This executor blocked LeakSanitizer's
thread tracing, so leak checking remains a hosted-workflow result. Its Vulkan
device was Lavapipe. Pi framerates and SD-card versus SSD write behavior require
the physical-device replay.

The Norwegian Sea replay isolated a visible coverage gap to one background
pixel during development. The shared geographic lattice eliminated it. Cold
and warm Vulkan captures after the fix were byte-identical and reported zero
synchronization errors. The left panel is reviewed CDLOD and the right panel
includes the displacement, lighting, source and lattice updates. Both runs
used the same GEBCO 2026 medium grid.

![Matched Norwegian Sea views with the reviewed and corrected CDLOD renderers](terrain-norwegian-sea-projection.jpg)

```sh
chartplotter --offline --cache-dir CACHE --basemap-only \
  --relief-mode exploration --relief-providers gebco --view=-18,49,33,77 \
  --rotation 345 --tilt 65 --size 960x600 --profile --snapshot norwegian-sea.png
```

### Matched geographic validation after coordinated admission

Forty cameras were captured under Lavapipe with Vulkan synchronization
validation at 640 × 400, 65° tilt, zero rotation and matched GEBCO and
regional source files. The final build (binary SHA-256 prefix `5256e79e`)
reproduced all 40 PNGs byte for byte against both `18540c6` and the earlier
optimized capture. The cameras span ports and inland rivers,
mountains and trenches, both ocean basins, the antimeridian, polar latitudes
and the worldwide overview. The representative comparison also includes
pre-PR main and `7bf67b5`.

![Identical Vulkan cameras across four builds, from worldwide views to Hawaii and New York Harbor](terrain-four-way-vulkan.jpg)

```sh
python3 tools/benchmark_world_relief.py CANDIDATE ./wide-final \
  --baseline PRE_PR_MAIN --reviewed CDLOD_7BF67B5 --reference CDLOD_18540C6 \
  --paired-source-dir MATCHED_RAW_SOURCES --all-geographies --runs 1 \
  --frames 8 --size 640x400 --tilt 65 --rotation 0 --contact-sheet
```

### Terrain under a constrained Vulkan budget

At 1920 × 1080 with four-sample MSAA requested and a 40 MiB Vulkan budget,
`18540c6` allocated multisampled color, then lost the depth attachment and
failed to capture the Hawaii terrain. The renderer now releases multisampled
color and tries single-sample depth when the multisampled depth allocation
fails. The updated renderer captured Hawaii at 32 and 40 MiB with identical
Vulkan PNGs. Both runs recorded one rejected reservation, a 31.64 MiB peak
tracked Vulkan allocation, and zero Vulkan synchronization errors. The
steady-state image used single-sample rendering. The peak includes the initial
color allocation. The renderer test also exercises the fallback with a GPU
reservation held by another resource.

```sh
chartplotter --offline --basemap-only --cache-dir CACHE \
  --view=-157.4065217391,18.3130678873,-153.4934782609,20.6187320927 \
  --size 1920x1080 --tilt 65 --msaa 4 --gpu-memory-mib 32 \
  --managed-cpu-mib 32 --prepare-memory-mib 8 --prepare-jobs 2 \
  --prefetch-nm 0 --profile --frames 1 --snapshot hawaii-32mib.png
```

The 1280 × 720 interactive replay panned, zoomed, rotated, tilted, toggled
relief ten times, and made four round trips through three distant views.
Across the five equal CPU and Vulkan budgets, all 642 relief-active frames
included terrain draws and the traces dropped zero events. These runs used
one sample per pixel and recorded zero Vulkan synchronization errors.

| CPU and Vulkan cap (MiB each) | Relief frames | Managed CPU peak (MiB) | Managed Vulkan peak (MiB) | Process RSS peak (MiB) | Evictions |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 32 | 135 | 1.69 | 8.12 | 236.3 | 14 |
| 64 | 129 | 2.16 | 8.13 | 256.1 | 34 |
| 96 | 122 | 2.42 | 8.13 | 250.2 | 36 |
| 128 | 140 | 2.55 | 8.13 | 268.9 | 51 |
| 256 | 116 | 2.42 | 8.13 | 241.3 | 27 |

An extended 32 MiB pass made 100 tours in 43 seconds and drew terrain in all
1,847 relief-active frames. At the last 20 returns to the home view, managed
CPU memory held at 3.09 MiB and managed Vulkan memory stayed between 8.06 and
8.07 MiB. Process RSS ranged from 272.1 to 280.4 MiB over those same returns
and reached a 296.6 MiB overall peak. Managed residency stabilized during
the replay. The process RSS continued to rise at the home checkpoints, so
longer-term process memory stability remains open.

At 640 × 400 with a 32 MiB cap, a separate capture read all 157 consecutive
Vulkan frames through pans, zoom, rotation, tilt, relief exit and re-entry.
All 121 relief-active frames drew terrain. The video plays the captured
frames at 24 frames per second. [Consecutive navigation frames](terrain-navigation-vulkan.webm)

```sh
python3 tools/benchmark_world_relief.py CANDIDATE ./terrain-budget-replay \
  --cache-dir CACHE --view hawaii --size 1280x720 --runs 1 --frames 4 \
  --timing-only --stress --stress-tours 4 --stress-trace \
  --stress-budget 32 --stress-budget 64 --stress-budget 96 \
  --stress-budget 128 --stress-budget 256
```

### Regional presentation checkpoint

Five alternating matched runs used Lavapipe on Debian Trixie amd64 at
640 × 400, with two preparation workers and four software Vulkan threads.
The native GEBCO crop supplied New York. ETOPO supplied Hawaii. The candidate
was the integrated development build with 40 ms level admission and cached
ETOPO fallback, binary SHA-256 beginning `d0402ef3`. Reported detail time
comes from the application's first settled regional draw.

| View | Derived cache state | Pre-PR main first draft / detail | Reviewed CDLOD first draft / detail | Integrated CDLOD first draft / detail |
| --- | --- | ---: | ---: | ---: |
| Hawaii | Cold | 49 / 64 ms | 80 / 441 ms | 84 / 433 ms |
| Hawaii | Warm | 63 / 63 ms | 128 / 497 ms | 96 / 486 ms |
| New York | Cold | 68 / 125 ms | 94 / 580 ms | 87 / 471 ms |
| New York | Warm | 50 / 58 ms | 76 / 565 ms | 68 / 478 ms |

| Warm view and build | CPU frame p95 | GPU frame p95 | Peak RSS | Tracked Vulkan peak | Terrain uploads |
| --- | ---: | ---: | ---: | ---: | ---: |
| Hawaii, pre-PR main | 31.91 ms | 28.89 ms | 193.62 MiB | 4.80 MiB | 0.84 MiB |
| Hawaii, reviewed CDLOD | 20.28 ms | 15.59 ms | 164.80 MiB | 4.15 MiB | 0.13 MiB |
| Hawaii, integrated CDLOD | 21.32 ms | 19.02 ms | 177.46 MiB | 4.43 MiB | 0.33 MiB |
| New York, pre-PR main | 35.45 ms | 23.61 ms | 181.75 MiB | 4.69 MiB | 0.73 MiB |
| New York, reviewed CDLOD | 6.55 ms | 5.76 ms | 172.32 MiB | 4.10 MiB | 0.09 MiB |
| New York, integrated CDLOD | 9.75 ms | 9.13 ms | 183.28 MiB | 4.30 MiB | 0.24 MiB |

Both candidate warm coarse cases were under 100 ms. Warm New York detail was
about 1.18× faster than reviewed CDLOD. The checkpoint missed the 100–150 ms
warm detail and 5× improvement targets. The executor had concurrent work,
and its software Vulkan timing describes this run. Single validation captures
at 720p, 1080p, 1440p and 4K also presented the world overview without
synchronization errors.

A later three-pair core build (binary SHA-256 beginning `16bdaa85`) also
presented regional detail on every launch. With 12 settled frames and the
same source inputs, the candidate Hawaii coarse/detail medians were
71/374 ms cold and 58/374 ms warm. The corresponding reviewed medians were
62/443 ms and 72/430 ms. New York measured 73/463 ms cold and 118/497 ms warm
in the candidate, compared with 101/585 ms and 71/546 ms in the reviewed
build. The two timing sets ran separately while other validation work shared
the executor.

### Polished candidate presentation

The polished binary (SHA-256 beginning `239e3a85`) distinguishes the first
regional contribution, the first fully admitted regional tile, and the first
frame after terrain transitions settle. Three matched runs per cold/warm state
used the same cameras and inputs as the earlier checkpoint, with 12 settled
frames per run.

| View and cache state | Candidate coarse | Candidate regional contribution | First fully admitted detail, main / reviewed / candidate | Candidate settled |
| --- | ---: | ---: | ---: | ---: |
| Hawaii cold | 74 ms | 207 ms | 80 / 424 / 379 ms | 500 ms |
| Hawaii warm | 56 ms | 186 ms | 60 / 410 / 356 ms | 452 ms |
| New York cold | 72 ms | 325 ms | 89 / 533 / 450 ms | 595 ms |
| New York warm | 72 ms | 365 ms | 60 / 547 / 505 ms | 653 ms |

In this run, the candidate met the 100 ms warm coarse target. The earliest
regional contribution missed the 100–150 ms warm detail target even in the
Hawaii case. The polished wide-world, continental and basin captures
completed with Vulkan synchronization validation enabled.

### Worldwide heightfield source costs

The source benchmark times root and level-five tile retrieval in
`WorldTerrainSource`. The timings are medians of 12 alternating repetitions
on Debian Trixie amd64 with GDAL 3.10.3. Cold runs start with no derived cache and use the operating system's
normal page cache. Warm runs reuse the derived cache in a fresh process.
Both revisions use the same GEBCO 2026 raster files.

| Input and derived cache | Reviewed root / detail | Multiresolution root / detail |
| --- | ---: | ---: |
| Packaged coarse, cold | 31.10 / 0.23 ms | 38.99 / 0.29 ms |
| Packaged coarse, warm | 3.68 / 0.046 ms | 1.12 / 0.036 ms |
| Packaged coarse and installed medium, cold | 31.98 / 1.82 ms | 44.95 / 1.70 ms |
| Packaged coarse and installed medium, warm | 0.77 / 0.036 ms | 0.92 / 0.027 ms |

Cold root generation includes source discovery and area filtering. Warm
source headers and normalized tiles load before any GDAL drivers register.
The pre-PR renderer predates this normalized tile API. The wide-area replay
measures that renderer.

A separate workload requests 128 different level-five tiles after loading
the root. Values are median tiles per second over five alternating
repetitions with the installed medium grid on the same executor.

| Workers | Reviewed cold / warm | Multiresolution cold / warm |
| ---: | ---: | ---: |
| 1 | 1,585 / 35,150 | 1,323 / 22,784 |
| 2 | 1,605 / 22,823 | 1,904 / 36,701 |
| 4 | 1,256 / 13,864 | 1,966 / 20,997 |
| 8 | 1,143 / 13,436 | 1,689 / 15,641 |

One worker pays the added cost of area filtering. The four-worker run
completed cold normalization about 1.5× as fast as one worker. The per-source
NetCDF handle shares decoded GDAL blocks and serializes its raster reads.
Filtering and cache preparation can proceed on the other workers. Workload
and executor variation influence the warm figures, which time a few
milliseconds of cache reads.

Build the harness from each checkout. Set `bench_source` to the absolute
path of `tools/benchmark_world_source.cpp` from this branch when compiling
against the reviewed checkout at `7bf67b5`.

```sh
g++ -std=c++20 -O3 -DNDEBUG -Isrc \
    "-DCHART_API_BUILD_TERRAIN_GRID_PATH=\"$PWD/assets/gebco-2026-coarse.nc\"" \
    '-DCHART_API_PROJ_DATA_DIR="/usr/share/proj"' \
    $(pkg-config --cflags gdal libzstd sqlite3 libcrypto) \
    "$bench_source" src/terrain/{terrain_source,world_elevation_raster,terrain_store,terrain_trace}.cpp \
    src/scheduler/scheduler.cpp src/util/{gdal_registration,zstd_codec,cache_file}.cpp \
    $(pkg-config --libs gdal libzstd sqlite3 libcrypto) -pthread -o benchmark-world-source
```

Use a fresh cache per branch and repetition. In the medium case, set
`medium_grid` to the same existing GEBCO 2026 stride-16 file before either
run. The application places it in `world-relief-v1/medium.grid` after
`chartplotter --download-relief-world --relief-resolution medium`.

```sh
cache=$(mktemp -d)
mkdir -p "$cache/world-relief-v1"
ln -s "$medium_grid" "$cache/world-relief-v1/medium.grid"
./benchmark-world-source "$cache"
./benchmark-world-source "$cache"
```

For the throughput workload, run both benchmark invocations with the same
trailing worker count of `1`, `2`, `4` or `8`.

## Terrain presentation tracing

Set `CHART_API_TERRAIN_TRACE` to a fresh output path to record an interactive or
headless process. The executable writes Chrome Trace Event JSON on exit.
Spans carry canonical tile IDs where available and event loop frame numbers
on the canvas and Vulkan thread. The recorder bounds its memory by recording
the first 262,144 events and counting subsequent drops. Use a short session
when measuring a particular transition. The disabled path does not read
clocks, allocate a trace buffer, or write a file.

```sh
CHART_API_TERRAIN_TRACE="$PWD/new-york-warm.json" chartplotter --offline --basemap-only \
  --cache-dir "$warm_cache" --view=-74.2484714674,40.4643931548,-73.7593410326,40.6965747047 \
  --size 640x400 --tilt 65 --rotation 0 --prefetch-nm 0 --prepare-jobs 2 --profile --frames 30
python3 tools/analyze_terrain_trace.py new-york-warm.json
```

The milestone predicates are the same ones used by `--profile`. The upload
completion span ends when the render thread observes a completed submission
fence and includes waiting for that observation. The analyzer reports
presented frames before and after the first settled frame separately.
Use an unchanged camera for steady-state measurements. For an interactive
trace, `--frame-range FIRST LAST` selects the presented frames within a
known motion interval. Each stage distribution sums its spans within
each frame and reports how many frames contain that stage. Stage sums
can overlap across workers or include nested spans. GPU render time comes
from Vulkan timestamps and is attributed to the frame that submitted the
work. Use the trace timeline to identify the critical path.

In an instrumented New York replay before the admission change, the renderer
had submitted the warm level-three through level-eight textures 208–262 ms
after entering relief. Those visible admission morphs started at 300, 341,
384, 429, 487 and 529 ms. The first fully admitted regional frame was at
631 ms. The 51 tile jobs took 73 ms in aggregate. SQLite lookup and decode
took 9.1 ms in aggregate, and texture and staging allocation took 1.6 ms.
Other builds were active during this trace. Use isolated untraced repetitions
for comparisons of absolute presentation latency.

### Baseline at `46cec23` and `5b491af`

The commits were compared before changing the runtime. `5b491af` changed only
the compressed planar stencil experiment and its documentation, so it uses
the same measured runtime as `46cec23` in this comparison. All rendering runs
used Debian Trixie amd64, GCC 14.2 Release (`-O3 -DNDEBUG`), Mesa Lavapipe
(llvmpipe, LLVM 19.1.7), Xvfb, 640 × 400, 65° tilt, 0° rotation, no network
or prefetch, and two preparation workers. The cache seed used the same GEBCO
coarse grid, 16 NOAA ETOPO subsets and the native GEBCO crop near New York.
This is the uncharted regional camera. The five-repeat launch comparison
rotated build order and used 120 settled frames per run with the renderer's
default resource budgets. A cold derived cache started with the original
rasters. A warm launch reopened that trial cache immediately. The OS page
cache remained active. The executor was shared.

The process reported the following milestones from active relief entry, in
milliseconds. The detail columns give the median and the observed range.
Earlier builds expose fewer milestones and use their own historical detail
predicates.

| View | Commit | Cold coarse | Cold detail | Warm coarse | Warm contribution | Warm detail | Warm settled |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Hawaii | `2df48d8` | 44 | 58 (44–74) | 45 | — | 45 (43–64) | — |
| Hawaii | `7bf67b5` | 68 | 419 (413–496) | 70 | — | 445 (422–505) | — |
| Hawaii | `18540c6` | 71 | 372 (370–399) | 63 | 195 | 364 (358–388) | 465 |
| Hawaii | `46cec23` | 93 | 193 (179–228) | 87 | 166 | 203 (165–246) | 213 |
| New York | `2df48d8` | 64 | 122 (91–137) | 50 | — | 55 (44–123) | — |
| New York | `7bf67b5` | 86 | 592 (536–611) | 81 | — | 554 (549–638) | — |
| New York | `18540c6` | 75 | 455 (430–478) | 87 | 343 | 467 (453–562) | 593 |
| New York | `46cec23` | 100 | 201 (176–211) | 100 | 156 | 203 (185–259) | 217 |
| Open Pacific | `2df48d8` | 50 | 56 (43–75) | 53 | — | 53 (34–85) | — |
| Open Pacific | `7bf67b5` | 65 | 471 (449–500) | 63 | — | 459 (443–471) | — |
| Open Pacific | `18540c6` | 55 | 394 (391–478) | 63 | 235 | 409 (375–452) | 498 |
| Open Pacific | `46cec23` | 92 | 189 (170–223) | 74 | 157 | 209 (157–239) | 220 |
| Antimeridian | `2df48d8` | 46 | 69 (44–116) | 72 | — | 72 (59–128) | — |
| Antimeridian | `7bf67b5` | 81 | 505 (474–510) | 66 | — | 464 (457–523) | — |
| Antimeridian | `18540c6` | 71 | 439 (408–499) | 60 | 235 | 403 (387–462) | 499 |
| Antimeridian | `46cec23` | 81 | 181 (168–219) | 70 | 126 | 167 (158–207) | 178 |

For the 120-frame launches, median warm peak managed CPU terrain and chart
memory was 1.02 MiB in Hawaii and 0.93 MiB in New York on both `18540c6` and
`46cec23`. Managed Vulkan peaks were 3.47 and 3.33 MiB on `18540c6` and 3.50
and 3.37 MiB on `46cec23`. Corresponding process RSS peaks were 178.6 and
184.4 MiB on `18540c6` and 183.5 and 188.8 MiB on `46cec23`. RSS combines
the driver, application, mapped files and allocator overhead. Separate
driver allocation figures were unavailable.

#### Settled frame timing and workload

A separate diagnostic used four alternating cold/warm trials with four
logical CPUs and two Lavapipe rendering threads. It read the application's
existing Vulkan timestamp results and took the final 80 frames counted by
`--frames 80`. CPU time covers from waiting for the frame fence to the
completion of the Vulkan present call. The GPU timestamps bracket the
render pass. Each timing cell is the median of the per-run p50, p95 and
p99 values. The final column gives the range of per-run GPU p95 values.
Draw and triangle counts cover the indexed render pass in the matched
terrain-only cameras, including its default overlays.

| Warm view | Commit | CPU p50 / p95 / p99 (ms) | GPU p50 / p95 / p99 (ms) | Draws | Indexed triangles | GPU p95 range (ms) |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Hawaii | `2df48d8` | 21.87 / 35.76 / 91.78 | 21.43 / 35.44 / 85.49 | 15 | 49,152 | 30.45–47.30 |
| Hawaii | `7bf67b5` | 7.23 / 8.95 / 11.11 | 6.80 / 8.21 / 10.30 | 8 | 14,336 | 7.31–16.02 |
| Hawaii | `18540c6` | 13.67 / 21.88 / 78.92 | 12.88 / 21.41 / 72.06 | 39 | 67,072 | 16.91–28.18 |
| Hawaii | `46cec23` | 12.89 / 18.20 / 32.19 | 12.44 / 17.71 / 30.90 | 39 | 67,072 | 14.11–27.21 |
| New York | `2df48d8` | 10.13 / 15.86 / 33.55 | 9.78 / 15.33 / 30.65 | 11 | 26,624 | 12.58–15.66 |
| New York | `7bf67b5` | 4.99 / 7.30 / 12.54 | 4.44 / 5.46 / 10.55 | 9 | 10,240 | 5.33–10.60 |
| New York | `18540c6` | 9.86 / 17.06 / 30.00 | 9.45 / 16.11 / 29.59 | 30 | 42,496 | 14.96–18.45 |
| New York | `46cec23` | 10.62 / 16.44 / 26.32 | 10.15 / 15.79 / 25.71 | 30 | 42,496 | 11.87–19.14 |

The GPU p95 ranges of `18540c6` and `46cec23` overlap at both cameras.
The earlier CDLOD drew considerably less geometry. Its surface quality and
admission states differ from the two newer builds. The summary logged by
`--profile` still includes startup. The older reviewed build spends more
frames with coarse patches and fewer triangles. Its combined p95 therefore
compares a different mixture of geometry with the current build.

A separate Vulkan pipeline-statistics run measured these whole-pass shader
invocation counts. The reported counts were identical across the final 12
settled frames of each launch. Timings from the statistics run are excluded
from the timing table.

| Commit | Hawaii vertex | Hawaii fragment | New York vertex | New York fragment |
| --- | ---: | ---: | ---: | ---: |
| `2df48d8` | 32,002 | 551,740 | 17,521 | 256,000 |
| `7bf67b5` | 8,713 | 309,364 | 6,601 | 256,000 |
| `18540c6` | 40,399 | 337,628 | 25,977 | 256,256 |
| `46cec23` | 40,399 | 337,628 | 25,977 | 256,256 |

The `46cec23` trace showed 38 visible patches in Hawaii and 29 in New York,
plus one overlay draw in each view. Median steady renderer durations were
12.92 and 10.64 ms. The Vulkan present call accounted for 12.64 and 10.38 ms
on this software Vulkan executor. Median `terrain_viewport_update` was
0.134 and 0.097 ms, including 0.100 and 0.072 ms for required tile selection.
Fence and acquisition waits were each about 0.002 ms. The 320 warm settled
frames per region had zero terrain texture allocations or uploads. The
measured steady load is concentrated in the graphics pass and its completion.
The scope trace measures patch counts and Vulkan reports fragment invocations.
Neither provides an exact unique-pixel terrain coverage mask.

Reproduce the five-repeat milestone comparison with the four independently
built revisions and the same raw inputs described in [Matched cold and warm
replay](#matched-cold-and-warm-replay).

```sh
python3 tools/benchmark_world_relief.py head/chartplotter ./baseline-milestones \
  --baseline main/chartplotter --reviewed early/chartplotter \
  --reference reviewed/chartplotter --paired-source-dir ./terrain-inputs \
  --runs 5 --frames 120 --size 640x400 --tilt 65 --rotation 0 --timing-only \
  --view hawaii --view new-york-regional --view open-pacific --view antimeridian --require-detail
```

For current performance diagnostics, pin the same CPU set and Lavapipe thread
count for each build, use `--frames 80` and feed the optional trace to
`tools/analyze_terrain_trace.py`. The trace analyzer splits startup from
post-settlement. On older revisions without trace events, a diagnostic Vulkan
loader interceptor read the same two renderer timestamp queries on completion
and associated each result with its submitting frame.

#### Interactive baseline

The separate interactive runs opened the same warm caches, waited for the
first settled frame, and then dispatched 24 X11 key presses per motion at
55 ms intervals. Each sequence alternated direction around the initial
camera. Tilt varied from 65° to 75° while relief stayed active. The replay
used three alternating runs per build and camera with separate CPU affinity
from the other pinned tests on the shared executor. Table values are medians
of per-run p95. Dispatch latency begins before issuing the X11 key press
and ends when the Vulkan present call returns for the frame that processed
the SDL event. It includes X11 event delivery and excludes physical display
scanout. The median run matched 23 or 24 of the 24 events in each phase.

| Warm view | Input | CPU p95 (ms), `18540c6` → `46cec23` | GPU p95 (ms), `18540c6` → `46cec23` | Dispatch to present p95 (ms), `18540c6` → `46cec23` |
| --- | --- | ---: | ---: | ---: |
| Hawaii | Pan | 24.08 → 23.47 | 22.19 → 22.26 | 35.88 → 41.67 |
| Hawaii | Zoom | 21.95 → 24.78 | 19.24 → 20.92 | 29.23 → 39.49 |
| Hawaii | Rotation | 34.11 → 19.94 | 33.39 → 17.85 | 38.93 → 29.87 |
| Hawaii | Tilt | 44.99 → 35.64 | 42.78 → 33.59 | 65.62 → 68.03 |
| New York | Pan | 34.91 → 18.62 | 31.29 → 14.87 | 61.48 → 32.77 |
| New York | Zoom | 24.07 → 24.66 | 21.30 → 20.45 | 37.42 → 29.54 |
| New York | Rotation | 18.18 → 24.56 | 17.15 → 23.61 | 20.91 → 38.64 |
| New York | Tilt | 30.75 → 23.46 | 18.60 → 22.01 | 34.98 → 42.92 |

Performance varies with motion and camera. In Hawaii, the three individual
GPU p95 values for rotation spanned 25.57–78.75 ms on `18540c6` and
16.93–56.79 ms on `46cec23`. In New York, the combined CPU, GPU and dispatch
results showed the clearest improvement for pan, and the highest remaining
dispatch latency for tilt. Timing active motion separately exposes regressions
such as New York rotation that would be hidden in a single combined number.
Software Vulkan shares the host CPU with the renderer and does not reproduce
the latency characteristics of V3DV.

### Final matched regional timing

Five alternating cold/warm launches per build and view used GCC 14.2
Release binaries, Debian Trixie amd64, Lavapipe with four rendering threads,
and the same 640 × 400, 65° camera and original raster seeds. The runs
presented 30 settled frames and kept the operating system page cache active.
The timing pass used `--timing-only` and had no Vulkan validation layers.
The final binary includes coordinated admission, native GEBCO access and
parallel Vulkan drawable preparation. Its SHA-256 begins `5256e79e`.
Other sanitizer work ran on the host during part of the pass. Values below
are medians.

| View and derived cache | Revision | Coarse (ms) | Contribution (ms) | Admitted detail (ms) | Settled (ms) |
| --- | --- | ---: | ---: | ---: | ---: |
| Hawaii cold | Pre-PR main `2df48d8` | 42 | — | 49 | — |
| Hawaii cold | Earlier CDLOD `7bf67b5` | 56 | — | 410 | — |
| Hawaii cold | Reviewed `18540c6` | 65 | 201 | 365 | 531 |
| Hawaii cold | Final | 75 | 143 | 181 | 290 |
| Hawaii warm | Pre-PR main `2df48d8` | 46 | — | 46 | — |
| Hawaii warm | Earlier CDLOD `7bf67b5` | 53 | — | 419 | — |
| Hawaii warm | Reviewed `18540c6` | 63 | 191 | 356 | 456 |
| Hawaii warm | Final | 65 | 114 | 152 | 160 |
| New York cold | Pre-PR main `2df48d8` | 40 | — | 77 | — |
| New York cold | Earlier CDLOD `7bf67b5` | 67 | — | 542 | — |
| New York cold | Reviewed `18540c6` | 100 | 361 | 513 | 644 |
| New York cold | Final | 82 | 139 | 177 | 280 |
| New York warm | Pre-PR main `2df48d8` | 46 | — | 46 | — |
| New York warm | Earlier CDLOD `7bf67b5` | 67 | — | 539 | — |
| New York warm | Reviewed `18540c6` | 60 | 310 | 431 | 565 |
| New York warm | Final | 73 | 120 | 161 | 169 |

Warm admitted detail spanned 142–164 ms in Hawaii and 144–189 ms in
New York. Those medians exceed 150 ms by 2 and 11 ms, respectively.
Warm settled ranges were 151–175 ms and 151–196 ms. Both warm coarse
medians met 100 ms, while the regional contribution medians were 14 and
20 ms above 100 ms. A separate earlier five-pair replay of the
coordinated-only binary (SHA-256 beginning `e3927486`) reached warm
admitted detail at 226 and 198 ms.

| Warm view and revision | CPU p95 (ms) | GPU p95 (ms) | Peak RSS (MiB) | Managed Vulkan peak (MiB) | Upload (MiB) | Mean terrain triangles | Device writes (MiB) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Hawaii, pre-PR main | 26.57 | 22.73 | 179.57 | 3.82 | 0.84 | — | 0.00 |
| Hawaii, earlier CDLOD | 4.75 | 4.47 | 163.88 | 3.18 | 0.13 | — | 0.03 |
| Hawaii, reviewed | 9.83 | 9.33 | 177.39 | 3.47 | 0.33 | 18,963 | 0.05 |
| Hawaii, final | 15.10 | 14.55 | 183.68 | 3.48 | 0.33 | 48,107 | 0.05 |
| New York, pre-PR main | 22.60 | 13.36 | 173.77 | 3.71 | 0.73 | — | 0.00 |
| New York, earlier CDLOD | 3.16 | 2.89 | 170.56 | 3.13 | 0.09 | — | 0.03 |
| New York, reviewed | 6.88 | 6.52 | 182.27 | 3.33 | 0.24 | 12,026 | 0.08 |
| New York, final | 10.63 | 8.57 | 190.01 | 3.36 | 0.24 | 33,416 | 0.05 |

The replay reported zero median device reads in these warm pairs. Both
frame timing and average triangles include startup frames. The candidate
starts drawing more detailed terrain earlier, so these averages also
reflect time spent in each representation. The measured p95 regressions
remain relevant to interactive startup. Warm upload volumes stayed the same
as the reviewed revision.

### Full native worldwide replay

The CEDA download and streaming verification installed the official
7,466,018,396-byte GEBCO 2026 grid in 8 min 4 s on this executor
with `--download-relief-world --relief-resolution full`. The installed
raster is 86,400 × 43,200 at 15 arc-seconds. A five-pair app replay with
the same software Vulkan device, compiler and 640 × 400 drawable compared
`18540c6` with the native-reader build (SHA-256 beginning `5256e79e`).
The reference and candidate used the same raster files. The medium-only
seed contains the same coarse and medium grids with the native grid
absent. The New York view measures worldwide heightfields at a regional
camera, with no regional crop installed.

| Seed and view | Derived cache | Reviewed draft / settled (ms) | Native-reader draft / settled (ms) |
| --- | --- | ---: | ---: |
| Full, world overview | Cold | 90 / 256 | 95 / 198 |
| Full, world overview | Warm | 75 / 236 | 95 / 180 |
| Full, New York | Cold | 92 / 831 | 123 / 406 |
| Full, New York | Warm | 69 / 608 | 87 / 265 |
| Medium, world overview | Cold | 70 / 215 | 150 / 256 |
| Medium, world overview | Warm | 62 / 210 | 69 / 159 |
| Medium, New York | Cold | 89 / 497 | 88 / 178 |
| Medium, New York | Warm | 54 / 439 | 93 / 165 |

The native New York cold peak RSS fell from 281 to 204 MiB. The median
device read volume was zero in these pairs with a warm page cache. The
source benchmark measures reader-level bytes. Native overview cold draft
ranged from 79 to 702 ms in the candidate, and the medium-only range
was 90–418 ms. Both native and medium-only runs were affected by shared
host latency. The warm native overview was 26 ms slower to draft than
the candidate's medium-only view in this sample.

A separate cold New York capture with the native grid passed Vulkan
synchronization validation. Its trace records one native layout probe
and 59 positional read spans requesting 1,009,046 source bytes in 19.3 ms
of aggregate elapsed time.

### Consecutive Vulkan frames

`CHART_API_TERRAIN_FRAME_CAPTURE` writes each presented chart canvas frame as
uncompressed RGBA8 from the Vulkan swapchain. Filenames encode consecutive
sequence numbers and pixel dimensions. Use an empty directory. Set
`CHART_API_TERRAIN_TRACE` as well to correlate each readback with its frame trace.
Readback adds a fence wait and file output to each frame. Run it separately
from timing measurements.

```sh
python3 tools/benchmark_terrain_transitions.py "$reference" "$candidate" replay \
  --baseline-cache-dir "$reference_cache" --candidate-cache-dir "$coarse_cache" \
  --view hawaii --install-world-grid "$medium_grid" --consecutive-vulkan
```

The candidate image replay records every frame, including intermediate frames
between X11 checkpoints. The report compares adjacent frames at the stationary
camera during source arrival and saves the pair with the largest measured
pixel change. The same replay records pan, rotation, zoom, tilt and relief
exit and re-entry. The separate timing replay uses the ordinary draw path.

The worldwide visual workflow checks settled frame equality and verifies
that warm reopening preserves each previously prepared row, including its
cache revision. Asynchronous acquisition can request more tile generations
on the first restart. If that happens, the workflow records the added keys
and requires the entire cache and screenshot to match on a second restart.

In the 640 × 400 Hawaii installation replay, the renderer captured 65
consecutive Vulkan frames across the stationary source replacement. The
largest adjacent change affected 2.05% of compared pixels by more than eight
levels in at least one RGB channel. The earlier X11 checkpoints sampled a
different set of frames. The captured sequence runs at 20 frames per second
for inspection. [Source replacement sequence](terrain-source-replacement.webm)

![Four actual Vulkan frames from the Hawaii source replacement](terrain-source-replacement.jpg)

### Raspberry Pi timing

The software Vulkan replay runs on Debian Trixie amd64. Physical Pi 4 and
Pi 5 results remain pending. Run with Mesa V3DV in a desktop session on each
board and repeat from caches on both SD and SSD where available. Put the raw
provider inputs for the cold/warm pairs on the storage medium being tested.

```sh
for size in 1280x720 1920x1080; do
  python3 tools/benchmark_world_relief.py /usr/bin/chartplotter "$storage/pi-$size" \
    --expect-pi --paired-source-dir "$storage/terrain-sources" --size "$size" \
    --view hawaii --view new-york-regional --runs 5 --frames 120 --timing-only --stress
done
```

Keep the display mode, cooling configuration, and source files fixed across
comparisons. The hardware guard requires a Pi 4 or 5 device tree, arm64,
and native V3DV. Managed Vulkan bytes are tracked allocations. Use process
RSS and the board's memory telemetry to account for the shared memory pool.
Run the harness in the background and record its PID in `benchmark_pid` to
sample temperature, frequency and firmware throttling counters throughout a
physical-board run. The temperature sensor reports millidegrees Celsius.

```sh
while kill -0 "$benchmark_pid" 2>/dev/null; do
  date -Is
  cat /sys/class/thermal/thermal_zone0/temp
  cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq
  if command -v vcgencmd >/dev/null; then vcgencmd get_throttled; fi
  sleep 10
done > "$storage/thermal-and-frequency.log"
wait "$benchmark_pid"
```

## Integrated renderer replay

Five alternating runs per build used the same regional ETOPO and GEBCO
inputs, 640 × 400 Vulkan drawables, 65° tilt, two preparation workers,
and two llvmpipe workers restricted to the same four logical CPUs.
Both Release builds used GCC 14.2 on Debian Trixie amd64. The comparison
was between the renderer at `46cec23` and the integrated build with
projected-error selection, cached settled draws, early packaged root
and late-descendant uploads. Source pages stayed warm. Cold indicates a
fresh derived cache. Startup marks follow the existing presentation
predicates.

| Camera and derived cache | Coarse (ms) | First regional contribution (ms) | Admitted regional detail (ms) | Settled (ms) |
| --- | ---: | ---: | ---: | ---: |
| Hawaii cold | 90.8 → 103.7 | 151.7 → 174.2 | 193.8 → 210.4 | 352.9 → 375.0 |
| Hawaii warm | 97.2 → 88.7 | 152.4 → 146.0 | 204.1 → 184.7 | 217.3 → 237.4 |
| New York cold | 126.1 → 103.1 | 193.9 → 167.9 | 226.1 → 205.5 | 361.2 → 347.1 |
| New York warm | 84.7 → 82.5 | 150.0 → 155.7 | 193.9 → 190.3 | 235.4 → 238.5 |

Warm detail ranged from 172.8 to 222.5 ms in Hawaii, and 187.6 to 354.5 ms
in New York after the changes. Both warm coarse medians met 100 ms. The
100 ms contribution and roughly 150 ms detail goals remain open. The
verified packaged root is available while optional source discovery runs.

A separate startup replay used five alternating pairs per seed without
regional inputs. It kept the same Vulkan device, resolution, tilt, worker
count and processor affinity. The values are coarse and settled medians
in milliseconds.

| Installed seed | Camera | Fresh derived cache | Warm derived cache |
| --- | --- | ---: | ---: |
| Bundled package | Worldwide | 86.7 / 236.9 → 80.8 / 204.2 | 98.9 / 200.2 → 83.8 / 185.0 |
| Bundled package | New York | 102.9 / 220.7 → 91.7 / 181.8 | 90.9 / 152.9 → 95.8 / 162.7 |
| Medium | Worldwide | 88.8 / 195.6 → 94.3 / 201.5 | 72.0 / 166.6 → 89.4 / 186.5 |
| Medium | New York | 110.2 / 183.3 → 94.9 / 190.1 | 76.3 / 149.9 → 88.8 / 161.7 |
| Native 15 arc-second | Worldwide | 101.0 / 222.6 → 104.0 / 236.5 | 99.7 / 217.4 → 93.6 / 199.9 |
| Native 15 arc-second | New York | 119.5 / 305.2 → 96.6 / 266.4 | 85.8 / 212.0 → 88.8 / 242.5 |

The native-grid candidate's fresh worldwide coarse times ranged from
82.5 to 166.3 ms. Its fresh New York coarse times ranged from 81.6 to
141.6 ms. The source startup change removes the dependency on completing
optional discovery before supplying a root. Whole-application cold
latency remains variable on the shared executor.

The following warm samples each use 60 post-settlement frames. CPU measures
the entire renderer frame, including presentation waits. GPU measures the
chart render pass.

| Camera | CPU p50 / p95 / p99 (ms) | GPU p50 / p95 / p99 (ms) | Terrain draws / triangles |
| --- | ---: | ---: | ---: |
| Hawaii | 11.80 / 15.52 / 20.77 → 11.78 / 16.24 / 35.04 | 11.36 / 15.07 / 20.41 → 11.38 / 15.15 / 33.90 | 38 / 67,072 |
| New York | 9.72 / 12.11 / 15.99 → 9.99 / 13.09 / 21.05 | 8.97 / 11.79 / 14.68 → 9.56 / 12.72 / 19.55 | 29 / 42,496 |

GPU p95 ranges overlap across the launches in both cameras. The integrated
warm runs rebuilt zero draw lists during their settled sample. Draw
preparation was below the one-microsecond trace resolution at p95.
The projected-error pass took 17 µs p95 in Hawaii and 11 µs in New York.
Recording terrain draws took 32 and 18 µs p95. The integrated warm GPU
p95s are below the earlier matched `18540c6` medians of 21.41 and 16.11 ms.
Those were measured in a separate run on the same software renderer.
The integrated warm p99s were higher than the control.

Three mode-separated launches per build used the same cameras after
settlement. Each mode sends 24 X11 input steps. Input latency measures
dispatch to return from the corresponding Vulkan present call.

| Camera | Motion | CPU p95 (ms) | GPU p95 (ms) | Input to present p95 (ms) |
| --- | --- | ---: | ---: | ---: |
| Hawaii | Pan | 63.49 → 19.26 | 52.69 → 17.28 | 64.07 → 49.28 |
| Hawaii | Zoom | 21.87 → 16.73 | 19.83 → 15.96 | 36.80 → 33.30 |
| Hawaii | Rotation | 20.95 → 41.57 | 16.36 → 37.56 | 29.83 → 57.53 |
| Hawaii | Tilt | 23.52 → 29.54 | 20.24 → 28.73 | 27.16 → 32.09 |
| New York | Pan | 68.58 → 20.04 | 49.01 → 18.48 | 78.80 → 57.35 |
| New York | Zoom | 23.62 → 21.35 | 20.44 → 18.66 | 37.16 → 33.75 |
| New York | Rotation | 16.42 → 14.49 | 15.69 → 13.53 | 29.91 → 30.91 |
| New York | Tilt | 65.59 → 25.49 | 58.74 → 22.82 | 79.54 → 38.52 |

The motion tails vary with camera and host workload. Rotation and tilt
remain slower in the Hawaii replay. The reduced draw workload over the
close Pacific abyssal floor comes from the whole-patch projected-error
cut described above.

Three additional paired launches used the full native GEBCO installation
with no regional sources and the last 40 settled frames per warm launch.
The original and candidate used the same llvmpipe device, thread counts
and fixed logical CPUs. Draw counts include chart background work.

| Resolution | Camera | CPU p95 (ms) | GPU p95 (ms) | Draws | Terrain triangles |
| --- | --- | ---: | ---: | ---: | ---: |
| 1280 × 720 | Close Pacific abyssal plain | 23.21 → 10.36 | 22.72 → 9.75 | 25 → 1 | 51,200 → 2,048 |
| 1280 × 720 | Hawaii | 50.89 → 54.20 | 50.28 → 52.93 | 76 → 76 | 124,416 → 124,416 |
| 1280 × 720 | New York | 42.10 → 47.80 | 40.32 → 47.39 | 56 → 56 | 103,424 → 103,424 |
| 1920 × 1080 | Close Pacific abyssal plain | 45.01 → 22.80 | 44.54 → 20.90 | 26 → 1 | 53,248 → 2,048 |
| 1920 × 1080 | Hawaii | 100.85 → 118.02 | 100.41 → 117.46 | 109 → 109 | 187,392 → 187,392 |
| 1920 × 1080 | New York | 82.72 → 84.96 | 81.34 → 84.38 | 91 → 91 | 161,280 → 161,280 |

At 1920 × 1080, the abyssal GPU p95 ranged from 42.37 to 63.22 ms in
the reference and from 20.69 to 23.48 ms in the candidate. The coastal GPU
p95 ranges overlapped at both resolutions. The coastal medians were higher
in the candidate with identical submitted geometry. These software results
leave sustained VideoCore frame rates to hardware testing.

Use the same seed in each build, time without snapshots and collect
traces in separate launches to attribute startup and settled work.

```sh
LP_NUM_THREADS=2 taskset -c 0-3 python3 tools/benchmark_world_relief.py candidate/chartplotter final-timing \
  --reference before/chartplotter --paired-source-dir "$regional_seed" \
  --view hawaii --view new-york-regional --size 640x400 --tilt 65 --runs 5 --frames 60 --timing-only
CHART_API_TERRAIN_TRACE=hawaii.json candidate/chartplotter --offline --basemap-only --cache-dir "$warm_cache" \
  --view=-157.4065217391,18.3130678873,-153.4934782609,20.6187320927 \
  --size 640x400 --tilt 65 --prefetch-nm 0 --prepare-jobs 2 --profile --frames 60
python3 tools/analyze_terrain_trace.py hawaii.json
```

### Matched native geographic renders

The final integrated build and `46cec23` rendered 32 matched cameras from
the same native GEBCO 2026 installation under Vulkan synchronization
validation. The lossless PNGs were byte-identical across all pairs. The
camera set includes both abyssal plains, the Pacific seamount, the
Mid-Atlantic Ridge, East Pacific Rise, three trench views, coastal
harbors, mountain ranges, fjords, southern and northern ocean basins,
the Mediterranean, continental views, the antimeridian, the Arctic
and the worldwide overview.

![Matched actual GEBCO Vulkan renders of the Atlantic abyssal plain, Mid-Atlantic Ridge, Andes and Arctic](terrain-final-native-cameras.jpg)

The table uses six settled timestamps per capture with validation enabled.
These short samples show the workload at each camera. Use the repeated runs
above for frame-time comparisons. The error column is the upper bound from
the candidate trace when it chose a projected-error cut.

| Camera | Terrain draws | Terrain triangles | CPU p50 (ms) | GPU p50 (ms) | Projected error bound (px) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Close Pacific abyssal plain | 24 → 1 | 49,152 → 2,048 | 9.93 → 2.53 | 8.85 → 1.98 | ≤0.001 |
| Close Atlantic abyssal plain | 22 → 2 | 45,056 → 4,096 | 11.21 → 2.81 | 10.06 → 2.07 | ≤0.001 |
| Pacific seamount | 26 → 26 | 47,104 → 47,104 | 11.72 → 9.50 | 10.41 → 8.26 | ≤0.001 |
| Mid-Atlantic Ridge | 47 → 47 | 74,752 → 74,752 | 13.26 → 12.46 | 11.90 → 10.85 | — |
| New York Harbor | 26 → 26 | 53,248 → 53,248 | 8.72 → 10.92 | 7.89 → 9.45 | — |
| Mariana Trench | 43 → 43 | 80,384 → 80,384 | 13.36 → 14.80 | 11.85 → 12.59 | — |

The live replay installed real GEBCO medium terrain over the coarse source
while the Vulkan viewer remained open, followed by pan, zoom, rotation,
tilt and relief exit and re-entry. The integrated replays captured 177
consecutive Hawaii frames and 178 antimeridian frames. All 351 relief-active
frames drew terrain after initial appearance, with zero exact framebuffer
clear-color pixels. Both fixed-camera source endpoints were byte-identical
to the control. The largest adjacent stationary change during replacement
affected 3.19% of Hawaii pixels and 8.98% of antimeridian pixels by more
than eight levels in one RGB channel. The control measured 3.22% and 9.00%.
[Hawaii navigation recording](terrain-final-hawaii-navigation.mp4) ·
[Antimeridian navigation recording](terrain-final-antimeridian-navigation.mp4) ·
[GEBCO 2026 attribution](../assets/GEBCO-NOTICE.md)

```sh
python3 tools/benchmark_world_relief.py candidate/chartplotter native-geography \
  --reference before/chartplotter --paired-source-dir "$native_cache" --link-world-inputs \
  --view pacific-abyssal --view atlantic-abyssal --view mid-atlantic-ridge \
  --view new-york --view mariana-trench --view arctic --size 640x400 --tilt 65 \
  --runs 1 --frames 8 --contact-sheet
```

### Late delivery after presenting only the root

This renderer replay presents the root twice before supplying a complete
eight-level refinement chain in one call. It places the camera at the center
of the target tile near Hawaii or New York. Both runs use a 640 × 400 drawable,
70 projected m/px, 25° rotation, 65° tilt and one MSAA sample. The target
tile must have full native GEBCO provenance. All source loads occur before
timing begins.

The replay measures the time from supplying the batch to the first contribution
from any descendant, the first contribution from the target tile, the target's
full admission and the first frame with no pending terrain transition. The
presentation predicates match the renderer's visibility reports. These times
isolate admission from application startup, tile preparation and request
scheduling. Each replay discards one warmup and reports five runs.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target terrain-admission-benchmark
export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json LP_NUM_THREADS=4
xvfb-run -a taskset -c 4-8 build/terrain-admission-benchmark "$native_cache" hawaii
xvfb-run -a taskset -c 4-8 build/terrain-admission-benchmark "$native_cache" new-york
xvfb-run -a taskset -c 4-8 build/terrain-admission-benchmark "$native_cache" hawaii hawaii-frames
ffmpeg -f image2 -pixel_format rgba -video_size 640x400 -framerate 24 \
  -c:v rawvideo -i 'hawaii-frames/%d.rgba' -pix_fmt yuv420p hawaii-admission.mp4
```

The capture command runs separately from the timing replays. It writes
consecutive Vulkan frames after delivery. The video plays them at a fixed
24 fps.

The Debian Trixie amd64 pull request job uploads the replay executable
as `terrain-admission-replay-trixie-amd64` when a runtime reliability
label is present. Extract the contained archive to run it against a local
GEBCO cache without rebuilding the chartplotter.

The Debian Trixie amd64 Release comparison used `290ace73` and `3300bfd`,
Lavapipe with four workers, and CPU affinity 5–8. Each camera has ten
timed trials per build, with two alternating five-trial batches. The
table reports milliseconds as p50 / p95 / p99. With ten samples, the tail
percentiles are interpolated near the largest observation.

| Camera | Presentation milestone | `290ace73` (ms) | `3300bfd` (ms) |
| --- | --- | ---: | ---: |
| Hawaii | First descendant contribution | 7.43 / 13.89 / 16.02 | 8.00 / 9.69 / 9.91 |
| Hawaii | First target contribution | 216.79 / 223.71 / 225.04 | 8.00 / 9.69 / 9.91 |
| Hawaii | Fully admitted target | 255.77 / 282.39 / 295.94 | 45.27 / 47.60 / 48.13 |
| Hawaii | Settled terrain | 255.77 / 282.39 / 295.94 | 49.96 / 52.45 / 53.10 |
| New York | First descendant contribution | 7.22 / 29.86 / 42.36 | 8.29 / 11.35 / 12.34 |
| New York | First target contribution | 304.94 / 315.76 / 318.29 | 8.29 / 11.35 / 12.34 |
| New York | Fully admitted target | 340.75 / 353.70 / 358.84 | 45.34 / 49.22 / 50.07 |
| New York | Settled terrain | 340.75 / 353.70 / 358.84 | 49.59 / 76.96 / 90.56 |

The first visible non-root contribution took 0.57 ms and 1.07 ms longer
at the median. Coordinating the cut made that contribution come from
the final target. The slowest candidate settled frame took 53.26 ms in
Hawaii and 93.96 ms in New York. These measurements cover batches delivered
after root-only presentation. Application startup and arrivals into a
previously detailed cut still have separate costs.
[Individual timing samples](terrain-admission-samples.csv)

![Identical settled Vulkan output for the Hawaii and New York admission cameras](terrain-admission-settled.png)

The matched captures contained 34 reviewed and 5 coordinated Hawaii
frames, plus 61 reviewed and 10 coordinated New York frames. Vulkan
synchronization validation reported no errors and both settled framebuffers
matched byte for byte. At these stationary cameras, the largest adjacent
frame change over eight levels in any 8-bit RGB channel affected 56.3% →
72.2% of Hawaii pixels and 94.0% → 99.7% of New York pixels. The direct
transition moves from the root to the target surface within one blend,
so it can change more pixels in a frame than separate per-level blends.
The regression fixtures also check that a terrain-anchored overlay follows
the blend and that a camera can pan away during admission while retaining
coarse coverage. The recordings show the reviewed build on the left and
the coordinated build on the right. The right panel holds its final frame
once it settles.
[Hawaii Vulkan recording](terrain-admission-hawaii.webm) ·
[New York Vulkan recording](terrain-admission-new-york.webm)
