# CDLOD software validation

## Rotation and tilt attribution

The earlier Hawaii replay showed a large rotation tail and a smaller tilt increase. A fresh five-pair control compared `290ace73` runtime sources with `1657525`. The commits between them change offscreen ENC maintenance and benchmarks. Both controls used the same regional input seed and a 640 × 400 drawable with initial tilt 65°, rotation 0°, two preparation workers, two Lavapipe workers and CPUs 0–3. Each phase sent 24 inputs, 55 ms apart, after the terrain settled. Input latency spans X11 key dispatch through return from Vulkan presentation.

| Camera and motion | Reviewed GPU p95 (ms) | Tip GPU p95 (ms) | Reviewed input p95 (ms) | Tip input p95 (ms) | Median submitted triangles in both builds |
| --- | ---: | ---: | ---: | ---: | ---: |
| Hawaii pan | 26.74 | 21.19 | 48.97 | 31.36 | 65,536 |
| Hawaii zoom | 18.68 | 23.04 | 35.08 | 52.11 | 65,536 |
| Hawaii rotation | 23.95 | 20.10 | 41.44 | 31.47 | 70,144 |
| Hawaii tilt | 28.97 | 28.11 | 39.47 | 38.13 | 69,120 |
| New York pan | 20.23 | 20.51 | 35.90 | 38.69 | 42,752 |
| New York zoom | 19.97 | 20.05 | 36.76 | 39.76 | 40,448 |
| New York rotation | 20.44 | 18.86 | 43.96 | 32.52 | 41,472 |
| New York tilt | 16.95 | 17.79 | 35.25 | 29.82 | 40,448 |

Table entries are medians of per-launch p95. Hawaii rotation GPU p95 ranged from 19.78 to 45.17 ms on the reviewed build and from 17.42 to 22.88 ms on the tip. Tilt ranged from 18.14 to 46.37 ms and from 17.13 to 42.36 ms. In the previous three-pair capture of the rotation regression, aggregating all traced Hawaii rotation frames gave median GPU pass times of 12.49 ms for `46cec23` and 12.29 ms for the integrated implementation, with the same 70,144 median triangles. The integrated trace spent 0.20 ms median in terrain admission selection when it ran, 0.29 ms in terrain viewport update and 12.52 ms inside Vulkan presentation. Nine terrain uploads were recorded across 117 rotation frames. For tilt the corresponding medians were 0.20, 0.31 and 13.06 ms, with six uploads in 93 frames. A single isolated tail is sensitive to shared executor load. The Hawaii zoom result merits tracking in further matched navigation replays.

`CHART_API_TERRAIN_TRACE` now records the terrain footprint, neighbor topology, edge and corner state, overlay surface, and overlay projection separately. The Vulkan graphics-pipeline timing stage identifies the draw pass by its enum value. The order starts at zero and follows the chart, raster, relief fill, protected chart fill, terrain and shaded terrain passes. Use `tools/analyze_terrain_trace.py` to separate startup and settled frames. Use the [historical replay procedure](terrain-benchmarks.md#interactive-baseline) to segment each motion.

## On-demand terrain pipeline creation

Vulkan creates the chart pipeline with the swapchain. It creates the shaded or displaced terrain pipeline when the first drawable cut for that mode is available. Protected ENC depth uses its pipeline when there are protected fills to draw. Existing render-pass configurations keep their compiled pipelines across compatible drawable changes.

A focused pipeline-only trial used five alternating launch pairs with the bundled GEBCO seed, empty or reused derived caches, 640 × 400, 65° tilt, CPUs 0–2 and two Lavapipe threads. The original renderer was built at `-O3` and the instrumented renderer at `-O0` after local compiler memory kills. Use the results to assess startup scheduling. Settled CPU and GPU timing comparisons require matched Release binaries.

| Camera and derived cache | First coarse median (ms), eager → on demand | Coarse range (ms), eager → on demand | Settled median (ms), eager → on demand |
| --- | ---: | ---: | ---: |
| New York, empty | 105.87 → 54.91 | 68.23–127.64 → 51.56–64.23 | 204.02 → 137.55 |
| New York, warm | 101.45 → 48.79 | 74.82–195.88 → 44.04–66.18 | 176.32 → 118.35 |
| Worldwide, empty | 84.69 → 61.11 | 63.31–289.63 → 50.93–69.04 | 221.18 → 201.90 |
| Worldwide, warm | 85.42 → 54.46 | 67.81–138.53 → 42.90–71.95 | 178.76 → 159.42 |

A separate synchronization-validation run captured byte-identical settled Hawaii PNGs in standard, shaded, nautical 3D and exploration modes. A flat view compiled only the chart graphics pipeline. The shaded view added the shaded terrain pipeline. Exploration added the displaced terrain and relief-fill pipelines. Validation reported zero Vulkan synchronization errors in these comparisons.

```sh
mkdir -p packaged-inputs
LP_NUM_THREADS=2 xvfb-run -a taskset -c 0-2 \
  python3 tools/benchmark_world_relief.py candidate/chartplotter packaged-pipeline-replay \
  --reference baseline/chartplotter --paired-source-dir packaged-inputs \
  --view new-york --view world-overview --size 640x400 --tilt 65 --runs 5 --frames 20 --timing-only
```

## Reproducing worker scaling and hardware acceptance

Pass the same provider seed to every build. A paired benchmark creates independent derived caches and repeats each camera with the derived cache warmed. Record verified source-page residency separately when testing cold physical I/O. `metrics.json` includes the requested and effective worker counts. Viewport operation can admit fewer workers when it reserves CPU capacity for rendering.

```sh
for workers in 1 2 4 8
do
  LP_NUM_THREADS=2 xvfb-run -a python3 tools/benchmark_world_relief.py \
    candidate/chartplotter "regional-640-workers-$workers" \
    --reference reviewed/chartplotter --paired-source-dir "$regional_seed" --link-world-inputs \
    --view hawaii --view new-york-regional --runs 5 --frames 60 --size 640x400 \
    --prepare-jobs "$workers" --require-detail --timing-only
done
```

On a Raspberry Pi 4 or 5 running Debian Trixie arm64, use the installed binary from the tested package and the system Vulkan driver. `--expect-pi` checks the board and V3DV reported by the renderer. Run timing and synchronization-validation captures separately, at the device's configured drawable size.

```sh
python3 tools/benchmark_world_relief.py /usr/bin/chartplotter pi-hardware-720p \
  --expect-pi --paired-source-dir "$regional_seed" --link-world-inputs \
  --view hawaii --view new-york-regional --view world-overview \
  --size 1280x720 --runs 5 --frames 80 --prepare-jobs 4 --timing-only
```

## Release check after the cancellation fix

Three paired launches per camera compared the Trixie amd64 packages at
`290ace73` and `8c8e0b4`. They used the same Release settings, inputs and
warm presentation protocol as the five-pair series below. Each entry gives
the median in milliseconds, reference → candidate. The first four timings
start at relief activation. Admission requires a fully admitted regional
tile, while settling waits for remaining work and transitions.

| Camera | Coarse | Regional contribution | Admission | Settled | CPU p95 | GPU p95 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Hawaii | 67.5 → 43.6 | 133.7 → 108.4 | 179.5 → 154.0 | 193.6 → 191.1 | 17.13 → 17.36 | 16.47 → 14.39 |
| New York Harbor | 81.3 → 58.8 | 133.3 → 120.8 | 169.1 → 160.8 | 177.1 → 169.1 | 11.95 → 12.93 | 11.47 → 12.70 |
| Pacific abyssal plain | 67.9 → 40.5 | — | — | 148.3 → 125.4 | 5.15 → 3.15 | 3.90 → 2.86 |
| Worldwide | 71.1 → 55.1 | — | — | 161.2 → 148.9 | 15.75 → 18.54 | 15.51 → 16.29 |

Median uploads matched the preceding series. Coarse presentation stayed
below 100 ms at the median. Regional detail remained slightly above the
150 ms goal, and New York and worldwide frame tails were slower than the
reference. These launches start directly in relief. They measure the
integrated viewer and cannot attribute differences to the cancellation
fix, which takes effect when leaving relief.

## Matched Release validation for PR #105

The reference was the Trixie amd64 package at `290ace73`. The viewer in
`0158985` matched the `8e8d20f` and `3300bfd` packages byte for byte
(SHA-256 `28ef22e9220bb039a16735f84ae1c1b1d0246a03adb236366d26a8cde09e5a0f`).
These measurements precede the change to cancel queued inventory refreshes
on relief exit. Both Release builds used the same compiler settings,
640 × 400, 65° tilt, CPUs 0–2, two preparation workers and two Lavapipe
threads. Five paired launches used the same input files within each pair.
The regional cameras used GEBCO coarse and cached NOAA ETOPO. The Pacific
and worldwide cameras used the installed GEBCO tiers through native.

### Warm application presentation

Each entry is a median in milliseconds, reference → candidate. The viewer's
clock starts at relief activation and includes selection, scheduling,
preparation, uploads and presentation. The first regional contribution
can be a blending tile. Admission means the first fully admitted regional
tile. The settled column also waits for outstanding preparation and
transitions. Frame p95 includes startup and 60 settled frames per launch.

| Camera | Coarse | Contribution | Admission | Settled | CPU p95 | GPU p95 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Hawaii | 71.4 → 53.5 | 134.5 → 145.8 | 173.1 → 184.0 | 187.0 → 194.5 | 16.06 → 19.91 | 15.68 → 17.41 |
| New York Harbor | 83.3 → 52.9 | 132.6 → 105.5 | 182.3 → 154.5 | 191.3 → 168.8 | 12.71 → 14.85 | 12.52 → 14.07 |
| Pacific abyssal plain | 94.0 → 45.7 | — | — | 179.1 → 136.1 | 2.75 → 3.46 | 2.51 → 3.00 |
| Worldwide | 74.1 → 47.2 | — | — | 177.9 → 141.3 | 17.79 → 18.92 | 16.46 → 17.80 |

Coarse presentation met 100 ms at the median in all four warm views.
Regional admission was still above 150 ms. With empty derived caches,
admission improved from 195.1 to 162.6 ms in Hawaii and from 190.3 to
170.3 ms in New York. Median warm uploads stayed at 0.33, 0.24, 0.19 and
0.11 MiB respectively. The isolated renderer handoff excludes most of
the application startup path and cannot predict these times.

A separate five-pair trace measured elapsed time **from process launch**
to Vulkan presentation using the presented frame IDs. This includes
application and graphics initialization before the relief clock starts.

| Warm camera | Coarse (ms) | Contribution (ms) | Admission (ms) | Settled (ms) |
| --- | ---: | ---: | ---: | ---: |
| Hawaii | 217 → 204 | 283 → 266 | 324 → 310 | 335 → 322 |
| New York Harbor | 252 → 225 | 307 → 288 | 348 → 332 | 357 → 360 |

The same traced launches measured 146 and 160 ms from relief activation to
admission on the candidate. Hawaii admission varied enough between the two
series to change which build was faster.

### Interactive tails

After settling, each phase used 24 inputs. Entries are medians of five
per-launch p95 values in milliseconds. The earlier Hawaii zoom regression
did not reproduce in these matched Release traces. New York had slower
pan and zoom input tails. Neither result establishes a device-wide speedup.
Every one of the 861 Hawaii and 854 New York candidate motion frames
submitted terrain. The cold runs included six initial frames without a
terrain draw before the first coarse coverage appeared.

| Motion | CPU | GPU | Input to present |
| --- | ---: | ---: | ---: |
| Hawaii pan | 17.21 → 19.59 | 16.53 → 17.85 | 34.68 → 24.14 |
| Hawaii zoom | 23.90 → 18.89 | 22.53 → 17.45 | 34.93 → 24.81 |
| New York pan | 15.54 → 18.91 | 11.57 → 17.02 | 22.92 → 29.24 |
| New York zoom | 17.90 → 17.91 | 15.65 → 15.36 | 28.81 → 37.45 |

### Certificate work avoided

One paired trace per view used the same candidate binary, a fresh headless
preparation, then two disposable SQLite backups with the worldwide
heightfields removed. One retained the certificate table. Each replay ran
24 settled frames. These are work counts, sensitive to when asynchronous
completions reach the canvas. Bytes count requested native windows including
page-cache hits. Each column shows certificates absent → present.

| Camera | Stored edges | Tile jobs | Native windows | Native bytes | GPU upload records |
| --- | ---: | ---: | ---: | ---: | ---: |
| Pacific abyssal plain | 43 | 48 → 47 | 40 → 39 | 600,698 → 599,498 | 42 → 39 |
| Worldwide | 5 | 24 → 24 | 0 → 0 | 0 → 0 | 24 → 24 |
| Hawaii | 0 | 72 → 72 | 42 → 42 | 6,685,402 → 6,685,402 | 72 → 72 |
| New York Harbor | 0 | 72 → 72 | 59 → 59 | 1,009,046 → 1,009,046 | 72 → 72 |

The regional controls included the native worldwide tier alongside ETOPO.
Their preparation produced regional tiles without persistent worldwide
edges. The [earlier Pacific experiment](terrain-benchmarks.md#persisted-certificates-at-the-close-pacific-camera)
avoided seven jobs. Savings were smaller in this run. The implementation
keeps persistent bounds restricted to measured single-generation pairs.
Regional inputs and their halos continue to require ordinary refinement.
