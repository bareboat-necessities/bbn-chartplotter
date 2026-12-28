# OSM basemap validation

The **OSM basemap visual regression and profiling** workflow builds the same code for
Debian Trixie on amd64 and arm64. Its `osm-basemap-visuals-<architecture>` artifacts
contain PNGs, source and viewport metadata, preparation profiles, frame profiles, and
Vulkan validation logs. The `basemap-visuals` pull request label runs a partial-install
suite through medium resolution. `basemap-visuals-full` runs all four resolutions plus
the official-chart coverage cases. The full suite transfers about 791 MB of compressed
OSM source data per architecture for the April 2024 catalogue and needs free space
for source copies, prepared generations, and all build products.

The [comparison script](../tools/compare_osm_basemap.py) defines the following views and expected levels for a complete installation.

| View | Requested BBN scale | Coverage or rendering exercised |
| --- | ---: | --- |
| Worldwide | 1:111,000,000 | Low, Natural Earth, and an installation with only full prepared |
| Open Atlantic | 1:6,000,000 | Medium and uniform unknown-depth water |
| North Sea | 1:7,200,000 | Medium coastline |
| Helsinki | 1:580,000 | High, day, dusk, and night |
| Stockholm archipelago | 1:185,000 | High and small islands |
| Amsterdam and IJmuiden | 1:660,000 | High, coastal outline and inland-water limits |
| Venice Lido coast | 1:7,500 | Full shoreline, islands, and coastal water channels |
| Melbourne and Port Phillip Bay | 1:187,000 | High, with a rotated and tilted view at 1:165,000 |
| Fiji near the antimeridian | 1:560,000 | High, wrapping, with a second rotated and tilted view |
| New York Harbor | 1:115,000 | High with and without NOAA ENC overlap, plus a tilted High relief view at 1:88,000 |
| Allegheny River | 1:45,000 | Full and official USACE inland ENC |
| Callao Harbor | 1:45,000 | Full and official DIHIDRONAV raster |

BBN records the actual EPSG:3857 viewport extent and selected level for each
capture. The OpenCPN job uses those extents to configure its Mercator camera and
isolates the selected original shapefile family. The comparison manifest includes
SHA-256 digests for each component and the OpenCPN build version. Coastline
colors, antialiasing, and user-interface controls differ by renderer, so these
images are intended for geographic review. The reference job uses OpenCPN
5.10.2 from Debian Trixie. Its scale threshold for the full dataset differs from
current OpenCPN, so exposing one shapefile family ensures both images use the
same resolution. Worldwide and selected complex coastal cases use Mesa software
OpenGL. The harness samples solid land and water colors in the interior of both
images, excluding antialiased edges and the main toolbars. It records the
agreement rate for visual review. The 2024.4 Full shapefile covers the sampled
central Venice Lagoon as land in both engines. The Venice case therefore uses
the Lido coast, where the source includes the shoreline and water channels.

For local reproduction with a fresh cache and software Vulkan:

```sh
export SDL_VIDEODRIVER=x11
export VK_DRIVER_FILES="$(find /usr/share/vulkan/icd.d -name 'lvp_icd*.json' -print -quit)"
xvfb-run -a -s '-screen 0 1400x1000x24 -noreset' \
  python3 tools/compare_osm_basemap.py build/chartplotter ./basemap-evidence \
    --cache-dir ./basemap-cache --install all --benchmark --prepare-jobs 4 \
    --capture-opencpn opencpn
```

Use `--levels low,medium` and omit `--install` to test an existing partial
cache. Use `--official` to allow the runner to fetch NOAA and inland ENCs, the
Peru raster, and relief inputs for overlap scenes. The suite first verifies an
online capture for each official source, then captures it again offline.
All basemap-only renders are offline. The external provider views remain in
the CI artifact. The workflow can publish reviewed basemap-only images and
their source manifest to the `chart-comparisons` branch when dispatched with
publication enabled.

## Measurement conventions

Cold preparation begins with a private copy of the installed raw sources and
no prepared generations. Input copying is outside the timer. Three warm runs
must keep every prepared file's path, size, and modification time stable. The
OS file cache remains in place throughout. These measurements describe
preparation, which is separate from archive transfer and extraction.

Frame profiling alternates basemap enabled and disabled across three runs at
the same Helsinki viewport, each requesting 120 frames at 1200×800. It reports
the renderer's CPU and GPU timing summaries and the median enabled-minus-disabled
difference. The process wall time also includes startup, residency, and
shutdown. Page-read timings and geometry memory from `--profile` are included
in the evidence log. Synchronization validation is a separate run. The
interactive replay stresses pan, zoom, rotation, tilt, and shutdown under
64 MiB managed CPU and Vulkan allocation limits.

### Natural Earth baseline

Three pre-change runs at commit `8c1f459` measured the existing Natural Earth
path on an amd64 host using Xvfb and Mesa llvmpipe 25.0.7 with LLVM 19.1.7.
Each run displayed 120 frames at 1200×800. Values are medians of per-run
renderer metrics.

| View | Mean CPU frame | CPU p95 | Mean GPU frame | GPU p95 |
| --- | ---: | ---: | ---: | ---: |
| Worldwide at 1:119,000,000 | 31.480 ms | 49.907 ms | 29.970 ms | 49.242 ms |
| Helsinki at 1:580,000 | 17.709 ms | 27.791 ms | 16.837 ms | 26.080 ms |

### Candidate measurements

The initial historical amd64 software-Vulkan run with OpenCPN data took **1.502 s** for cold preparation and **0.114 s** for median warm
preparation. Every prepared mesh path, size and modification time was retained.
At the Helsinki viewport the median change from enabling the basemap was
**+8.151 ms** mean CPU frame time and **+8.267 ms** mean software GPU frame time.
These figures describe llvmpipe on the development host. The Pi 5 frame-time
target remains unverified. A later run using the full cache measured a median
difference of **+4.141 ms** mean CPU time and **+4.082 ms** mean software GPU
time at the same Helsinki view. The two configurations in that run measured:

| Helsinki software Vulkan | Mean CPU frame | CPU p95 | Mean GPU frame | GPU p95 |
| --- | ---: | ---: | ---: | ---: |
| OSM basemap enabled | 10.171 ms | 17.629 ms | 9.738 ms | 15.430 ms |
| OSM basemap disabled | 6.030 ms | 10.153 ms | 5.656 ms | 9.815 ms |

A later amd64 Release build prepared the 2024.4 sources offline. Results for the four supported levels follow.
The reported cold per-level times and prepared storage were:

| Resolution | Cold preparation | Prepared bytes |
| --- | ---: | ---: |
| Low | 0.171 s | 4,608,000 |
| Medium | 0.638 s | 16,347,136 |
| High | 27.072 s | 193,662,976 |
| Full | 249.138 s | 1,247,494,144 |

The full cold process peaked at 229,388 KiB RSS. The next all-level preparation
reused every mesh and took 0.0795 s of process wall time. Venice Lido loaded one
Full page, with 191,292 decoded bytes, 18,725 compressed bytes read, and a
0.982 ms page-read p95. The full-only cache read zero pages at worldwide scale
and loaded Full on the matched Lido view.

On the same setup, rapid input and shutdown under synchronization validation
completed without a validation error. The partial install replay cancelled 54
requests and still had two pending pages on exit. It reported a page-read p95 of
2.39 ms. With the historical dataset available, the same replay cancelled 83 page
requests, exited with four pending, and reported a page-read p95 of 1.91 ms.
Vulkan synchronization validation passed for both runs. The complete on-disk
geometry measurements and renderer profiles are recorded with the captures.

Matched OpenCPN captures across the original test resolutions classified the same
land or water at **99.346%** of mutually classifiable worldwide interior
samples and **at least 99.998%** of samples in the seven other paired views,
including Venice Lido at Full.
This agreement measures solid interior colors in the captured scenes.

Local captures with the High basemap loaded NOAA New York Harbor, USACE
Allegheny River, and the DIHIDRONAV Callao raster. Each view rendered with its
provider online and then reopened with `--offline`. The 70° New York relief
view also passed both runs with nine relief uploads. Its offline first
relief mesh arrived in 0.110 s and the basemap page-read p95 was 1.94 ms.

No hardware Vulkan or physical Raspberry Pi 4/5 measurements were available
for these runs. The amd64 and arm64 CI jobs use software Vulkan, and Pi
microSD and SSD results require separate physical hardware runs.

OpenStreetMap data © OpenStreetMap contributors, ODbL. [License and attribution](https://www.openstreetmap.org/copyright)

### Worldwide viewport loading

Five alternating starts per build on the same 1200×800 llvmpipe display loaded 72 historical overview pages from the warm operating-system cache. Grouping visible coarse pages within the existing four-reader limit reduced the median time from first request to complete presentation from 556.15 ms to 297.69 ms. Individual grouped runs took 177.94–330.75 ms. Progressive presentations dropped from 20 to five, and median per-run page-read p95 fell from 3.13 to 2.63 ms. Both builds used 9 MiB of basemap GPU geometry and admitted all visible pages. A separate dense Full view in Tierra del Fuego presented in 157.77 ms with a 64 MiB CPU and 32 MiB total GPU budget.

## Faster preparation of High and Full

The amd64 Debian 13 Release measurements use the original OpenCPN 2024.4
shapefiles. Cold runs began with extracted sources and empty prepared
directories. Both Full runs requested eight workers with a 64 MiB managed
working limit. The process RSS also includes GDAL, GEOS, SQLite and allocator
memory. The operating-system cache was kept in its normal state.

| Full measurement | Previous preparation | Projected triangulation and 0.5° grid |
| --- | ---: | ---: |
| Mesh preparation wall time | 232.512 s | 45.780 s |
| Prepared database | 1,247,498,240 B | 1,143,730,176 B |
| Land pages | 349,097 | 94,993 |
| Compressed frames | 793,915 | 392,687 |
| Triangles | 107,987,706 | 107,254,745 |

The new all-level cold run took 51.181 s of process wall time and peaked at
235,792 KiB RSS. A warm run reused all test databases in 0.142 s. Full used
47.25 worker-seconds of triangulation and 41.30 s in the combined clipping
timers. Its writer spent 16.48 s compressing and 9.61 s writing. Worker
timings can overlap each other and the writer. In a separate paired High
run of the earlier half-degree build with four workers and a 64 MiB limit, High
preparation fell from 29.064 s to 4.682 s and the complete command through
High fell from 30.279 s to 5.491 s. A warm run reused all four databases in
0.078 s.

The triangulator operates on the quantized coordinates used for drawing.
It drops consecutive duplicate and exactly collinear intermediate vertices,
then verifies the candidate triangles' orientation and directed boundary
against the rings. GEOS handles the cases that fail those checks. Completed
workers release their geometry scratch reservations as soon as they hand off
the packed results. The writer bounds clipping fragments at each subdivision
level and combines small fragments from the same Full page before compression
and SQLite insertion. Full can switch to the 0.25° grid for very large records
or when a half-degree cell hits a density limit. Existing 0.25° Full databases
continue to open and pass warm validation.

An all-frame comparison decoded both complete Full databases. The same
91,183 half-degree cells contained land. The maximum relative difference of
summed triangle area in any of those cells was 0.00614%. The summed
absolute area difference across the cells was 1.35 parts per billion of the
baseline total. This checks area and coverage locations, while separate
snapshot and geometry tests check coastlines, islands and holes.

| Full page reads at 1:9,000 across 24 viewports | Previous 0.25° | New 0.5° |
| --- | ---: | ---: |
| First-read latency p95 | 4.963 ms | 1.751 ms |
| Repeat-read latency p95 | 0.997 ms | 0.841 ms |
| Decoded CPU geometry per viewport p95 | 1.550 MB | 1.764 MB |

The page-read benchmark used the same reader for both formats and excluded
GPU upload. It used the initial half-degree build. Bounded clipping fragments
added 25,441 frames in the final build while leaving the summed triangle area
identical in every occupied cell. The new format has fewer, larger partitions.
The adaptive subdivision cap still limits dense pages, and the viewport
measurements show the associated change in resident decoded geometry.

With a cached catalogue and live GitHub CDN downloads, the released amd64
build took 21.33 s to install the source archives through High, excluding
mesh preparation. The candidate's two default runs took 18.49–19.98 s.
With one download job they took 18.27–19.91 s, so the local route showed no
repeatable concurrency advantage. A killed transfer reused 8,499,200
downloaded bytes on restart. A local HTTPS fixture verified that HTTP 429 or
503 during concurrent transfers triggers a serial retry with the saved
archive range, and that an HTTP 404 remains a hard error.

### Triangulation and encoding experiments

On 79,992 features drawn from the authentic Full source, the first candidate
took 14.95 s using geographic-coordinate Earcut, followed by validation
after projection. Running Earcut on projected fixed-point coordinates took
5.12 s with the same 0.25° grid. The triangulation timers dropped from
33.61 to 4.70 worker-seconds. The updated upstream Earcut v3.2.4 scratch
test took 4.76 s at 0.25° and 4.30 s at 0.5°. The tested 1° configuration
exceeded the maximum adaptive subdivision depth in a dense cell.
[Earcut v3.2.4 release](https://github.com/mapbox/earcut.hpp/releases/tag/v3.2.4)

The SoCG 2026 algorithm of Chan gives optimal deterministic
`O(n + h log h)` triangulation for polygons with holes. It uses Chazelle's
linear-time simple-polygon algorithm as a subroutine. The publication is
an algorithmic result and supplies no benchmark implementation for these
inputs. The January 2026 preprint by Shpagin and Tereschenko evaluates
input-sensitive monotone decomposition for simple polygons. Its parameter
`k` depends on the number of sweep extrema. OSM preparation also has to
handle holes, geometric clipping and quantization.
[Chan, SoCG 2026](https://doi.org/10.4230/LIPIcs.SoCG.2026.28)
· [Shpagin and Tereschenko, SSRN](https://doi.org/10.2139/ssrn.6146463)

An experimental local vertex index and delta-coded coordinates round-tripped
2,004 sampled Full frames. It cut compressed payloads from 8.35 to 5.76 MB
in the global sample. At the same compression level, decode and index
expansion increased from 45.7 to 57.9 ms. The production cache uses the
existing compressed triangle layout to preserve its decoding behavior.

These are development-host measurements. Native Raspberry Pi 4 and 5
measurements on microSD and SSD are still open.

## Archive extraction benchmark

The 2024.4 OpenCPN downloads use TAR inside concatenated XZ streams. High
contains two XZ streams and Full contains ten. Each has a single LZMA2 block
with a 64 MiB dictionary and a CRC64 check. Their block headers omit the sizes
that liblzma's general multithreaded stream decoder uses. This decoder also
processes concatenated XZ streams in order.
[XZ Utils decoder API](https://tukaani.org/xz/liblzma-api/container_8h.html)

On a Debian Trixie amd64 host writing to virtual ext4, the extractor wrote
339.7 MiB for High and 1,805.1 MiB for Full. These measurements start with a
local archive in the operating system's page cache and end after each
shapefile component is synced. Network, shapefile validation and mesh
preparation are outside the timer. The tool comparisons use the same TAR
reader, writer, file sync and SHA-256 checks. All five output hashes matched.

| High extraction path | Wall time, one run |
| --- | ---: |
| BBN direct liblzma and libarchive TAR | 7.31 s |
| libarchive's built-in XZ filter | 6.94 s |
| XZ Utils 5.8.1 with two threads | 7.34 s |
| Debian 7-Zip 25.01 with one thread | 7.16 s |
| Debian 7-Zip 25.01 with two threads | 7.94 s |
| pixz 1.0.7 with two threads | 6.93 s |

Two instrumented High runs averaged 6.99 s with the original buffers.
Decoding accounted for 5.97 s, writes 0.62 s, hashing 0.21 s, input reads
0.05 s and file sync 0.12 s. The combination of a 1 MiB XZ output buffer and
deferred sync averaged 6.67 s. Removing the TAR data copy alone averaged 7.42 s.
XZ Embedded took 40.16 s to decode Full to a null sink, while liblzma 5.8.1
took 29.81 s.
[XZ Embedded](https://tukaani.org/xz/embedded.html)

Two paired Full experiments compared the original ordered extraction with a
single-decoder pipeline that held eight 128 KiB buffers. The original ran in
36.27 and 34.79 s. Overlapping decode with ordered writes and hashing took
32.17 and 31.62 s with less than 1 MiB of added peak process RSS. Both paths
produced identical component hashes and wrote the same payload bytes.

An additional prototype read the XZ indexes, used libarchive to find TAR member
offsets, and decoded two independent streams into the staged shapefile
components with positioned writes. It completed Full in 22.18 s, including
building the offset map and reading the staged components for SHA-256. Peak
RSS was 133.5 MiB. All five component hashes matched. That prototype requires
an additional 1.76 GiB of logical reads for Full. On storage where the
extracted files have fallen out of the page cache, the extra reads can erode
the benefit.

The installer uses the bounded ordered pipeline when more than one worker is
available and the resource manager grants its buffer reservation. Set
`--prepare-jobs 1` for a serial comparison. With `--profile`, the
extraction profile reports compressed and extracted bytes, whether read-ahead
ran, and time spent reading, decoding, hashing, writing, and syncing. Stage
times can overlap. At a sustained 20 MiB/s, writing the Full shapefile
components alone would take about 90 s. That calculation does not measure a
Raspberry Pi or microSD card.

### End-to-end installation with parallel XZ streams

The installer now reads the XZ stream indexes and decodes independent ranges
into bounded queues. A single TAR reader drains them in order, including
members split across stream boundaries. This keeps SHA-256 and staged writes
in the same pass. SQLite now appends compressed frames by ordinal and maintains
a separate page index. The writer reuses a Zstandard level 1 compression
context across frames.

For this amd64 Release comparison, both runs started with only the 2024.4
catalogue and five downloaded archives in their caches. The command was
`chartplotter --offline --install-basemap all --prepare-jobs 8 --profile`.
The repeat used the resulting cache. Times exclude network transfers.

| Measurement | Main at 43523b0 | Updated installer |
| --- | ---: | ---: |
| Full extraction | 34.6 s | 28.9 s |
| Full mesh preparation | 53.0 s | 37.8 s |
| All levels, elapsed | 103.54 s | 77.50 s |
| Repeat, elapsed | 0.098 s | 0.086 s |
| Peak process RSS | 237 MiB | 391 MiB |
| Filesystem bytes written | 4.11 GB | 3.72 GB |

The updated run used two decoders. Source fingerprints, subdivision IDs and
SHA-256 digests of the decoded vertex sequences for all 128,340 pages matched.
The extra memory is mostly the second decoder and its output queue. Use
`--prepare-memory-mib 80` to constrain preparation on smaller systems. Download
speed and storage throughput can dominate the elapsed time on a Raspberry Pi.
