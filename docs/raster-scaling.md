# Brazil and Peru raster scaling

The viewer and library default to `xbrz` for Brazil and Peru. Use
`--raster-scaling original` to disable filtering for the session.
Smoothing can change the apparent contact between a sounding and a
contour. No filter adds surveyed detail. Press **O** in any filtered mode
to check the original, then press it again to return. The switch uses
the same chart, camera and source generation.
It needs no network or CPU reprojection. Textures may need uploading.

| `--raster-scaling` | Reduction | Enlargement |
| --- | --- | --- |
| `original` | Existing regular grid of 1 to 4 taps per axis | Original palette sampling |
| `smooth` | Fractional area | Area plus directional 3× smoothing |
| `detail` | Fractional area with scale-dependent detail weighting | Same as smooth |
| `xbrz` (default) | Same as detail | Tuned 3× xBRZ with bilinear projection |

In C++, `ChartMeshRequest::rasterScaling` defaults to `chart::RasterScaling::xbrz`.
Set `sources.meshRequest.rasterScaling = chart::RasterScaling::original;`
on a `ChartSources` instance to request only the original pages.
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
* The detail and xbrz modes adapt [Weber et al.](https://www.mergian.de/2016/siggraphasia-dpid/)
  with a separable 1–2–1 guide of area averages. Apply RGB distance weighting
  once on final reduction. The exponent ramps from zero at a footprint of
  1.1 to 0.30 at 1.85, holds to 2.9, falls to 0.15 at 5.3–6 and fades out
  by 12. Scale uses the square root of projected source area. The study
  found about twice the mixed-pixel darkness at one sixth with exponent 1.
  For two million weights the median of five runs was 47.7 ms with pow and
  22.0 ms with rounded, unit-clamped distance and interpolation between
  exponents spaced by 0.01.
* Enlargement blends in from 1.25× through 2× at the tile scale. For
  `xbrz`, reconstruct a 3× patch in cancellable slices of 16 input rows
  and sample it bilinearly at projected texel centers. A shared source
  origin and six-pixel margin keep sampling aligned across pages. Fall
  back to fractional area for cutlines and transparent edges. Unbuffered
  ARGB avoids the 64 MiB color table and gave the same three study crops
  as the buffered path.
* For `smooth` and `detail`, a three-pixel run on each side of a stair
  step estimates its direction.
  Spread the correction along the row or column of the 3× block, including
  on curves, strokes of digits and colored symbols. Soften remaining steps
  where both axes vary. Never replace a source center in the enlarged grid.
  Use the original ink near centers during projection to limit changes under
  the second, bilinear filter. This lets the edges of a diagonal contact
  change without freezing all four pixels around it.
  Four passes over non-touching blocks use an 8-connected dark and
  4-connected light simple-point test. Dark means all RGB channels below
  128. The last smoothing pass preserves those classes. The six-pixel
  source margin covers run detection, dependencies between passes and
  the last smoothing pass.
* An extra output cell supplies the reduction guide. Storage is capped
  at 4,194,304 indexed samples and 1,048,576 enlarged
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
  level reduction. Reopening a process recomputes the selected filter.

## Enlarged lettering and contours

The directional filter at `4ea96ad` left visible steps on the edges of
letters and contours. Compare each implementation with the tuned xBRZ
CPU image in the supplied study, using the same 568 × 324 center crops
from 768 × 480 Vulkan readbacks. Mean absolute RGB differences
are in code values per channel. Smaller values here mean closer agreement
with that particular appearance. They do not measure chart accuracy.

| Crop | Original viewer | Directional filter | xBRZ in BBN |
| --- | ---: | ---: | ---: |
| Santos 3× | 3.843 | 0.770 | 0.0166 |
| Callao 3× | 3.541 | 0.819 | 0.0175 |
| Ancón 2.5× | 2.874 | 0.669 | 0.0165 |

The matching study baseline and unmodified Vulkan captures differed by
0.011 or less in mean absolute RGB. In the three xBRZ comparisons,
every channel differed from the study by at most one code value out
of 255. For each of four panels at six scales, compare four
258-square tiles including guards with one 514-square read. All 25,560,576
channel values matched exactly.

### Small marks

Check each 384 × 384 source patch at 3× before projection and after
display. Use eight-connected dark pixels with all channels below 128 and
a four-connected background. Match regions at projected source centers,
excluding components touching a six-pixel crop margin. Counts cover 24
crops, including overlapping views. A merge counts the regions involved.

| Stage | Dark regions matched | Dark splits | Dark regions in merges | Dark centers losing the dark class |
| --- | ---: | ---: | ---: | ---: |
| Original Vulkan | 4,213 | 0 | 2 | 0 |
| Directional Vulkan | 4,213 | 0 | 2 | 0 |
| xBRZ before projection | 4,213 | 13 | 2 | 0 |
| xBRZ Vulkan | 4,213 | 6 | 4 | 121 |

The original and directional views matched all 698 background regions.
The final xBRZ image matched 695, with 225 involved in merges. Blending
the final xBRZ and original displays at 25%, 40% and 75% left two, two
and five dark splits. A weaker blend alone cannot guarantee connectivity.
Simple-point checks alone in an earlier prototype left nine dark splits
after projection. The directional filter also protects centers.

At Santos (4763, 4585) the tuned filter opens a small gap between the
2 and a contour. The directional option keeps the contact. At Guanabara
(3952, 5441) two regions join at the threshold even in the original.
The xBRZ check also flagged the digits near (3666, 5744) crossed by
a magenta line. Thresholds miss color-only changes. Other alignments,
rotation, tilt and reduction can change the apparent shape or darkness of
small marks. Use **O** to verify a mark or select `--raster-scaling original`.

## Timing and storage

The baseline was unmodified main `472914d` after the intervening OSEA
changes since `2f20c67`. Compare the same offline views with the original
and xbrz modes. Use horizontal display pixels per native KAP pixel for
zoom. These are north-up 768 × 480 captures at zero tilt and 1× MSAA.

| Panel | Longitude | Latitude | Zoom | Level | Cold usable ms, baseline / xBRZ | xBRZ settled ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 150101.KAP | -43.16821671 | -22.89359429 | 0.5 | 56 | 395 / 310 | 678 |
| 171202.KAP | -46.33997941 | -23.91908369 | 3 | 74 | 234 / 200 | 296 |
| PE_223501.KAP | -77.16136693 | -12.04595575 | 3 | 74 | 211 / 282 | 383 |
| 223101.KAP | -77.19409706 | -11.76601987 | 2.5 | 73 | 240 / 208 | 311 |

Measurements used Debian 13 amd64, Xeon Platinum 8573C, GDAL 3.10.3,
Mesa lavapipe 25.0.7 with LLVM 19.1.7 and four software rasterizer threads. A
headless SDL surface adapter used VK_EXT_headless_surface. Tests used
`3e88dfa`, including the GPL license and lake bed shading changes on
main through `fde5854`. All 44 original-mode shots matched the baseline
byte for byte. Shared host timings vary between runs. Arm64 CI tests
packaging and behavior.
Physical Pi 4 and 5 testing remains open.

Medians cover three starts each at the four views above, Callao 80%,
Santos 33.3% and 1.55×, and Ancón 16.7%. Cold removes projected files
while retaining installed KAP data. Warm restarts the process with those
files present. Worker time sums completed jobs. Presentation time starts
at adapter initialization and includes readback. Usable requires a frame
matching either the original or the target. Settled requires the target.
The separate 60-frame runs use the viewer's CPU frame profile. The
Vulkan column reports managed allocations on the software driver.

| Metric | Baseline | xBRZ |
| --- | ---: | ---: |
| Cold worker / usable / settled, ms | 103 / 311 / 311 | 270 / 286 / 447 |
| Warm worker / usable / settled, ms | 8 / 174 / 174 | 225 / 183 / 412 |
| Median of frame p50 / p95, ms | 3.15 / 5.57 | 3.20 / 7.50 |
| Peak RSS, MiB | 122.4 | 135.2 |
| Managed CPU / Vulkan peaks, MiB | 7.52 / 12.67 | 9.33 / 20.52 |

A 1280 × 800 Santos pressure test at 1.55× on the revised upload path
kept all 28 tiles at level 70. With 24 or 28 MiB managed GPU memory the
frame matched the complete original. At 32 and 48 MiB it matched the
complete filtered frame. These limits depend on the driver and viewport.

At one sixth in Ancón the xbrz mode took 1.71 s to settle cold. A
five-frame pan with quarter-pixel steps reduced the mean absolute RGB
second difference by 44% at Santos 3× and 45% at Ancón 2.5×. It rose by
3% at Santos one third and 6% at Ancón one sixth. Fine marks at those
scales can still vary in darkness. Aligning the first and last images
by one pixel left a maximum difference of one code value in all seven
tests. The 4.2× and 7× Ancón views both used level 74.

With all writes complete the eight independent caches contained 102 original
tiles, 827,741 bytes logical and 1,044,480 bytes allocated (1.26×) in either
mode. Early shutdown can skip pending writes. xBRZ added zero filtered
files or bytes on restart. These are file sizes, excluding inventory,
readbacks and filesystem journaling. Across 36 study tiles at 3×, Zstd level
1 including a 152-byte header averaged 2.76 KiB original and 16.63 KiB
with xBRZ. Mean construction time per 258 × 258 tile rose from 2.57 to
10.35 ms. Keeping those larger tiles in memory limits SD card writes.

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

The [xBRZ 1.8 benchmark](https://github.com/atheros/xbrzscale/tree/a2d8dce723e8fab548bf8460b46eeebfc64abca6/xbrz)
used luminance weight, equal color tolerance, center direction bias,
dominant direction threshold and steep direction threshold in that order.

| Parameters | Development, full strength | Validation, 25% | 40% | 75% | 100% |
| --- | ---: | ---: | ---: | ---: | ---: |
| Defaults (1, 30, 4, 3.6, 2.2) | 10.724 | 8.662 | 8.584 | 8.399 | 8.268 |
| Study (1, 60, 6, 2.5, 4) | 10.486 | 8.653 | 8.569 | 8.372 | 8.232 |

Use the study parameters at full enlargement for their visual match. The
validation gain was only 0.44% and Ancón worsened from 7.967 to 8.047.
[PR 121](https://github.com/bareboat-necessities/bbn-chartplotter/pull/121)
changed BBN to GPL-3.0-or-later separately. The package includes
`COPYING.xbrz` and [the upstream notice and revision](../src/third_party/xbrz/NOTICE.md).
The combined binary uses GPL version 3. The upstream exceptions name
specific applications and do not include BBN.

## Reproduce

Use the [pinned Brazil snapshot](https://github.com/chartcatalogs/br_rnc_archive/releases/tag/2025-11-13)
and [Peru catalog](https://www.dhn.mil.pe/portal/cartas-raster).
Run with installed charts and the same cache path. Omit the scaling
argument on the unmodified baseline. On the current viewer, compare the
default against `--raster-scaling original`. Use the validation layer and
a Vulkan display for the interactive render tests.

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
    --snapshot santos.png
```
