# Local planar elevation bake

The published GEBCO 2026 elevation raster contains 3,732,480,000 cells on a regular 15-arc-second grid. The survey observations behind that grid are geographically sparse in places. GEBCO fills the published grid with a combination of measured and estimated elevations. [GEBCO grid and compilation methods](https://www.gebco.net/data-products-gridded-bathymetry-data/gebco2026-grid)

Worldwide normalization filters dense provider data onto canonical 33 × 33 CDLOD heightfields with a one-sample halo. It records geometric error for selection and keeps every normalized elevation sample in the lossless Zstandard payload. The plane omission experiments start from the original published raster and preserve the source file.

## Published methods and the acceptance rule

Chen and Tobler used recursive quadrant subdivision to fit simple surfaces to gridded digital elevation. Their comparison of accuracy, fit cost and representation size motivates testing the encoded size of each bounded block. They compared broader surface families. Here, an eligible block must agree with one affine plane, and failed blocks retain exact samples or subdivide. [Quadtree Representations of Digital Terrain](https://cartogis.org/docs/proceedings/archive/auto-carto-london-vol-1/pdf/quadtree-representations-of-digital-terrain.pdf)

Schroeder, Zarge and Lorensen evaluate a vertex against a locally fitted plane and treat feature edges separately. On elevation rasters, using vertical error in metres keeps the bound interpretable even on steep slopes. Keeping the perimeter and material boundaries exact, then limiting changes in first differences, also protects edges that a height test alone can miss. [Decimation of Triangle Meshes](https://www.cs.columbia.edu/~allen/PHOTOPAPERS/Schroeder-etal-sg92.pdf)

Feng, Taguchi and Kamat combine adjacent groups in organized grids when the fitted plane's mean squared error stays within a threshold. Holzer and colleagues use integral images to compute local covariance efficiently. The planar bake uses the regular grid to compute least-squares coefficients from the sums of height, horizontal coordinate times height, and vertical coordinate times height. If the best-fit plane's RMS error already exceeds the allowable pointwise error, a fit can be rejected early. Accepting a candidate still requires checking the maximum residual, since a small average can hide an isolated feature. [Fast Plane Extraction in Organized Point Clouds](https://simbaforrest.github.io/papers/2014.icra.FengTaguchiKamat.finalsubmission.pdf) · [Integral images for organized surface normals](https://islab.ulsan.ac.kr/files/announcement/411/Adaptive%20Neighborhood%20Selection%20for%20Real-Time%20Surface%20Normal.pdf)

## Plane blocks

The ingest experiment fits one least-squares plane to each candidate block of a regular elevation raster. It compares a horizontal plane with one elevation coefficient and an affine plane with independent east and south gradients. Fits use dyadic blocks from four to 64 sample intervals per side. Each fit must satisfy a height residual bound at every source knot, then satisfy a separate first-difference bound in both axes after integer reconstruction and restoration of the block perimeter. Failed blocks split into smaller candidates, with exact dense storage where the minimum block fails.

The payload carries the chosen block tree, one or three float32 plane coefficients per accepted block, and the remaining int16 elevations in row-major order. The decoder reconstructs the same regular lattice used by CDLOD. Every block perimeter is exact. Blocks containing both land and water or any NoData samples can subdivide, and accepted blocks have a single valid material throughout. Validation independently checks every sample after decoding, including the raster perimeter, NoData holes and all source samples next to a land–water or NoData boundary. The experiment operates on nominal GEBCO signed elevations and a synthetic validity mask. A production provider can supply authoritative material and validity masks separately from its elevation values.

## Native GEBCO measurements

The four 257 × 257 crops each contain 66,049 samples. The dense payload is 132,099 bytes including its format tag. The table compares both fits at a 5 m height bound and a separate 2 m per sampled interval first-difference bound. These are bake-space bounds before projection, nonlinear height limiting or vertical exaggeration. Zstd figures use level three for both payloads and include the tree and coefficients in the planar results.

| Native GEBCO crop | Plane | Exact points retained | Payload bytes | Dense → planar Zstd bytes | Decoded maximum / RMS error | First-difference maximum |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Pacific abyssal floor | Horizontal | 64,132 | 130,285 | 62,667 → 62,917 | 2 / 0.178 m | 2 m/sample |
| Pacific abyssal floor | Affine | 37,998 | 113,349 | 62,667 → 71,945 | 4 / 0.578 m | 2 m/sample |
| Pacific seamount | Horizontal | 63,952 | 129,781 | 74,244 → 74,928 | 2 / 0.192 m | 2 m/sample |
| Pacific seamount | Affine | 49,230 | 119,585 | 74,244 → 80,144 | 3 / 0.440 m | 2 m/sample |
| Hawaii coastline | Both | 66,049 | 132,099 | 113,762 → 113,762 | 0 / 0 m | 0 m/sample |
| Mauna Loa | Both | 66,049 | 132,099 | 110,940 → 110,940 | 0 / 0 m | 0 m/sample |

The affine fit omitted 42.5% of explicit points in the abyssal crop and 25.5% in the seamount crop. The two rugged land–water crops stayed dense. At 2 m height and 1 m first difference, the affine fit omitted 10,197 and 7,100 points in the ocean crops. Its compressed payloads were 70,538 and 79,808 bytes respectively. Dense Zstd had the smallest compressed representation on all four native crops. A dispatch decision based on final compressed size would select dense coding in these cases.

The synthetic horizontal and tilted planes each reconstructed with zero error from 2,545 exact points and 16 affine blocks. A horizontal-only fit left all points of the tilted plane exact. On a synthetic curved ridge, the zero-error affine bake preserved the whole ridge and omitted 49,856 points in exactly planar blocks, principally the flat surroundings. The exact dense ridge also compressed more efficiently at 198 bytes compared with 679 bytes for the planar payload. The synthetic coast and hole fixture preserved every coastline and NoData-adjacent sample at all tested tolerances.

## Fit and verification cost

The direct least-squares calculation scans each candidate block for its height and coordinate-weighted sums. The integral-moment implementation builds summed-area tables for the same moments and for land and NoData counts. The latter reads four table entries to fit or reject a block. Both implementations then scan all points to certify elevation and first differences. Their fit coefficients, block eligibility and residual bounds agreed exactly on every candidate tested.

The data below are medians of five Debian amd64 runs. Fit figures include the certificate scan, and integral totals include building the moment table. The table uses about 2 MiB for a 257 × 257 crop. Encoding and decoding columns cover the raw planar payload and exclude Zstd.

| Native crop | Direct scan and fit | Integral setup and fit | Plan and encode | Decode |
| --- | ---: | ---: | ---: | ---: |
| Pacific abyssal floor | 3.276 ms | 3.473 ms | 0.208 ms | 0.172 ms |
| Pacific seamount | 3.592 ms | 3.556 ms | 0.151 ms | 0.125 ms |
| Hawaii coastline | 2.769 ms | 3.381 ms | 0.102 ms | 0.047 ms |
| Mauna Loa | 2.049 ms | 2.639 ms | 0.101 ms | 0.047 ms |

The summed-area tables accelerated some coefficient calculations. Their setup and the required certificate scan left end-to-end time comparable or higher across these crops.

## Isolated points with unchanged neighbors

The stencil fits one plane to the eight untouched neighbors of each candidate point in a 3 × 3 stencil. The tested point contributes nothing to the fit. A fixed lattice spacing of two samples between candidates ensures no omitted point depends on another omitted point. Integer sums recover the plane coefficients without an iterative fit. The test enforces height, first-difference and land–water limits on the original and reconstructed samples. It keeps the full raster perimeter exactly.

At 2 m in height and 2 m per sampled interval in first difference, the stencil omitted the following points from the same 66,049-sample crops. Packed sizes estimate an omission bitmap plus the exact retained elevations, with dense fallback if the estimate would grow. They exclude Zstandard and framing metadata.

| Crop | Affine points omitted | Horizontal points omitted | Estimated affine payload |
| --- | ---: | ---: | ---: |
| Pacific abyssal floor | 13,523 (20.5%) | 898 (1.4%) | 107,100 B |
| Pacific seamount | 8,047 (12.2%) | 882 (1.3%) | 118,052 B |
| Hawaii coastline | 147 (0.2%) | 7 (0.01%) | 132,098 B |
| Mauna Loa | 123 (0.2%) | 8 (0.01%) | 132,098 B |

All four real crops retained their original land–water sign and exact perimeter. The affine check took 1.1–1.3 ms per crop in NumPy on the same amd64 host. The stencil reconstructed all 16,384 omitted samples of an exact tilted plane with zero error. Its horizontal-only check left that plane dense. An exact synthetic shelf retained the entire elevation step.

An additional comparison packs the omitted centers into a bitmap and keeps the other heights in original raster order. It stores the plane implicitly because the decoder can recompute it from unchanged neighbors. The checkerboard variant uses four cardinal neighbors to fit the plane and tests all nine samples and their differences. It considers half the interior positions because every cardinal neighbor of a candidate stays exact. The eight-neighbor stencil considers one quarter of interior positions. All variants use Zstandard level three. Decode times include decompression and reconstruction, with medians over ten measured Python runs on this host.

| Crop at 2 m height and first-difference bounds | Dense Zstd | Eight-neighbor Zstd | Checkerboard Zstd | Checkerboard omitted |
| --- | ---: | ---: | ---: | ---: |
| Pacific abyssal floor | 62,667 B | 56,920 B (−9.17%) | 47,834 B (−23.67%) | 27,330 (41.4%) |
| Pacific seamount | 74,244 B | 71,189 B (−4.11%) | 66,180 B (−10.86%) | 16,391 (24.8%) |
| Hawaii coastline | 113,762 B | 113,874 B (+0.10%) | 114,015 B (+0.22%) | 325 (0.5%) |
| Mauna Loa | 110,940 B | 111,099 B (+0.14%) | 111,241 B (+0.27%) | 291 (0.4%) |

On the abyssal and seamount crops, dense decode took about 0.18 ms, the eight-neighbor decode took 0.37–0.45 ms, and checkerboard decode took 0.93–0.94 ms in Python.

The same experiment on actual 35 × 35 cache payloads used the current elevation and classification records, checksummed Zstandard settings, and original provenance metadata. It kept the halo, shared edges, and the adjacent samples used to calculate edge normals. It required uniform classification and sample source within each candidate stencil and chose the smaller compressed payload independently for each tile.

| Cache rows at a 2 m bound | Rows | Eight-neighbor savings | Checkerboard savings |
| --- | ---: | ---: | ---: |
| Native Pacific detail | 134 | 3.68% | 9.61% |
| Pacific view including ancestors | 203 | 2.23% | 5.83% |
| Eight broader cameras | 1,759 | 0.11% | 0.34% |

In an optimized C++ test of the 128 Pacific rows where the eight-neighbor encoding was smaller, median warm decoding took 7.21 µs per tile for the dense payload and 8.17 µs with reconstruction. These figures exclude SQLite and GPU uploads. Compressed payload savings do not directly translate into SQLite file size or less raster input to normalize. Reconstructing the same regular lattice before upload preserves the CDLOD triangle count. The engine continues to store exact normalized elevations.

## Vulkan experiment with omitted center vertices

A separate scratch prototype removed only the center of each accepted 3 × 3 stencil. It kept all eight perimeter vertices and required a maximum raw height residual of 2 m, a first-difference error of at most 2 m per interval, valid deep-water samples through the halo, and a settled unmorphed patch. After projection and displacement it compared the old and new surfaces at all vertices of their overlapping triangles, including edge intersections. This follows the idea of comparing two piecewise-planar surfaces on their shared subdivision. Acceptance required at most 0.25 pixel of displacement and 0.004 change in the interpolated slope vector. Across eight views using the packaged and regional sources, 56,512 groups were submitted and none satisfied all these checks. With the native worldwide grid the two close cameras qualified 3,184 and 1,873 groups. The largest checked residuals in the five native cameras were 1.78 m, 0.00273 pixel and 0.00161 in slope-vector change. [Fast Polygonal Approximation of Terrains and Height Fields, §4.5](https://www.mgarland.org/files/papers/scape.pdf)

Five alternating llvmpipe runs per variant measured the final 24 whole-pass GPU timestamps of 48 settled frames. The native GEBCO grid and 640 × 400 output were identical, with 65° tilt, 0° rotation and 460 pixels per quadtree tile. The floor was centered at −147.41875°, 5.01875° and the seamount at −147.6854166°, 6.4854166°.

| Camera and zoom | Terrain triangles | GPU p50 | GPU p95 |
| --- | ---: | ---: | ---: |
| Floor 9 | 78,336 → 77,704 | 9.50 → 10.60 ms | 15.22 → 11.44 ms |
| Floor 10 | 70,144 → 66,720 | 9.07 → 9.14 ms | 11.85 → 10.04 ms |
| Floor 11 | 49,152 → 42,784 | 11.21 → 10.17 ms | 19.44 → 17.95 ms |
| Seamount 10 | 83,968 → 81,792 | 11.94 → 11.41 ms | 14.99 → 16.46 ms |
| Seamount 11 | 47,104 → 43,358 | 9.25 → 9.65 ms | 14.45 → 13.53 ms |

The five paired Vulkan captures were byte-identical and synchronization validation reported no errors. At zoom 11 both reference views were already solid colored under the seabed displacement limit. The floor at zoom 9 had 178 colors and shed 0.8% of submitted triangles. On this host the view-dependent check took 0.29–0.44 ms per camera across 24–47 warm patches. The candidate retained an extra 183–205 kB of index buffers in the close shots. The image comparisons cover stationary cameras. View changes, visibility boundaries and terrain-anchored overlays need their own validation. The production renderer keeps its shared index grid for near-planar data.

## Reproduce

Extract windows from the full 15 arc-second GEBCO 2026 ice-surface elevation NetCDF. The tool also runs its four synthetic fixtures on each invocation. Compile without `CHART_API_PLANAR_COMPARE_ZSTD` and `-lzstd` for the raw-payload and CPU comparison. [GEBCO 2026 attribution](../assets/GEBCO-NOTICE.md)

```sh
gdal_translate -q -of XYZ -srcwin 7691 20267 257 257 GEBCO_2026.nc pacific-abyssal.xyz
gdal_translate -q -of XYZ -srcwin 7627 19915 257 257 GEBCO_2026.nc pacific-seamount.xyz
gdal_translate -q -of XYZ -srcwin 5811 16699 257 257 GEBCO_2026.nc hawaii-coast.xyz
gdal_translate -q -of XYZ -srcwin 5763 16763 257 257 GEBCO_2026.nc mauna-loa.xyz
c++ -std=c++20 -O3 -DCHART_API_PLANAR_COMPARE_ZSTD tools/benchmark_planar_elevation.cpp -lzstd -o /tmp/benchmark-planar-elevation
/tmp/benchmark-planar-elevation pacific-abyssal.xyz pacific-seamount.xyz hawaii-coast.xyz mauna-loa.xyz
python3 tools/benchmark_planar_stencil.py --compare-zstd \
  pacific-abyssal.xyz pacific-seamount.xyz hawaii-coast.xyz mauna-loa.xyz
python3 tools/benchmark_planar_stencil.py --compare-zstd --checkerboard \
  pacific-abyssal.xyz pacific-seamount.xyz hawaii-coast.xyz mauna-loa.xyz
```
