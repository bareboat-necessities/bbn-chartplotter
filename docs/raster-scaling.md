# Brazil and Peru raster scaling

BBN uses its own **detail** filter for BSB/KAP charts. Press **O** to
inspect the same view with original sampling. Press it again to return.
The original remains available even if the filtered page cannot fit.
A filter can change the apparent contact between a sounding and a line.
Enlargement cannot recover missing survey or type detail.

| `--raster-scaling` | Reduction | Enlargement |
| --- | --- | --- |
| `detail` (default) | Area with scale-dependent weighting | Directional 3× reconstruction |
| `smooth` | Fractional area | Same as detail |
| `original` | Regular grid of 1 to 4 taps per axis | Original palette sampling |

The former `xbrz` option and bundled library have been removed.
The project license remains unchanged. In C++, `ChartMeshRequest`
defaults to `RasterScaling::detail`. Direct `BsbChart::readWindow`
calls still default to original samples. A filtered read can return an
empty optional for an unsupported projection or scale.

## Prepare a camera during ingest

Use the same cache, chart selection, view, output dimensions, rotation,
tilt, filter, `--ui-scale` and `--magnify` as the viewer. A headless run needs no Vulkan device.

```sh
# Prepare one view during a Brazil folder import.
chartplotter --offline --import-brazil-raster ./BRASIL \
    --view=-46.37547243261376,-23.894338969786833,-46.374833797816805,-23.892696740750072 \
    --size 512x1440 --no-relief

# Prepare a Peru sheet from its cached package, then open the same view.
box=-77.1371869294165,-11.995035847897645,-77.13658976486482,-11.992982272713682
chartplotter --offline --chart-provider peru --chart-cell peru:2235 \
    --view "$box" --size 512x1800 --no-relief --prepare-only
chartplotter --offline --chart-provider peru --chart-cell peru:2235 \
    --view "$box" --size 512x1800 --no-relief
```

* `--prepare-only` works with either raster provider. Omit `--offline`
  to allow normal provider downloads. With only `--area`, the camera
  uses the viewer's area fit. A selected sheet without a view or area
  targets a whole-sheet overview of about 1,024 pixels on its long side.
* `--import-brazil-raster` and `--download-brazil-raster-snapshot`
  with `--view` prepare matching installed sheets after activation.
  Without a view these bulk commands only install sources.
  `--prepare-cached` continues to handle vector charts and basemaps.
* Preparation targets the requested tiles, including their guards. It
  also stores original tiles at half and quarter resolution for the same
  footprint when they reduce tile count. The overzoom floor lets several
  large magnifications share a tile level.
* The `raster-tiles` store keeps originals and versioned filtered tiles
  under one quota. Keys include the immutable generation, grid level and
  coordinates. Bump the filter version when changing its output.
  The writer uses checksummed Zstd data and atomic publication. Headless
  preparation waits for queue space and drains the writer at the end.
  A failed tile write makes the command exit unsuccessfully. Fix the
  cache path or available space and rerun with the same view.
  Interactive writes are best effort. Early shutdown, memory or disk
  pressure can leave gaps. Invalid entries are cache misses.
* Preview uses a complete filtered page immediately when available.
  On a miss it can show originals while rebuilding the missing tiles.
  It never mixes filtered and original tiles in one page. Pressing **O**
  can require a texture upload, without another projection or download.

## Moving through a raster quilt

During a pan over active raster sheets the loader samples the newest
camera at most once per 16 ms. The wait for a transfer remains separate.
A single sheet can show the unused parts of its resident edge tiles. A
quilt keeps its previous composition until its replacement is ready.
A 5% band stabilizes sheet selection near the printed-scale threshold.
The camera and pixel sampling always use the actual display scale.

**Predictive loading is on by default.** After visible work, the viewer
can decode a 256–512 pixel strip along each direction of travel or the
next quarter-octave zoom level around the cursor. It warms CPU memory
for up to four installed sheets. A new camera cancels the prediction.
Memory pressure suspends it. Use `--prefetch-nm 0` to disable prefetch.
Predicted tiles use existing disk entries but newly decoded predictions
stay in RAM until requested. Vulkan uploads happen on demand.

On zoom-in the previous page provides context while the viewer projects
the requested originals, then refines them. During a pan or reversal,
recent uploads from the same chart edition can fill uncovered margins.
The current page stays intact. Finished textures take priority over
inactive previews unless **O** selects original sampling. Speculative
extraction of neighboring Brazil snapshot sheets waits for one second
of camera rest to avoid repeatedly verifying the same archive block.

The decoded tile cache uses up to one quarter of the resident CPU budget,
capped at 128 MiB and a twelfth of the shared memory budget when present.
The renderer can retain up to 32 MiB of inactive textures within its GPU
budget. Higher priority sheets get texture space first. A lower tile can
skip its upload only when ready opaque tiles completely cover it.
Each cached KAP reader can retain up to 4 MiB of decoded row slices, and
up to 3 MiB of compressed data for small panels that need the GDAL driver.
The idle readers share the smaller of 16 MiB or one eighth of the CPU
budget. One worker owns the reader. Up to three other preparation workers
can filter independent strips. Under pressure the reader can retry without these
buffers and helpers.

## Reading sheets from a slow card

* A WGS 84 Mercator sheet opens from its header, `REF` points and row
  index. Rows are read in blocks of up to 128 KiB as tiles need them. GDAL
  reads the whole file and queries the PROJ database about 590 times to
  open the same sheet. It remains in charge of every other projection or
  datum, and takes over a sheet as soon as a row or the index is irregular.
* Saving a tile lists its shard once. The whole cache is measured 15 s
  after the first tile and again only when the bytes written since could
  exceed the disk budget or pass 32 MiB. The loader checks it from 15 s
  after startup, at most once a minute.
* The filter loops use no intrinsics. GCC vectorizes the stair-step filter,
  the test for flat areas and the opacity check for NEON and SSE2.

`raster-tile-benchmark` times a sheet without a viewer and prints a digest
of the pixels, so two builds can be compared:

```sh
cmake --build build --target raster-tile-benchmark
build/raster-tile-benchmark 4342B01.KAP
```

The table compares `e8c72ea` with this reader on two sheets of the OpenCPN
Brazil snapshot (2025-11-13). Median ms per 258 × 258 tile in one thread,
x86-64, GCC 14, Release. A footprint is the number of source pixels per
tile pixel. All digests matched.

| Step | 110801 before | after | 4342B01 before | after |
| --- | ---: | ---: | ---: | ---: |
| Reopen the sheet | 5.9 | 0.10 | 6.6 | 0.08 |
| Original, footprint 0.6 | 1.2 | 0.18 | 1.4 | 0.29 |
| Original, footprint 2 | 5.0 | 1.3 | 4.2 | 1.6 |
| Original, footprint 4 | 12.9 | 2.3 | 14.9 | 3.4 |
| Detail, footprint 0.3 | 6.5 | 2.9 | 6.6 | 3.3 |
| Detail, footprint 0.6 | 15.2 | 4.6 | 16.7 | 7.0 |
| Detail, footprint 0.9 | 6.5 | 2.0 | 7.0 | 2.6 |
| Detail, footprint 2 | 9.5 | 2.9 | 13.7 | 5.5 |
| Detail, footprint 4 | 17.3 | 4.6 | 27.9 | 9.3 |
| Detail, footprint 8 | 55.1 | 9.2 | 84.2 | 16.8 |

With 550 Brazil sheets installed and no saved tiles, one offline snapshot
at 1280 × 800 took the following. Each is a single run on four x86-64 cores
with software Vulkan, after dropping the installed files from the page
cache. The snapshots matched pixel for pixel.

| View | Wall before | after | CPU before | after |
| --- | ---: | ---: | ---: | ---: |
| Guanabara Bay | 1.53 s | 0.81 s | 3.7 s | 1.7 s |
| Coast from Santos to Rio | 2.86 s | 1.08 s | 6.6 s | 1.7 s |
| Whole country | 3.07 s | 1.21 s | 8.1 s | 1.9 s |

Installing the snapshot folder took 11.9 s before and 4.2 s after. Opening
110801 cold and drawing 12 detail tiles at a footprint of 0.6 read 2,180 KiB
from disk before and 392 KiB after. Saving 120 tiles to a store of 5,760
made about 120,000 file status calls before and 30,000 after.

These figures come from a server with fast storage. Raspberry Pi hardware
and SD cards have not been measured, nor have original Peru sheets. An
aarch64 build under QEMU matched the pixels of the previous x86-64 build
on four of the Brazil sheets, including one rotated and one polynomial.

## Motion replay

The table compares `26d7cfa` with the revised viewer on Debian 13 amd64,
AMD EPYC 9V74, Release, Mesa llvmpipe LLVM 19.1.7, four Vulkan software
threads, four preparation workers, Xvfb and a 960 × 600 window. Each
trial began offline with installed sheets, an empty projected tile store,
default prefetch, detail scaling, no relief and 1× MSAA. Three paired
runs alternated order. Timings include input handling through the return
from Vulkan presentation. They exclude panel scanout.

| Measurement | Baseline | Revised |
| --- | ---: | ---: |
| Callao zoom-in, median to requested resolution | 560 ms | 35 ms |
| Callao zoom-in, median to complete filtering | 560 ms | 123 ms |
| Callao zoom-in, p95 to complete filtering | 965 ms | 311 ms |
| Callao zoom back out, median to complete filtering | 13.7 ms | 10.2 ms |
| Callao pan, filtered before next input | 33/93 | 81/93 |
| Santos pan, filtered before next input | 82/93 | 87/93 |
| Callao rapid zoom, requested resolution before next input | 3/48 | 34/48 |
| Santos pan, median storage reads charged to viewer | 12.25 MiB | 2.31 MiB |
| Santos pan, median writes charged to viewer | 1.80 MiB | 1.13 MiB |

In a separate three-pair Callao replay of the revised viewer, switching
off prefetch increased median time to requested resolution from 28 to
117 ms and time to filtered detail from 100 to 208 ms. The effect on
panning was smaller. With prediction enabled 86/93 pans reached filtered
detail before the next input, compared with 81/93 with it disabled.

In three more paired runs with online mode enabled and the same Callao
sheet installed, median zoom-in time to the requested resolution fell
from 661 to 55 ms and full filtering took 155 ms. Filtered pages arrived
before the next pan on 75/93 inputs versus 21/93. Both builds used the
test environment's trusted certificate bundle. The replay begins after
the initial page is ready, so these measurements exclude startup and
initial network refresh time.

The main gain was time to detail. During Callao pans the first frame
at the new camera took a median 8.9 ms before and 9.2 ms after. During
rapid inward zoom it took 8.9 ms before and 13.1 ms after, with p95
increasing from 16 to 82 ms. The earlier viewer often kept drawing the
initial level throughout the burst. Showing interim originals increased
median uploads over six stepped zooms in and back from 137 to 232.
Median managed peak CPU memory rose from 80 to 89 MiB and Vulkan memory
from 45 to 57 MiB on that replay. These software Vulkan results need a
separate measurement on Raspberry Pi.

On stepped zoom frames with uploads, host raster preparation took a
median 2.9 ms before and 4.2 ms after. This covers texture admission,
allocation and staging copies. `--profile` reports `raster_prepare_ms`
averaged over **all** frames and `raster_prepare_max_ms` for the slowest
one. GPU execution and presentation are timed separately.

The Santos runs used a locally cached Brazilian snapshot block and an
uninstalled neighbor. On a fresh copy of the seed, per-file cache eviction
preceded the run. Linux `/proc/PID/io` supplied storage counters through
150 ms after the last complete page. The median logical archive reads
during these runs fell from 151 MiB to zero. With 2.5 seconds of additional
idle time, a separate pair installed the same two neighboring KAP panels
and read 199 and 38 MiB respectively from the archive. Repeated reads can
hit the OS page cache. Storage savings during movement include deferred work.

For the bitmap check, 12 adjacent 258 × 258 windows in Callao at 1.30
projected metres per pixel required 7,780 GDAL row decodes for originals
and detail together, falling to 781. RGBA hashes matched across 288
windows at six scales in Callao and Santos. Cold and prepared Vulkan
snapshots also matched byte for byte at the two interiors and two edges.

### Repeat the motion test

Use a small offline seed with Peru 2235 and Brazil 1712 installed. Keep
the local Brazil snapshot block for the neighboring-sheet test. Apply
the optional [frame trace](../tools/raster_motion_profile.patch) to both
test checkouts before building. The normal viewer does no per-frame
logging. The [replay](../tools/benchmark_raster_motion.py) sends input
through XTest, so run it on a private Xvfb display. It copies the seed
for each trial. Set `TMPDIR` to a disk-backed directory for storage tests.

```sh
git apply tools/raster_motion_profile.patch
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target chartplotter

export LP_NUM_THREADS=4
replay_raster_motion() {
    xvfb-run -a -s '-screen 0 1440x1000x24 -noreset' \
        python3 tools/benchmark_raster_motion.py "$baseline" build/chartplotter \
        --cache-dir "$seed" --repeat 3 "$@"
}
replay_raster_motion --mode step
replay_raster_motion --mode step --no-prefetch
replay_raster_motion --mode step --online
replay_raster_motion --mode burst
replay_raster_motion --mode pan
replay_raster_motion --town santos --mode pan --cold
```

Stepped zoom waits for each fully filtered view and pauses 75 ms. Burst
uses eight steps in and eight out at 95 ms intervals. Pan moves 72 pixels
per key press with a 55 ms interval in Callao and 65 ms in Santos.
Each JSON line records the first presentation of the requested camera,
the first fully covered target level, and the first complete filtered
page. A null means the next event arrived first. For the last event the
latency arrays run through final presentation. The `level_hits` and
`ready` counts keep the same pan or burst deadline on that last event.
Pool the first six step samples per trial for inward zoom. The coverage check sums tile
interiors on these unrotated single-sheet cameras and assumes the
requested level samples 0.83–1.0001 display pixels per texel.

## What changes the pixels

The original `windowSampling` switches above 1.2, 2 and 3 source pixels per
projected texel. A single tap can miss a source pixel at 80% in Callao
(1.094 source pixels per tile texel) or repeat it at 3× in Santos (0.304).
These effects were visible in settled Vulkan captures. During movement a
previous page can also look coarse while the requested level loads. The
existing four levels per doubling, one-texel guard, page budgets, overzoom
floor, calibration and Vulkan linear sampler remain in use.

* Filtered reads project shared pixel corners in strips of 32 rows. Integrate
  overlaps in source coordinates, using rectangles for aligned footprints
  and signed areas along the edges of others. Only cells on the cutline
  need polygon clipping. Split the projected PLY ring at vertex
  heights and integrate only covered parts. RGB accumulates with alpha,
  while coverage is independent of detail weight. The output stays straight
  RGBA8. At partially transparent filtered edges the shader interpolates
  premultiplied samples. Interiors still use the hardware sampler.
* The detail mode adapts [Weber et al.](https://www.mergian.de/2016/siggraphasia-dpid/)
  with a separable 1–2–1 guide of area averages. Apply RGB distance weighting
  once on final reduction. The exponent ramps from zero at a footprint of
  1.1 to 0.30 at 1.85, holds to 2.9, falls to 0.15 at 5.3–6 and fades out
  by 12. Scale uses the square root of projected source area. A lookup table interpolates
  between exponents spaced by 0.01.
* Enlargement blends in between 1.25× and 2× at tile scale. Reconstruct
  a 3× grid. Trace each step along both axes. If two straight runs meet
  at a square corner or a stroke ends, limit the corner adjustment.
  Longer diagonals spread their correction along the row or column.
  Apply a 5×5 separable tent kernel with weights 1, 2, 3, 2, 1 per axis.
  Restore contrast about the local midpoint within the channel extrema.
  Five saved rows make the result independent of traversal direction.
  Skip the tent on a straight run through all five taps to avoid
  alternating light and dark edges along the sides of long strokes.
* Keep the source centers, the original alpha and narrow gaps. Four
  passes on non-touching blocks use an 8-connected dark and 4-connected
  light simple-point test. The tent pass keeps the resulting classes.
  A six-source-pixel margin and absolute block phase align adjacent reads.
  Uniform opaque footprints bypass area integration if the anchored
  center agrees.
* Reconstruction is bounded at 1,048,576 enlarged pixels per strip.
  Discontinuous projections and steps above 16 source pixels per axis
  skip refinement. Cutlines retain fractional coverage.

## Lettering and contour checks

Compare the default at `f6c736a` with its original and directional options
and the new default. Use six 384 × 384 source patches per sheet at 3×.
In the 1,152 × 1,152 Vulkan images, match regions at projected source
centers. Exclude components touching a six-pixel source margin. Dark
means every RGB channel is below 128. Counts include overlapping views.
A merge counts the source regions involved.

| Rendering | Dark regions matched | Splits | In merges | Dark centers changing class |
| --- | ---: | ---: | ---: | ---: |
| Original | 4,213 | 0 | 2 | 0 |
| Previous BBN directional | 4,213 | 0 | 2 | 0 |
| xBRZ | 4,213 | 6 | 4 | 121 |
| Tuned BBN detail | 4,213 | 0 | 2 | 0 |

The tuned filter matched all 698 background regions. Two dark regions
still joined in Guanabara as they did with original sampling. In 17
additional 6× to 14× views, eight projected source centers changed
class with xBRZ and zero with tuned detail. Those views include six
upright-camera vertical labels and three large-type views rotated 90°.
These checks measure connectivity and threshold changes. They miss
color-only changes and cannot establish legibility. Some curves look
more angular when stroke ends retain their shape.

Compare the black mask of each rendered crop to the matching unfiltered
view. Count both gained and lost dark pixels, then divide by the original
dark pixel count. Origins are measured from the upper left. A perfectly
blocky copy would score zero. This check quantifies shape changes and
penalizes deliberate smoothing as well as unwanted rounding.

| View and crop (x, y, width, height) | xBRZ | Earlier BBN | Tuned BBN |
| --- | ---: | ---: | ---: |
| `farol` vertical F at 16× (95, 1132, 323, 210) | 7.59% | 4.01% | 3.85% |
| `piacaguera` vertical italic at 9× (105, 39, 252, 1741) | 21.78% | 18.99% | 18.55% |
| `fullplaya` vertical beach name at 10× (82, 78, 308, 1687) | 15.18% | 12.69% | 13.30% |
| `callao` rotated LL at 6× (100, 640, 300, 369) | 3.74% | 3.48% | 3.49% |
| `sound` small digits at 10× (111, 228, 307, 367) | 15.75% | 13.45% | 13.78% |

The earlier BBN filter stayed closer to the sampled mask in several
crops. The tuned version keeps square terminals and smooths sloping
runs. Inspect both edges and gaps when comparing the results.

Across four sheets and six scales from 1/6× through 3×, compare four
independent 258 × 258 tiles including guards against one 514 × 514
read. All 25,560,576 channels matched.

## Timing and storage

Debian 13 amd64 Release builds on a Xeon Platinum 8573C, Mesa llvmpipe
LLVM 19.1.7 with four threads, headless Vulkan. Use eight offline views
at 6× to 12× and five runs per condition in rotating order. Each run is
a fresh process. Clear only the projected tiles between groups. Retain
installed sources and the OS page cache. Time columns show pooled
medians over 40 samples in each row.

| Run | Summed worker elapsed ms | Last presentation ms | Process wall ms | Mean tile KiB/view |
| --- | ---: | ---: | ---: | ---: |
| xBRZ cold | 100.42 | 235.50 | 406.35 | 9.52 |
| xBRZ reopen | 84.51 | 212.62 | 380.26 | 9.52 |
| Tuned cold | 97.61 | 226.22 | 397.21 | 58.22 |
| Tuned reopen | 7.66 | 169.51 | 330.73 | 58.46 |
| Headless preparation | 89.83 | — | 201.49 | 60.39 |
| Tuned after preparation | 7.41 | 176.49 | 355.50 | 60.39 |

Storage includes compressed file sizes and excludes filesystem
overhead. The eight prepared views totalled 483.1 KiB versus 76.1 KiB
for the original-only cache on main. Interactive shutdown sometimes
skipped the last write. Headless preparation completed all eight sets.
All cold, reopened and prepared tuned snapshots matched byte for byte
for each camera.

Last presentation is elapsed time from a process startup timer through
the last `vkQueuePresentKHR` return of a one-frame snapshot run. It
includes startup and any preview frames. Process wall time also includes
PNG capture and shutdown. Worker time is the application's `--profile`
sum of elapsed times across completed jobs. It can exceed wall time.

The prepared path cut median time to final presentation by 17% versus
a warm xBRZ reopen. Both tuned repeat paths read the same filtered
cache format. The small differences between those paths and between
the two cold timings can reflect host load. Preparing first moves work
out of the viewer and costs extra time if a view is only opened once.

In separate 60-frame runs, three per view, median raster uploads fell
from 12 to 6. The median of reported mean CPU frame times was 7.20 ms
with xBRZ and 7.26 ms with the tuned filter. These runs include startup
frames. The benefit is earlier availability of the finished page.
The software renderer gives no evidence of a sustained FPS gain.
Hardware GPU and Raspberry Pi results remain unmeasured.

## Reproduce

Use the [pinned Brazil snapshot](https://github.com/chartcatalogs/br_rnc_archive/releases/tag/2025-11-13)
and [Peru catalog](https://www.dhn.mil.pe/portal/cartas-raster).
The [camera list](raster-views.csv) includes timing, visual and
connectivity cases. Use a separate test cache containing the same
installed sheets for each condition. Zoom is horizontal output pixels
per native KAP pixel before camera rotation.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure

# Capture the filtered and original views using the same camera.
tail -n +2 docs/raster-views.csv |
while IFS=, read -r name provider cell west south east north size rotation zoom timing
do
    box="$west,$south,$east,$north"
    set -- --offline --chart-provider "$provider" --chart-cell "$provider:$cell" \
        --area "$box" --view "$box" --size "$size" --rotation "$rotation" \
        --tilt 0 --no-relief --prefetch-nm 0 --msaa 1 --profile
    build/chartplotter "$@" --prepare-only
    build/chartplotter "$@" --frames 1 --snapshot "$name.png"
    build/chartplotter "$@" --frames 1 --raster-scaling original --snapshot "$name-original.png"
done
```
