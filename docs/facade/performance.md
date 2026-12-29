# Measuring the engine

Use a Release build with tests, then run `build/src/facade/facade-navigation-tests bench`. It first checks navigation and overlay invariants. Each timed sample moves every symbol in the group. The timer includes validation, submission, applying the new positions and courses, preparing changed objects on the host and dispatching events. It excludes constructing the input vector, GPU drawing and presentation. Ten samples warm the collection. Each run then records 200 batches using the steady clock.

Measured on Debian 13 amd64, GCC 14 Release, a shared Intel Xeon Platinum 8573C virtual machine with four CPUs of quota. The table gives the range across three runs in microseconds. Concurrent host load affects the tail.

| Symbols moved per batch | P50 | P95 | P99 |
|---:|---:|---:|---:|
| 100 | 6.38–6.46 | 6.66–8.40 | 7.26–93.72 |
| 1,000 | 57.63–57.99 | 99.56–144.78 | 203.17–299.48 |
| 10,000 | 1,141–1,327 | 1,925–3,316 | 2,875–4,462 |

These measure host costs only. They do not estimate Raspberry Pi frame rates or the GPU capacity for visible symbols. Use the viewer overlay benchmark and frame statistics on the target device. Reuse groups and IDs, batch position changes, share immutable raster images, apply scale thresholds, and use the host wake callback and next rendering deadline to sleep when idle. Inspect limitedOverlays and geometry activity separately from chart uploads.

For the foundation change, six paired runs of the viewer overlay benchmark at 640 × 400, 120 frames per phase with 1,000 targets and one moving, used Xvfb and Mesa lavapipe on this machine. Mean CPU frame time went from 18.90 to 18.77 ms. P50 went from 16.88 to 17.17 ms, P95 from 27.31 to 25.98 and P99 from 66.20 to 59.55. Peak managed CPU and GPU allocations were unchanged at 9,796,081 and 12,037,520 bytes. Individual phases varied by more than five percent in both directions. Recheck the individual workloads on physical hardware.

Nine paired two-frame synthetic local S-57 starts at 640 × 400 without basemap, relief or grid gave identical captures before the foundation and after runtime extraction. Eight warm starts had medians of 1,116 and 1,071 ms respectively, with sample standard deviations of 187 and 339 ms. Median RSS was 194,402 and 194,888 KiB. With the grid enabled both binaries produced the same two label placement variants. Warm medians were 959 and 1,127 ms with standard deviations 179 and 230 ms. These short process runs include initialization, two frames and teardown. They cannot establish a five-percent performance bound.

## Full SDK and reference viewer

The following measurements used the same amd64 VM, Release builds, Xvfb and Mesa llvmpipe (LLVM 19.1.7). The baseline is the pre-facade viewer at `88f0e45`. These are software Vulkan measurements. There was no physical Raspberry Pi or discrete GPU.

With the synthetic S-57 fixture and grid disabled as above, all nine pairs of two-frame PNG captures matched byte for byte. The median of the eight warm process times was 794 ms before and 819 ms after (sample standard deviations 96 and 78 ms). Median maximum resident set size grew from 194,466 to 195,200 KiB. Fresh-cache preparation of this tiny cell took 0.98 and 0.69 seconds in a single pair. Idle samples over ten seconds starting five seconds after readiness used less than 1% of one CPU in both viewers. Measure idle time separately from initial background work.

For the overlay comparison, alternate the order of the two executables using the same cache, display and options. Run `--offline --overlay-benchmark --size 640x400 --frames 120`. Each phase uses 1,000 targets, a 100,000-point track and a 256-pixel raster. The moving target phase changes one target. Six pairs gave the following averages of each run's reported CPU frame statistics in milliseconds.

| Viewer | Mean | P50 | P95 | P99 | Sample SD of means |
| --- | ---: | ---: | ---: | ---: | ---: |
| Before | 29.59 | 26.84 | 45.72 | 97.93 | 3.31 |
| SDK | 30.59 | 27.71 | 44.81 | 101.63 | 2.24 |

Peak managed CPU memory rose from 9,796,081 to 9,869,161 bytes (+0.75%). Managed GPU memory stayed at 12,037,520 bytes. Mean CPU frame time rose 3.38%. The raster phase rose 9.45% (30.05 to 32.90 ms, sample SD 4.51 and 3.19 ms). Both versions uploaded 31,457,280 image bytes and rebuilt zero meshes in that phase.

Repeating four pairs at 240 frames per phase gave mean CPU times of 30.95 and 31.42 ms (+1.54%). Raster times averaged 31.50 and 32.68 ms (+3.75%). P50 rose from 28.94 to 29.09 ms and P95 from 43.06 to 45.04 ms. P99 rose from 77.55 to 93.68 ms (+20.8%, sample SD 15.88 and 19.06 ms). Software GPU P99 also rose from 72.11 to 86.82 ms. Average presentation accounted for 29.93 and 30.45 ms, while tile processing plus command recording fell from 0.73 to 0.68 ms. The higher tail warranted an additional control.

The VM exposes five logical CPUs with a quota of four. Limiting both processes to four CPUs with `taskset --cpu-list 0-3` for six further pairs of 240 frames per phase gave mean CPU times of 31.51 and 30.75 ms (−2.40%), P50 of 29.16 and 28.79 ms, P95 of 45.37 and 43.23 ms and P99 of 78.63 and 73.16 ms (−6.95%, sample SD 18.26 and 8.49 ms). Raster times averaged 33.08 and 31.61 ms. The higher P99 did not reproduce under this scheduling constraint. The variability and shared software renderer preclude establishing a five-percent bound. Repeat on dedicated hardware before relying on tail latency.

Five paired eight-frame runs with shaded worldwide relief across the antimeridian (`--offline --basemap-only --view=178,-20,-178,-16 --relief-mode shaded --size 640x400 --profile --frames 8` with snapshots) produced identical PNGs in every pair. Wall time including startup and capture averaged 863 and 894 ms for the four warm pairs, with sample standard deviations of 70 and 128 ms.

To reproduce the SDK timings, set `CHART_API_FACADE_TIMING=1` when running `facade-storage-tests` and `facade-window-tests CACHE CELL` with the fixtures from the Debian CI rendering test. In four runs the engine took 537–741 ms from creation to the first local chart notification and drawing opportunity in a 480 × 300 viewport on a 640 × 400 host. Relief was disabled and the IHO catalogue was absent. After ten warmup frames, 200 frames alternating horizontal motion and anchored zoom had P50 of 2.29–2.61 ms, P95 of 4.73–6.18 ms and P99 of 6.16–9.13 ms. Process CPU in the first two seconds without redraws was 2.4–6.7% including workers. Panning and dispatching one view callback averaged 0.50–1.29 µs per iteration over 20,000 iterations. Resuming and installing a synthetic offline pack with a small SQLite file and 1.2 MB of test data took 35–127 ms including activation. This omits network throughput and removable media latency.

## Forecast session

Measured on a shared four-CPU Debian Trixie amd64 VM, GCC 14 with -O1 and ecCodes 2.41, while compiling the regression suite. A headless engine sampled the [nine-step NOAA forecast](../weather.md#viewer-captures). After a one-second warmup, 100 alternating seeks between the first two times took 2.9 ms mean and 27.5 ms maximum from request through wait. With a 4× loop, polling the published valid timestamp every 10 ms counted 35 changes in ten seconds. Paused process CPU time was 0.085 ms over one second. These timings exclude Vulkan rendering.

With the build idle, the same run took 604 ms to open, 1.29 ms mean and 4.74 ms maximum per cached seek. It advanced 39 times in ten seconds and used 0.048 ms of process CPU in the paused second. Peak RSS increased by 48,552 KiB.

The array cache reported 2,345,760 bytes for three frames. Peak process RSS grew from 32,964 KiB before opening to 81,524 KiB during playback. A separate process opening the NOAA West Coast wave file grew from 32,936 to 77,480 KiB. Initial open through first frame took 2.24 s for GFS and 2.20 s for waves under compiler load. The interactive 800×480 viewer with llvmpipe and isobars reached 227,192 KiB total peak RSS during an eight-second recording. That figure includes the chart engine and software Vulkan device. These are short desktop runs. Physical Raspberry Pi timings, GPU memory and long-duration thermal behavior remain unmeasured.

Two further 120-second headless runs shared the same VM during regression testing. The 1° forecast advanced at 3.87 frames/s. Peak RSS increased by 47.3 MiB. A 0.25° NOAA GFS subset (the same initialization, leads 6, 12, 18 and 24 hours, 1440×721 wind and pressure grids) advanced at 3.47 frames/s. Its three cached frames used 37,376,640 bytes and peak RSS increased by 115.9 MiB. This larger global workload exceeded the regional memory target. The process peak includes decoder and in-flight allocations outside the frame cache. On both runs the last reported process peak was within 1 MiB of the resident memory observed about 50 seconds into playback.
