# Brazil and Peru raster scaling

The viewer and library default to `original`. Smoothing can change the apparent
contact between a sounding and a contour. No filter adds surveyed detail.
Use **O** in either filtered mode to check the original, then press it again
to return. The switch uses the same chart, camera and source generation.
It needs no network or CPU reprojection. Textures may need uploading.

| `--raster-scaling` | Reduction | Enlargement |
| --- | --- | --- |
| `original` | Existing regular grid of 1 to 4 taps per axis | Original palette sampling |
| `smooth` | Fractional area | Area plus directional 3× smoothing |
| `detail` | Fractional area with scale-dependent detail weighting | Same as smooth |

In C++, set `ChartSources::meshRequest.rasterScaling` to
`chart::RasterScaling::smooth` or `chart::RasterScaling::detail`.
Call `Renderer::showOriginalRaster(true)` to select original pages and
`showOriginalRaster(false)` to resume filtering. Direct callers can pass
the mode after the stop token to `BsbChart::readWindow`. Its default path
preserves the single-tap palette guarantee. A filtered read can return an
empty optional for an unsupported projection or scale. The viewer keeps
the original page in that case.

## What changes the pixels

The old `windowSampling` switches above 1.2, 2 and 3 source pixels per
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
  by 12. Scale uses the square root of projected source area. The study
  found about twice the mixed-pixel darkness at one sixth with exponent 1.
  For two million weights the median of five runs was 47.7 ms with pow and
  22.0 ms with rounded, unit-clamped distance and interpolation between
  exponents spaced by 0.01.
* Enlargement blends in from 1.25× through 2× at the tile scale. A
  three-pixel run on each side of a stair step estimates its direction.
  Spread the correction along the row or column of the 3× block, including
  on curves, strokes of digits and colored symbols. Soften remaining steps
  where both axes vary. Never replace a source center in the enlarged grid.
  Use the original ink near centers during projection to limit changes under
  the second, bilinear filter. This lets the edges of a diagonal contact
  change without freezing all four pixels around it.
* Four passes over non-touching blocks use an 8-connected dark and
  4-connected light simple-point test. Dark means all RGB channels below
  128. The last smoothing pass preserves those classes. The six-pixel
  source margin covers run detection, dependencies between passes and
  the last smoothing pass. An extra output cell supplies the reduction guide.
  Storage is capped at 4,194,304 indexed samples and 1,048,576 enlarged
  pixels per strip. Discontinuous projections and steps above 16 source
  pixels per axis skip refinement.
* The background loader publishes an initial original view, then reuses
  installed sources offline. During movement the last usable page remains
  available while the visible replacement is prepared. Stop checks cover
  projection, decoding, reconstruction, filtering and page assembly.
  Filtered sets activate as a unit. The existing resource manager and
  projected cache account for both sets. Keys include the source generation,
  grid level, coordinates and a version per filter with fixed settings.
  Bump that version when changing coefficients. Only original tiles go to
  disk. A tight budget can suppress enhancement without forcing an extra
  level reduction. Reopening a process recomputes the optional filter.

## Enlarged lettering and contours

The first implementation at `8705fde` left visible steps on the edges of
letters and contours. Compare the newer directional filter with the tuned
xBRZ CPU image in the supplied study, using the same 568 × 324 center
crops from 768 × 480 Vulkan readbacks. Mean absolute RGB differences
are in code values per channel. Smaller values here mean closer agreement
with that particular appearance. They do not measure chart accuracy.

| Crop | Original viewer | First filter | Directional filter |
| --- | ---: | ---: | ---: |
| Santos 3× | 3.843 | 1.983 | 0.770 |
| Callao 3× | 3.541 | 1.585 | 0.819 |
| Ancón 2.5× | 2.874 | 1.217 | 0.669 |

The matching study baseline and unmodified Vulkan captures differed by
0.011 or less. For each of four panels at six scales, compare four
258-square tiles including guards with one 514-square read. All 25,560,576
channel values matched exactly.

## Timing and storage

The baseline was unmodified main `472914d` after the intervening OSEA
changes since `2f20c67`. Compare the same offline views with the original
and detail modes. Use horizontal display pixels per native KAP pixel for
zoom. These are north-up 768 × 480 captures at zero tilt and 1× MSAA.

| Panel | Longitude | Latitude | Zoom | Level | Cold usable ms, baseline / detail | Detail settled ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 150101.KAP | -43.16821671 | -22.89359429 | 0.5 | 56 | 297 / 305 | 648 |
| 171202.KAP | -46.33997941 | -23.91908369 | 3 | 74 | 198 / 241 | 366 |
| PE_223501.KAP | -77.16136693 | -12.04595575 | 3 | 74 | 204 / 227 | 340 |
| 223101.KAP | -77.19409706 | -11.76601987 | 2.5 | 73 | 221 / 189 | 335 |

Measurements used Debian 13 amd64, Xeon Platinum 8573C, GDAL 3.10.3,
Mesa lavapipe with LLVM 19.1.7 and four software rasterizer threads. A
headless SDL surface adapter used VK_EXT_headless_surface. Timing used
`93e830e` before the directional filter, mixed-scale and GPU pressure fixes. These numbers do not
predict Raspberry Pi performance. Arm64 CI tests packaging and behavior.
Physical Pi 4 and 5 testing remains open.

Medians cover three starts each at the four views above, Callao 80%,
Santos 33.3% and 1.55×, and Ancón 16.7%. Cold removes projected files
while retaining installed KAP data. Warm restarts the process with those
files present. Worker time sums completed jobs. Presentation time starts
at adapter initialization and includes readback. Usable requires a frame
matching either the original or the target. Settled requires the target.
The separate 60-frame runs use the viewer's CPU frame profile.

| Metric | Baseline | Detail |
| --- | ---: | ---: |
| Cold worker / usable / settled, ms | 82 / 237 / 237 | 253 / 258 / 403 |
| Warm worker / usable / settled, ms | 8 / 181 / 181 | 259 / 195 / 428 |
| Median of frame p50 / p95, ms | 3.21 / 5.17 | 3.27 / 6.98 |
| Peak RSS, MiB | 122.9 | 135.4 |
| Managed CPU / Vulkan peaks, MiB | 7.52 / 12.67 | 9.33 / 20.52 |

A 1280 × 800 Santos pressure test at 1.55× on the revised upload path
kept all 28 tiles at level 70. With 24 or 28 MiB managed GPU memory the
frame matched the complete original. At 32 and 48 MiB it matched the
complete filtered frame. These limits depend on the driver and viewport.

At one sixth in Ancón the detail view took 1.41 s to settle cold. A
separate 512 × 320 interactive Santos replay with readbacks zoomed from
0.25× through 4.76× and back with six pans, two O presses and a 32-event
burst. CPU frame p50 / p95 was 3.82 / 18.58 ms before and 2.84 / 19.92 ms
with detail. A single replay is sensitive to host scheduling. The original
switch presented after 5.8 ms. The 4.2× and 7× Ancón views both used level 74.

With all writes complete the eight independent caches contained 102 original
tiles, 827,741 bytes logical and 1,044,480 bytes allocated (1.26×) in either
mode. Early shutdown can skip pending writes. Detail added zero filtered
files or bytes on restart. These are file sizes, excluding inventory,
readbacks and filesystem journaling. Across 36 study tiles at 3×, Zstd level
1 including a 152-byte header averaged 2.76 KiB original and 10.45 KiB
with the first filter. The study's xBRZ averaged 16.63 KiB.

### Alternatives

A C++20 ingest prototype accumulated unrounded channel sums from 128-row
strips of the four opaque panels. A single pass wrote all three unenhanced
levels to 256-square tiled RGBA TIFFs with Zstd level 1. Compare a 256-square
area-filtered region from each source with the corresponding nearest finer
overview at the same 0.35-pixel offset. Use the median of five warm reads
per sheet and then the median across sheets. This isolates source I/O and
filtering from projection and display.

| Level | Footprint | Direct / residual ms | Mean absolute RGB error |
| --- | ---: | ---: | ---: |
| ½ | 2.4 | 4.65 / 2.99 | 0.51 |
| ¼ | 5.3 | 23.78 / 3.78 | 1.32 |
| ⅛ | 10.1 | 57.53 / 4.57 | 1.68 |

Building all levels took 2.90 s and added 13.45 MiB to 10.74 MiB of
originals. Process output was 13.48 MiB. The error reached 5.04 in
Guanabara. The faster wide views cost detail and more storage than the
source itself. Keep direct reduction and avoid ingest writes pending Pi data.

For enlargement, decimate 24 source crops by keeping each 3×3 center and
score the inner 348×348 pixels after reconstruction. Use Guanabara and
Callao for development, Santos and Ancón for validation. The supplied
study scored clamped cubic 10.937, MMPX 2× 10.134 and selected
[contour stencils](https://www.ipol.im/pub/art/2011/g_iics/) 9.789 on
validation. In a separate rerun with integer crop origins, nearest scored
8.795, MMPX 2× followed by bilinear 10.112 and clamped cubic 10.927.
The directional filter scored 8.764, 8.748, 8.706 and 8.678 at 25%, 40%,
75% and 100% against nearest. The earlier corner filter scored 8.426 at
100%. The new filter trades some reconstruction accuracy on this synthetic
decimation task for smoother displayed lines. Neither score tests whether
a tiny mark keeps its meaning.

A separate [xBRZ benchmark at a2d8dce](https://github.com/atheros/xbrzscale/tree/a2d8dce723e8fab548bf8460b46eeebfc64abca6/xbrz)
scored 8.268 for defaults (1, 30, 4, 3.6, 2.2) and 8.232 for the study
candidate (1, 60, 6, 2.5, 4). The latter worsened Ancón from 7.967 to
8.047. The headers cite GPL v3 and name specific linking exceptions
that do not include BBN. [PR 121](https://github.com/bareboat-necessities/bbn-chartplotter/pull/121)
was still open at evaluation. No xBRZ code, dependency or license change
is part of this implementation.

Simple-point checks alone preserved the intermediate mask but still left
nine split dark regions after projection and display. Mixing that first
result with the original at 25%, 40% and 75% left one, three and seven.
With the directional filter and protected centers, 24 actual 3× Vulkan views matched
4,213 dark and 698 light regions. Both baseline and detail had zero splits,
no center class changes and two dark regions involved in one merge near
Guanabara (3952, 5441). The Santos 2 at (4763, 4585) kept the original
contact. Counts exclude regions touching the six-pixel crop margin.
Thresholds miss color-only changes. Other alignments, rotation, tilt and
reduction can still change the apparent shape or darkness of small marks.

## Reproduce

Use the [pinned Brazil snapshot](https://github.com/chartcatalogs/br_rnc_archive/releases/tag/2025-11-13)
and [Peru catalog](https://www.dhn.mil.pe/portal/cartas-raster).
Run with installed charts and the same cache path. Omit the scaling
argument on the baseline. Use the validation layer and a Vulkan display
for the interactive render tests.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
for shader in build/shaders/*.spv
do
    spirv-val --target-env vulkan1.0 "$shader"
done
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
    xvfb-run -a build/relief-render-tests
cpack --config build/CPackConfig.cmake
box=-46.34157599699246,-23.91999585580782,-46.33838282300753,-23.918171517751098
build/chartplotter --offline --chart-provider brasil --chart-cell brasil:1712 \
    --area "$box" --view "$box" --size 768x480 --rotation 0 --tilt 0 \
    --no-relief --prefetch-nm 0 --msaa 1 --profile --frames 1 \
    --raster-scaling detail --snapshot santos.png
```
