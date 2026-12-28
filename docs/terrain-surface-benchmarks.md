# Projected land and shelf detail

Commit dc30313 extends the CDLOD cut to homogeneous land and water five metres deep or deeper. A parent and child must agree on class, source identity, generation and datum. Both halos must be valid and must stay on one side of the land and seabed displacement curves. The raw elevation error compares the actual parent triangles with the child. A planar slope itself contributes zero error. At render time, the bound accounts for Mercator latitude scaling and nonlinear height compression. The same priority and balance rules preserve regional-source detail, coastlines, drying areas, NoData boundaries and shared edges.

The largest child-to-ancestor path controls displacement, displaced gradient and unlit linear RGB albedo. The 0.25 px geometry threshold, 0.008 gradient limit and 0.002 maximum albedo channel error all use a 75% entry threshold. The albedo bound uses the maximum derivative of the shader ramp over the evaluated elevations. It vanishes in constant-color deep water and above the saturated land color ramp. It keeps the default conservative when camera compression makes shallow depth variation geometrically inconspicuous. This bound covers the unlit color at corresponding surface positions. Image comparisons separately check the effects of lighting, screen displacement and rasterization.

## Native GEBCO threshold sweep

Matched 640 × 400 Lavapipe renders use native GEBCO 2026 at 15 arc seconds, the same warm tile cache, 65° tilt, unchanged camera orientation, two preparation workers and two Lavapipe workers pinned to three logical CPUs. The reference uses the projected terrain selector from 290ace73. The isolated candidate changes its terrain engine and projected bounds. The tests cover stationary terrain portrayal with GEBCO as the sole elevation provider.

| View at longitude, latitude and zoom | Terrain triangles, reference → 0.25 px | Draw calls, reference → 0.25 px | Largest traced bound | Pixels changed / largest RGB code change |
| --- | ---: | ---: | ---: | ---: |
| Salar de Uyuni (−67.56, −20.14, 11) | 44,032 → 28,160 | 23 → 19 | 0.058 px | 2 / 1 |
| Salar de Uyuni close (−67.65, −20.18, 12) | 18,432 → 16,384 | 9 → 8 | 0.021 px | 0 / 0 |
| Nullarbor Plain (129.16, −31.08, 10) | 63,488 → 58,880 | 34 → 34 | 0.088 px | 5,414 / 1 |
| Sudd floodplain (31.00, 7.50, 10) | 49,152 → 32,256 | 24 → 21 | 0.044 px | 4,842 / 1 |
| Great Plains (−100.85, 38.55, 11) | 28,160 → 28,160 | 16 → 16 | — | 0 / 0 |
| Sahara (25.45, 25.13, 10) | 85,504 → 85,504 | 53 → 53 | — | 0 / 0 |
| Pannonian lowland (20.20, 46.50, 11) | 47,104 → 47,104 | 23 → 23 | — | 0 / 0 |
| U.S. Atlantic shelf (−73.47, 39.60, 10) | 49,152 → 49,152 | 27 → 27 | — | 0 / 0 |
| Dogger Bank (2.30, 54.70, 10) | 78,336 → 78,336 | 42 → 42 | — | 0 / 0 |
| Gulf of Carpentaria (140.10, −15.00, 10) | 63,488 → 63,488 | 34 → 34 | — | 0 / 0 |
| Alps (8.15, 46.53, 10) | 92,672 → 92,672 | 55 → 55 | — | 0 / 0 |
| Andes (−69.86, −27.10, 9) | 86,016 → 86,016 | 51 → 51 | — | 0 / 0 |
| Pacific abyssal floor (−147.41875, 5.01875, 11) | 2,048 → 2,048 | 1 → 1 | 0.001 px | 0 / 0 |

The sweep evaluated 0.1, 0.25, 0.5, 1 and 2 px. Thresholds of 0.5 px and higher produced the same settled cuts as 0.25 px in these cameras. Nullarbor submitted 60,416 triangles at 0.1 px. The Sudd submitted 30,208 triangles at 0.1 px and 32,256 at 0.25 px. A larger threshold can propose a coarser branch that balance restoration later rejects, leaving the nested candidates under it out of the cut for that selection. The default stays at 0.25 px. Elevation and color protections left the three tested shelf views identical at every threshold. The candidate demonstrated useful geometry reduction over the three very smooth land regions.

![Matched Vulkan frames across the Salar de Uyuni, Nullarbor Plain and Sudd floodplain](terrain-land-projected-error.png)

Six snapshot pairs were repeated with Vulkan synchronization validation. All presented successfully without validation diagnostics. The largest RMS difference in any displayed channel was 0.131 of one 8-bit code, at the Sudd. The runtime trace reports a conservative maximum projected displacement bound. The pixel RMS statistic measures rendered color.

### Repeated settled timing

Each build used five alternating launches per camera. Each launch recorded the final 20 frames of a settled 32-frame sample without screenshot readback. Entries are the medians of the per-launch percentiles in milliseconds. CPU frame durations include presentation and synchronization waits.

| Camera | CPU p50 / p95 / p99, reference → candidate | GPU p50 / p95 / p99, reference → candidate | GPU p95 range, reference → candidate |
| --- | --- | --- | --- |
| Salar de Uyuni | 13.57 / 16.05 / 19.35 → 8.80 / 11.04 / 13.24 | 13.44 / 15.77 / 19.12 → 8.32 / 10.68 / 11.99 | 12.80–20.60 → 10.04–12.93 |
| Salar de Uyuni close | 8.36 / 10.55 / 11.45 → 7.51 / 8.89 / 8.94 | 7.73 / 9.86 / 10.35 → 7.25 / 8.32 / 8.73 | 7.15–11.41 → 7.08–17.93 |
| Nullarbor Plain | 13.70 / 15.23 / 15.46 → 11.82 / 17.74 / 18.58 | 12.99 / 14.69 / 14.73 → 11.58 / 15.31 / 18.21 | 12.74–39.03 → 13.43–21.48 |
| Sudd floodplain | 13.92 / 19.30 / 20.15 → 9.21 / 10.73 / 11.35 | 13.43 / 15.82 / 19.35 → 8.81 / 9.71 / 10.67 | 12.68–121.87 → 8.34–12.98 |
| Great Plains | 10.27 / 12.96 / 13.80 → 9.45 / 11.46 / 12.12 | 9.76 / 12.65 / 13.40 → 9.14 / 11.19 / 11.32 | 9.68–23.08 → 8.89–13.04 |
| Alps | 27.57 / 40.27 / 60.03 → 26.07 / 32.23 / 36.57 | 27.25 / 38.64 / 59.75 → 25.31 / 30.89 / 36.13 | 28.65–45.18 → 28.20–50.47 |

The Nullarbor candidate reduced geometry and median GPU time, with an increase in median GPU p95 and p99. The ranges overlap at every camera, and the unchanged Alps and Great Plains controls also varied. Across the six cameras, the candidate spent 0.55–2.17 ms in aggregate measuring tile pairs when loading a view. That work runs chiefly on preparation workers and reuses results on settled frames. These are software Vulkan measurements.

### Consecutive pan frames

The matched Salar de Uyuni replay uses a 26-pixel horizontal pan step and compares the overlapping columns. None of the aligned checkpoint pixels changed by more than eight channel codes. The maximum checkpoint mean channel delta was 0.000292 in the reference and 0.000199 in the candidate. Vulkan synchronization validation passed in both runs. The recordings play every readback frame in order at 20 frames per second. Each renderer presented its own number of frames while processing the replay. [Reference, 168 consecutive frames](terrain-uyuni-before.webm) · [Candidate, 157 consecutive frames](terrain-uyuni-after.webm)

## Adaptive shared-grid experiment

A separate numerical probe took every normalized tile uploaded in the matched trace and reconstructed 8, 16 and 32 interval grids with the same triangle diagonal. It evaluated vertical displacement and interpolated gradient and albedo errors at all knots of the original grid. Both approximations are piecewise affine in their shared triangulation, so the knot test contains the interior extrema of the displacement difference. The material and gradient checks include halo-derived samples.

The first result ignores edge constraints and estimates how many uploaded tiles could use each grid in isolation. The second requires the complete quadrant boundary elevation, displaced height and gradient to match the 32-grid along every edge knot to numerical precision. With all quadrant edges available for independent mixed-density neighbors, that check avoids a new stitch or edge morph. Uploaded tiles can include invisible ancestors and tiles already omitted by hierarchical coarsening, so these counts are an upper bound on additional candidates.

| Camera | Uploaded tiles | Isolated grid choice (8 / 16 / 32) | Grid choice with exact shared edges (8 / 16 / 32) |
| --- | ---: | ---: | ---: |
| Salar de Uyuni | 41 | 7 / 0 / 34 | 0 / 0 / 41 |
| Salar de Uyuni close | 25 | 8 / 1 / 16 | 0 / 0 / 25 |
| Nullarbor Plain | 59 | 3 / 5 / 51 | 0 / 0 / 59 |
| Great Plains | 40 | 0 / 0 / 40 | 0 / 0 / 40 |
| Alps | 70 | 0 / 0 / 70 | 0 / 0 / 70 |
| Dogger Bank | 72 | 0 / 0 / 72 | 0 / 0 / 72 |
| Pacific abyssal floor | 40 | 34 / 0 / 6 | 0 / 0 / 40 |

For this exact-edge variant, adaptive grids alone select the fixed 32-grid and combining them with patch coarsening selects the same cut as patch coarsening alone. The isolated candidates suggest possible savings with density-aware edge patterns, which would need new mixed-density corner, overlay and morph validation. The production renderer retains the shared grid and its existing fully collapsed parent-grid path.

## Algorithm comparison

| Method | Preparation and stored state | Runtime and continuity implications for CDLOD |
| --- | --- | --- |
| SOAR and restricted quadtrees | Bottom-up hierarchical bounds can be accumulated in small fixed-size records. Dyadic ordering improves access locality. | An upper bound over all represented descendants can stop a traversal. Balancing or restricted adjacency controls which edges may coarsen. A rebuilt provider generation must replace its affected bounds. [SOAR](https://www.pascucci.org/pdf-papers/IEEE-TVG-2002.pdf) · [Pajarola](https://doi.org/10.3929/ethz-a-006652598) |
| CDLOD | Regular quadtree patches reuse indexed topology and stream elevation. The patch certificates add scalar metadata and retain the same samples. | Distance ranges provide coherent geomorphing. Projected checks can remove full subtrees while keeping the participating neighbor and corner rules. [Strugar](https://doi.org/10.1080/2151237X.2009.10129287) |
| Geometry clipmaps | Prefiltered grids provide compact residual pyramids and orderly refill. | A regular moving window offers predictable work and streaming. A low-pass overview requires separate residual validation and class/coverage checks before it can certify the chart's composed terrain. [Losasso and Hoppe](https://hhoppe.com/proj/geomclipmap/) |
| Chunked LOD | Precomputed chunks store tile-specific geometry, errors and transitions. | Aggregation keeps draw overhead low, with per-chunk geometry and edge policy to maintain across replacement generations. The useful techniques here are error-driven patch selection and streaming priority. [Ulrich](https://tulrich.com/geekstuff/sig-notes.pdf) |
| RTIN and ROAM | Triangle-bintree errors localize detail down to individual cells. ROAM adds split and merge queues. | They preserve features efficiently at finer granularity. A live per-triangle cut would need more topology state and shared-boundary updates than the measured whole-patch cut. [Evans, Kirkpatrick and Townsend](https://www.cs.ubc.ca/~will/papers/rtin.pdf) · [Duchaineau et al.](https://doi.org/10.1109/VISUAL.1997.663860) |
| Adaptive regular grids and GPU culling | A projected patch bound can be shared with frustum selection. GPU subdivision or indirect execution requires compatible patch metadata and texture binding. | Culling avoids submitting invisible patches. Mixed-density subdivision also requires matching edge contractions and corners. The project can use CPU bounds and shared topology on the baseline Vulkan path. [Schmiade](https://www.cg.informatik.uni-siegen.de/sites/www.cg.informatik.uni-siegen.de/files/data/Publications/2008/schmiade08terrain.pdf) · [Khronos indirect draw sample](https://docs.vulkan.org/samples/latest/samples/performance/multi_draw_indirect/README.html) |

## Reproduce

Install the same native GEBCO source in `$cache` for both builds. Run with the same X11 drawable and CPU affinity. Use separate snapshot passes and timing passes. For example, this shell loop sweeps the Salar de Uyuni camera using the matched camera generator and the production trace.

```sh
view=$(python3 -c 'from tools.render_world_relief import Case; print(Case("uyuni", -67.56, -20.14, 11).view_argument())')
for threshold in 0.1 0.25 0.5 1 2; do
  CHART_API_TERRAIN_PROJECTED_ERROR_PIXELS="$threshold" \
    CHART_API_TERRAIN_TRACE="uyuni-$threshold.json" LP_NUM_THREADS=2 \
    taskset -c 4-6 "$candidate" --offline --basemap-only --relief-providers gebco \
      --cache-dir "$cache" "$view" --size 640x400 --tilt 65 --rotation 0 \
      --prefetch-nm 0 --prepare-jobs 2 --profile --frames 32 \
      --snapshot "uyuni-$threshold.png"
done
python3 tools/probe_terrain_grid_density.py "$cache/normalized-terrain-v5/world.sqlite3" \
  uyuni-0.25.json --latitude -20.14 --metres-per-pixel 42.5388679152
```

Use a fresh normalized cache with only the matched source inventory when
auditing the grids. The probe reads the most recent normalized row for
each uploaded tile ID and requires Python NumPy and system Zstandard.
The 32-grid geometry reference for the adaptive-grid experiment is the
settled normalized tile. The end-to-end Vulkan sweep uses the rendered
ocean-only cut as its reference.
