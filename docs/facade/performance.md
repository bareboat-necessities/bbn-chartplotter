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
