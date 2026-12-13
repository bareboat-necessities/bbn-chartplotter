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

`BBN_TERRAIN_TRACE` now records the terrain footprint, neighbor topology, edge and corner state, overlay surface, and overlay projection separately. The Vulkan graphics-pipeline timing stage identifies the draw pass by its enum value. The order starts at zero and follows the chart, raster, relief fill, protected chart fill, terrain and shaded terrain passes. Use `tools/analyze_terrain_trace.py` to separate startup and settled frames. Use the [historical replay procedure](terrain-benchmarks.md#interactive-baseline) to segment each motion.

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
