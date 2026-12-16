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
tilt and filter as the viewer. A headless run needs no Vulkan device.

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
* Preparation targets the requested tiles, including their guards.
  Precomputing every level of every chart would increase ingest time and
  storage. Panning and zooming fill gaps on demand. The overzoom floor
  lets several large magnifications share a tile level.
* The `raster-tiles` store keeps originals and versioned filtered tiles
  under one quota. Keys include the immutable generation, grid level and
  coordinates. Bump the filter version when changing its output.
  The writer uses checksummed Zstd data and atomic publication. Headless
  preparation waits for queue space and drains the writer at the end.
  Interactive writes are best effort. Early shutdown, memory or disk
  pressure can leave gaps. Invalid entries are cache misses.
* Preview uses a complete filtered page immediately when available.
  On a miss it can show originals while rebuilding the missing tiles.
  It never mixes filtered and original tiles in one page. Pressing **O**
  can require a texture upload, without another projection or download.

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
  and polygon clipping otherwise. Split the projected PLY ring at vertex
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
* Keep the source centers, the original alpha and narrow gaps. Four
  passes on non-touching blocks use an 8-connected dark and 4-connected
  light simple-point test. The tent pass keeps the resulting classes.
  A six-source-pixel margin and absolute block phase align adjacent reads.
  Uniform opaque footprints spanning at most 2×2 reconstructed samples
  bypass area integration if the anchored center agrees.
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

Across four sheets and six scales from 1/6× through 3×, compare four
independent 258 × 258 tiles including guards against one 514 × 514
read. All 25,560,576 channels matched.

## Timing and storage

Debian 13 amd64 Release builds on a Xeon Platinum 8573C, Mesa llvmpipe
LLVM 19.1.7 with four threads, headless Vulkan. Use eight offline views
at 6× to 12× and five runs per condition in rotating order. Each run is
a fresh process. Clear only the projected tiles between groups. Retain
installed sources and the OS page cache. Time columns show pooled medians over 40 samples in each row.

| Run | Summed worker elapsed ms | Last presentation ms | Process wall ms | Mean tile KiB/view |
| --- | ---: | ---: | ---: | ---: |
| xBRZ cold | 109.82 | 257.33 | 469.47 | 9.52 |
| xBRZ reopen | 98.11 | 256.62 | 448.35 | 9.52 |
| Tuned cold | 114.21 | 269.82 | 468.31 | 67.70 |
| Tuned reopen | 8.13 | 193.95 | 389.53 | 67.70 |
| Headless preparation | 99.45 | — | 230.38 | 69.46 |
| Tuned after preparation | 8.07 | 191.82 | 423.41 | 69.46 |

Storage includes compressed file sizes and excludes filesystem
overhead. The eight prepared views totalled 555.6 KiB versus 76.1 KiB
for the original-only cache on main. Interactive shutdown sometimes
skipped the last write. Headless preparation completed all eight sets.
All cold, reopened and prepared tuned snapshots matched byte for byte
for each camera.

Last presentation is elapsed time from a process startup timer through
the last `vkQueuePresentKHR` return of a one-frame snapshot run. It
includes startup and any preview frames. Process wall time also includes
PNG capture and shutdown. Worker time comes from the application's
`--profile` sum across completed jobs. It measures elapsed work across jobs and can exceed wall time. The prepared path cut median time to the final presentation by
25% versus reopening with xBRZ. Cold presentation took 5% longer.

In separate 60-frame runs, three per view, median raster uploads fell
from 12 to 6. The median of reported mean frame times was 7.97 ms with
xBRZ and 8.22 ms with the tuned filter. These runs include startup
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
