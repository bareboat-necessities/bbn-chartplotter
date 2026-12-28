# Runtime reliability checks

The **Runtime reliability** workflow runs weekly and on demand. Add the
`runtime-reliability` label to a pull request to run it before merge. The
ordinary Trixie CI keeps its short offline unit and Vulkan fixtures.

Enable `live_inland` on a manual run or label a PR `runtime-reliability-inland`
to add live NOAA, ELWIS and USACE coverage. The job prepares Boston Harbor,
Koblenz, Mainz, Pittsburgh and Cincinnati under ASan and UBSan. It renders
an offline overview and rotated close-up, then reopens the same view in
shaded, nautical 3D and terrain-only exploration modes.

## Memory leak check

Run **Memory leak check** from GitHub Actions or add the `leak-check` label
to a pull request. New commits to that PR repeat the check while the label
is present. Remove the label to stop future runs. This separate Valgrind job
has no schedule and leaves the existing sanitizer jobs unchanged.

On Debian Trixie amd64, install `valgrind`, `libc6-dbg`, `mesa-vulkan-drivers`,
`xauth` and `xvfb` alongside the normal build dependencies. Use a build without
sanitizer instrumentation.

```sh
cmake -S . -B build-memcheck -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-memcheck --parallel 4
bash tests/leak_check.sh build-memcheck
```

Memcheck runs the cache, loader, viewer, chart planning, scheduler, terrain store,
basemap and BSB fixtures. It also prepares a generated ENC twice with a
feature database, then opens that cell under Xvfb and presents two frames
with Mesa lavapipe. All chart inputs are local.

The job fails on definite or indirect leaks, other Memcheck errors,
timeouts and fixture failures. Possible leaks include stack traces for review.
The terrain recovery fixture deliberately exits a child process with an
open SQLite transaction, which can leave possibly lost blocks. Neither
possible leaks nor still-reachable allocations fail the job.

Only the Vulkan run disables warnings about zero-size reallocations in lavapipe.
Local reports are in `build-memcheck/memcheck/`. CI keeps them in the `valgrind-memcheck`
artifact for seven days, including on test failure.

## Local checks

With the regular build dependencies and a Clang or GCC sanitizer runtime installed,
configure separate build directories for the two CPU instrumentation modes.

```sh
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCHART_API_SANITIZER=address-undefined
cmake --build build-asan --parallel 4
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
LSAN_OPTIONS="suppressions=$PWD/tests/lsan.supp" \
  ctest --test-dir build-asan --output-on-failure

cmake -S . -B build-tsan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCHART_API_SANITIZER=thread
cmake --build build-tsan --parallel 4 --target scheduler-tests \
  feature-store-tests feature-inspection-tests chart-inventory-tests \
  enc-features-tests normalized-relief-tests terrain-engine-tests terrain-source-tests \
  terrain-store-tests regional-terrain-tests pack-install-tests
TSAN_OPTIONS="halt_on_error=1:second_deadlock_stack=1:suppressions=$PWD/tests/tsan.supp" \
  setarch "$(uname -m)" -R ctest --test-dir build-tsan --output-on-failure \
  -R '^(scheduler|feature-store|feature-inspection|chart-inventory|enc-features|normalized-relief|terrain-engine|terrain-source|terrain-store|regional-terrain|pack-install)-tests$'
```

Sanitizer builds allow each test four times its normal time limit. TSan tests also run
with `TZ=UTC`. Without it, glibc reloads the time zone in every `mktime` call, and TSan
reports a race because it cannot see the lock inside glibc.

The hosted runner uses `setarch` for the instrumented process address layout.
Leak checking needs an environment in which LeakSanitizer can inspect thread
stacks. The suppression files identify Fontconfig pattern and configuration allocations
and an internal GDAL CPL lock report observed on the Ubuntu runner.

The Vulkan job uses Mesa lavapipe and the Khronos synchronization validation
layer. Its Xvfb processes run without the host's desktop D-Bus services. On a
Debian system with `vulkan-validationlayers`, `mesa-vulkan-drivers`,
and `xvfb` installed, run the offline renderer fixture with the same checks.

```sh
SDL_VIDEODRIVER=x11 VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
DBUS_SESSION_BUS_ADDRESS=disabled: DBUS_SYSTEM_BUS_ADDRESS=disabled: \
VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
VK_DRIVER_FILES="$(find /usr/share/vulkan/icd.d -name 'lvp_icd*.json' -print -quit)" \
  xvfb-run -a -s '-screen 0 1280x800x24 -noreset' build/relief-render-tests
```

To repeat the inland check with local data, use
`xvfb-run -a bash tests/live_inland_sanitizer.sh build-asan/chartplotter RAW_SEED_ROOT`
with the sanitizer and Vulkan settings above. The seed root contains
`elwis-koblenz`, `elwis-mainz`, `usace-pittsburgh`, and `usace-cincinnati`, each
with its `providers` and `portrayal` cache directories. Include
`noaa-boston` with its two NOAA cell ZIPs in `noaa` and its `portrayal` cache.
The script copies the original inputs and prepares them offline. Set
`CHART_API_LIVE_SANITIZER_OUTPUT` to a new directory to retain the per-case caches,
Vulkan captures and logs.

To check real raster charts with the same sanitizer and Vulkan settings, put
`BSB_2235.rar` from DIHIDRONAV and the archived Brazilian sheet 1501 files
(`1501.BSB` and `150101.KAP`) under `raster-fixtures/`, with the Brazilian
files in `raster-fixtures/brazil-1501/`. The test installs both into separate
temporary-purpose chart caches and renders each in all four display modes.
It verifies raster uploads in standard and shaded modes and terrain
presentation in the tilted modes. Keep these chart copies and renders
private under the provider terms.

```sh
xvfb-run -a bash tests/real_raster_runtime.sh build-asan/chartplotter ./raster-fixtures ./raster-runtime-check
```

The same live-inland opt-in builds an ASan and UBSan viewer on Debian Trixie
amd64 and uploads `chartplotter-trixie-amd64-asan-ubsan` from the exact PR head
or manually selected revision. The artifact contains the viewer, source
revision and checksum. To replay locally on Trixie, check out that revision
and extract the downloaded tarball alongside the checkout. Link the packaged
terrain files from the checkout and use the same sanitizer and Vulkan
settings as for the local build.

```sh
mkdir -p ./trixie-raster-replay/share/bbn-chartplotter
tar -xzf chartplotter-trixie-amd64-asan-ubsan.tar.gz -C ./trixie-raster-replay
test "$(git rev-parse HEAD)" = "$(cat ./trixie-raster-replay/source-revision.txt)"
(cd ./trixie-raster-replay && sha256sum -c SHA256SUMS)
ln -s "$PWD/assets/gebco-2026-coarse.nc" "$PWD/assets/gebco-2026-bootstrap.sqlite3" \
  ./trixie-raster-replay/share/bbn-chartplotter/
xvfb-run -a bash tests/real_raster_runtime.sh ./trixie-raster-replay/bin/chartplotter \
  ./raster-fixtures ./raster-runtime-check
```

## CDLOD validation on Debian Trixie amd64

The local ASan and UBSan replay of `e5de06e` used real NOAA Boston Harbor ENC,
ELWIS ENC at Koblenz and Mainz, and USACE ENC at Pittsburgh and Cincinnati. It
prepared each input offline from its provider archive and saved 25 Vulkan
snapshots at 640 × 400 on Mesa Lavapipe. Each chart rendered as a standard
overview, rotated standard detail, shaded relief, nautical 3D and exploration.
All 25 captures matched the earlier CDLOD reference pixel for pixel. The replay
and the Vulkan renderer fixture completed with Khronos synchronization validation
and no sanitizer or Vulkan diagnostics. The local executor denied LeakSanitizer's
thread attachment. The hosted address sanitizer workflow includes leak checking.

The raster replay exercised the real Brazilian chart 1501 and Peruvian chart
2235 under the same sanitizer and Vulkan settings. All eight mode captures
matched the `b61e2db` reference images pixel for pixel.

The integrated release build (binary SHA-256 prefix `c7eb4a159d12`) replayed
the same NOAA, ELWIS, USACE, Brazilian and Peruvian cases on Lavapipe with
Khronos synchronization validation. All 25 vector and eight raster captures
were byte-identical to their corresponding earlier provider captures. All
preparation and rendering steps completed without Vulkan diagnostics.

The integrated ASan and UBSan build repeated both provider suites with Vulkan
synchronization validation. The tests copied the read-only provider archives
into fresh local caches. All 33 PNGs matched the integrated Release build byte
for byte. The terrain engine, terrain source and native raster fixtures also
passed, along with the Vulkan renderer fixture and the touch/overlay demo.
A separate native GEBCO exploration capture recorded 57 positional reads
requesting 5,436,242 bytes. None of these runs reported an ASan, UBSan or
Vulkan synchronization diagnostic.

The local GCC build reused 36 instrumented objects after their preprocessed
inputs matched the integrated sources byte for byte. The updated renderer was
rebuilt at `-O1 -g1` with callback-form ASan checks to fit the compiler memory
budget. Local leak detection remained disabled because the executor denied
LeakSanitizer thread attachment.

Run the focused CPU fixtures with the sanitizer environment specified above.
`coordinate-tests` checks screen-aligned pan and tilt retention across all four
presentation modes. `terrain-source-tests` checks that shaded-only canvases
report CPU pressure and recover coarse coverage from a shared cache after chart
memory is released. `terrain-store-tests` terminates a writer process after
flushing an uncommitted update and checks that the next process reads the
committed fallback and detail tiles and resumes publication.
The four focused address and undefined behavior sanitizer fixtures passed.
The terrain engine and terrain store fixtures each passed five focused TSan runs.

```sh
ctest --test-dir build-asan --output-on-failure \
  -R '^(coordinate|terrain-(engine|source|store))-tests$'
setarch "$(uname -m)" -R ctest --test-dir build-tsan --output-on-failure \
  -R '^(scheduler|terrain-(engine|store))-tests$' --repeat until-fail:5
```

The optional HDF5 positional reader also passed ASan, UBSan and TSan while
normalizing 100 tiles from the native 15-arcsecond GEBCO 2026 grid with eight
workers. Each run recorded 102 native positional reads totaling 3,270,240 source
bytes. The normalized tile keys, provenance, approximation metadata and
compressed payloads matched the GDAL control and the optimized release reader
across all 101 cached records, including the packaged root. For the 100-tile
benchmark case, set `CHART_API_TERRAIN_TRACE` to a trace file and replace `-O3` with
`-O1 -g1 -fsanitize=address,undefined -fno-omit-frame-pointer` for ASan and UBSan.
Use `-fsanitize=thread` for TSan. [Native source benchmark](world-relief-benchmarks.md)

A same-session rendered check used the real Puerto del Callao raster sheet.
Use Shift+L to select Standard nautical chart after starting in 3D, then pan
with the down arrow, a mouse drag and a one-finger drag. At 640 × 400, the three
recorded chart displacements were `(0, -48)`, `(40, 50)` and `(-32, 40)` logical
pixels. Returning through Shaded to Nautical 3D restored 65° tilt. The rendered
terrain shifted `(8, 18)` pixels, consistent with the cumulative `(8, 42)`
planar pan foreshortened by that tilt. The touch input used an injected SDL
single-finger event sequence on the X11 test host.

```sh
mkdir -p raster-runtime-check/peru/providers/peru/packages
cp raster-fixtures/BSB_2235.rar raster-runtime-check/peru/providers/peru/packages/2235.rar
build/chartplotter --offline --no-basemap --cache-dir raster-runtime-check/peru \
  --chart-provider peru --chart-cell peru:2235 --view=-77.173,-12.064,-77.123,-12.035 \
  --size 640x400 --prepare-jobs 2 --relief-mode 3d --tilt 65
```

## Long terrain navigation and memory

Use a dedicated X11 display with `xdotool` installed. The replay repeatedly
pans, zooms, rotates, crosses the tilt threshold in both directions and visits
three distant regions before returning to the exact home camera. It uses the
normal viewer, shared worker pool and Vulkan presentation path. Run with
terrain tracing and frame capture disabled so their buffers and output do
not contribute to the memory and I/O samples.

```sh
python3 tools/stress_terrain_memory.py build/chartplotter ./terrain-30min \
  --cache-dir ./terrain-test-cache --duration 1800 --size 1280x720 \
  --cpu-mib 32 --gpu-mib 32 --require-terrain-coverage

python3 tools/stress_terrain_memory.py build/chartplotter ./terrain-2h \
  --cache-dir ./terrain-test-cache --duration 7200 --size 1920x1080 --sample-every 20 \
  --workers 2 --msaa 4 --cpu-mib 96 --gpu-mib 128 --prepare-mib 24 \
  --view boston-harbor --bounds=-71.04,42.34,-70.99,42.37 --cell US5BOSCD --cell US5BOSCE \
  --replacement-grid "$terrain_packaged_grid" --replacement-grid "$terrain_medium_grid" \
  --refresh-every 300 --require-terrain-coverage
```

Repeat on identical cache fixtures at 32, 64, 96, 128 and 256 MiB to compare
budgets, or set different CPU and Vulkan limits to isolate each. Seed a
dedicated writable cache with the raw data used in the comparisons. Supply
`--relief-providers` for a fixed provider mix and repeat `--chart-provider`
for local chart providers or `--cell` for explicitly cached NOAA ENCs.
Use `--replacement-grid` twice with different local GEBCO inputs to alternate
source generations through the normal atomic import command. Use a small
validated worldwide fixture for rapid repetitions and set `--refresh-every`
to the desired interval. `--sessions` recreates the window and its terrain
canvas in consecutive viewer lifetimes with the same on-disk cache. The
shaded pressure component fixture also exercises two canvases sharing one
process and budget.

Each instrumented tour writes process resident memory, physical I/O and open
file counts to `samples.jsonl`. RSS and anonymous RSS use the Linux
`smaps_rollup` page-table totals when available. PSS is broken down into
anonymous, file-backed and shared-memory pages. The separate file and
shared-memory RSS fields come from the approximate `/proc/PID/status`
counters. The samples also record current and peak managed CPU and GPU bytes,
effective and total workers, queued jobs, eviction and reservation totals,
live textures and texture descriptor sets (including previous surfaces and
fence-retired textures), the GDAL block cache, and selected cache database and
WAL sizes. Raster and SQLite file descriptor counts report open file handles.
Linux DRM fdinfo fields are included on devices that expose them. Managed
Vulkan usage on its own does not include driver memory.

`metrics.json` compares the median of the final third of home samples against
the preceding third and includes the late range. Use the same home camera and
source generation to separate working-set changes from sustained growth.
Check `samples.jsonl` for which memory, cache, handle or worker counts grow
with repeated tours. A flat managed ledger alone cannot establish a process
memory plateau. The terrain coverage check applies to sampled presented
frames. Use the consecutive Vulkan fixtures separately to check transitions
between checkpoints.

### 30-minute retention checkpoint

The `5b491af` renderer with F9 resource reporting completed 1,803 seconds of
navigation at 1280 × 720 on Debian Trixie amd64 with Lavapipe. Both managed
CPU and GPU budgets were 32 MiB. The test used cached ETOPO inputs, packaged
GEBCO and five live worldwide imports alternating the medium grid and
packaged grid at five-minute intervals. It completed 472 tours and 43,163
Vulkan frames. All 480 sampled relief-active frames drew terrain. Viewer
shutdown took about 95 ms and released all managed CPU and Vulkan
reservations.

| Home view metric | Middle third median | Final third median |
| --- | ---: | ---: |
| Process RSS (MiB) | 183.0 | 163.2 |
| Proportional set size (MiB) | 169.2 | 137.9 |
| Anonymous memory (MiB) | 105.0 | 100.8 |
| Managed CPU (MiB) | 3.35 | 3.35 |
| Managed Vulkan (MiB) | 8.06 | 8.06 |
| Texture descriptor sets | 385 | 385 |
| Fence-retired textures | 0 | 0 |
| Open file descriptors | 17 | 17 |
| Cache database sizes (MiB) | 15.9 | 23.6 |

Peak process RSS was 267.2 MiB. The median home GDAL block cache alternated
between about 3.6 MiB and 26–27 MiB with the installed source. After the
first import, five-minute median anonymous memory stayed between 100.9 and
105.0 MiB while shared resident mappings varied with executor load. The
cache database continued to acquire normalized tiles from successive source
generations. The final home WAL samples held at 636 KiB. This checkpoint
measures software Vulkan and local file cache behavior on the executor.

### First 30 minutes of integrated retention replay

The integrated Release build (`c7eb4a159d12`) reached 1,800.7 seconds of the
two-hour replay at 1920 × 1080 with 96 MiB CPU and GPU budgets, requested
4× MSAA and Lavapipe. The run used cached ETOPO, GEBCO medium and periodic
worldwide replacements with the medium and packaged grids. Through the
first complete home checkpoint at 30 minutes it performed 425 tours.
All 498 sampled relief-active frames drew terrain. There were 83 home samples
through that checkpoint.

| Elapsed interval (min) | Median home RSS (MiB) | Median home anonymous memory (MiB) | Median managed Vulkan (MiB) | Median texture descriptor sets | Median GDAL cache (MiB) |
| --- | ---: | ---: | ---: | ---: | ---: |
| 0–5 | 325.9 | 104.5 | 67.90 | 385 | 25.93 |
| 5–10 | 334.1 | 113.8 | 67.83 | 385 | 3.55 |
| 10–15 | 324.8 | 105.2 | 67.90 | 385 | 25.93 |
| 15–20 | 304.7 | 102.8 | 67.87 | 385 | 3.55 |
| 20–25 | 273.8 | 112.2 | 67.90 | 385 | 25.93 |
| 25–30 | 241.2 | 119.6 | 67.83 | 385 | 3.55 |

Home medians held at 17 open file descriptors and zero fence-retired
textures. The sampled managed Vulkan peak was 68.0 MiB. GDAL cache use
alternated with the installed source. Median home anonymous memory was
13.2 MiB higher in the final third than in the preceding third, even as
RSS declined.

The same process reached 4,233.7 seconds and 1,083 tours. All 1,158 sampled
relief frames had terrain. The log ended before the shutdown profile, near
the time a separate Boston replay's viewer exited. The endurance run's
exit status is unavailable. Among the 193 home samples, 190 had 17 open
file descriptors. The highest sampled RSS was 336.9 MiB. Managed CPU and
Vulkan peaks were 4.89 and 68.0 MiB. The databases reached 65.6 MiB on disk
with a 648 KiB WAL at the final checkpoint.

Matching the home samples by the two observed GDAL working sets shows
the early anonymous RSS increase reversing. Each group uses the same
home camera under the repeated import of its corresponding input grid.

| Elapsed minutes | Home anonymous RSS, medium grid (MiB) | Home anonymous RSS, coarse grid (MiB) | Home shared RSS, medium grid (MiB) | Home shared RSS, coarse grid (MiB) |
| --- | ---: | ---: | ---: | ---: |
| 5–30 | 107.3 | 114.0 | 218.6 | 189.6 |
| 30–60 | 109.6 | 119.2 | 114.2 | 114.1 |
| 60–70.6 | 105.9 | 114.8 | 113.6 | 111.3 |

Anonymous PSS shows the same reversal. The decline in shared RSS accounts
for most of the large reduction in total RSS. The last row is a partial
window. Within the 14 individual replacement intervals, the largest
late-minus-early anonymous PSS increase was 8.5 MiB and the largest
decrease was 13.1 MiB. The same camera was revisited throughout each
interval after a 30-second source refresh guard. This partial run did not
reach two hours. An instrumented retry during the build workload recorded
a viewer exit with SIGKILL. The updated sampler reports a process exit
separately from an F9 timeout.

A Release repeat without Vulkan validation reached 288.1 seconds and 79
tours. All 84 sampled relief frames drew terrain before the viewer exited
with SIGKILL. The executor's system-wide OOM-kill count rose from 42 to 44
during the replay. Swap was disabled and available memory fell from
1,928,880 to 1,066,168 KiB. The local executor exposed no cgroup memory
events or kernel log to identify a victim. Its shell imposed no CPU-time
or address-space limit. The counter is consistent with host memory
pressure, but cannot establish why that viewer was killed.

Apply `terrain-endurance` to run one isolated two-hour Trixie Release
session on the PR head at 1920 × 1080. A separate seed cache verifies
US5BOSCD and US5BOSCE. Only raw NOAA archives and portrayal assets are
copied to the replay cache so the viewer itself prepares the charts.
The replay uses Boston Harbor ETOPO, alternating GEBCO grids, 4× MSAA,
96 MiB CPU including 24 MiB preparation, and 128 MiB GPU. In a short
preflight, 96 MiB GPU left only the root drawable alongside the charts.
At 128 MiB, the viewer uploaded detail while still experiencing evictions
and reservation pressure. Use `terrain-endurance-720p` separately for a
30-minute Hawaii terrain-only control with 64 MiB CPU and GPU budgets.

Both runs retain provider digests, available host and cgroup OOM counters,
raw checkpoints and viewer logs. A missing shutdown report, nonzero
current managed KiB, pending reservations, workers still busy, queued jobs
or unconsumed results fail the replay. The shutdown check excludes the
on-disk cache and cumulative peak counters.
[Terrain endurance workflow](../.github/workflows/terrain-endurance.yml)

### Boston chart preparation across consecutive viewer lifetimes

The integrated Release build (`c7eb4a159d12`) completed two consecutive
15-minute sessions at 640 × 400 with the same cache. It used the real
US5BOSCD and US5BOSCE archives, GEBCO terrain with regional Boston inputs,
and the ETOPO replay cache. Each session opened a new viewer and terrain
canvas. The 64 MiB managed CPU budget included a 24 MiB preparation
partition. The managed GPU budget was also 64 MiB.

| Session | Navigation (s) | Vulkan frames | Relief samples with terrain | Chart-visible samples with running or queued preparation | Middle-third home anonymous memory (MiB) | Final-third home anonymous memory (MiB) | Peak process RSS (MiB) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Cold chart cache | 901.8 | 29,940 | 252 / 252 | 168 | 121.32 | 121.05 | 302.05 |
| Reopened chart cache | 903.1 | 28,133 | 252 / 252 | 168 | 111.33 | 109.98 | 294.60 |

Both lifetimes peaked at 46.70 MiB managed CPU and 30.96 MiB managed GPU
and released their managed reservations on shutdown. The detail camera
presented one ENC cell with 127,598 chart triangles. At the distant
checkpoints, the terrain fallback drew outside that chart's coverage.

The first session recorded 17,638 aggregate reservation rejections and
the second 16,718. Neither session reported a chart tile or relief tile
unavailable in GPU memory at a sampled checkpoint. The logs showed repeated
interruptions of the optional offscreen US5BOSCE preparation while another
ENC remained active at the home camera. These runs measured the policy
before adding a debounce to the optional cache warmer.

```sh
python3 tools/stress_terrain_memory.py build/chartplotter ./terrain-boston-lifetimes \
  --cache-dir ./boston-terrain-test-cache --view boston-harbor \
  --bounds=-71.04,42.34,-70.99,42.37 --cell US5BOSCD --cell US5BOSCE \
  --size 640x400 --duration 900 --sessions 2 --sample-every 20 \
  --cpu-mib 64 --gpu-mib 64 --prepare-mib 24
```

### Multisample attachment pressure

At 1920 × 1080 on Lavapipe, the color and depth attachments for requested
4× MSAA fit within a 64 MiB GPU budget but left too little memory for chart
geometry and visible terrain refinements. The Vulkan renderer now applies
the resource manager's existing optional-work headroom rule to multisampled
attachments. Its single-sample depth attachment can use the essential
allocation budget so terrain retains depth testing when MSAA falls back.

The following matched smoke tours used GEBCO and cached ETOPO inputs with
Khronos synchronization validation. The chart pressure column counts
checkpoints where the window reported a chart tile unavailable in GPU memory
in a basemap-only run. A separate Vulkan fixture exercises chart coverage
geometry and terrain at a budget calibrated to the device's attachment
requirements.

| 64 MiB GPU budget | Chart pressure checkpoints | Median terrain draws at active checkpoints | Rejected reservations | Peak managed Vulkan (MiB) |
| --- | ---: | ---: | ---: | ---: |
| Before headroom change | 7 of 7 | 1 | 482 | 63.31 |
| After headroom change | 0 of 7 | 13 | 1 | 31.64 |

Across 32, 64, 96, 128 and 256 MiB after the change, all 36 sampled relief
frames drew terrain. The runs completed without synchronization validation
diagnostics. To replay this pressure case with a dedicated cache containing
the medium GEBCO grid and local Hawaii ETOPO inputs, use an X11 display at
least 1920 × 1080.

```sh
python3 tools/stress_terrain_memory.py build/chartplotter ./terrain-msaa-pressure \
  --cache-dir ./terrain-test-cache --duration 5 --size 1920x1080 \
  --sample-every 1 --step-seconds 0.15 --msaa 4 --cpu-mib 64 --gpu-mib 64 \
  --require-terrain-coverage
```

An X11 follow-up at 64 MiB used the same ETOPO coverage with four live
alternating GEBCO imports. It completed 10 tours and 616 Vulkan frames,
with 80 of 80 relief checkpoints drawing terrain. The ten enlargements
to 1920 × 1080 fell back to single-sample attachments (7.91 MiB). The ten
returns to 1280 × 720 admitted 4× MSAA again (28.13 MiB of attachments).
Peak managed Vulkan usage was 36.33 MiB. The replay completed 42.3 seconds
of navigation, released its managed reservations and passed Vulkan
synchronization validation. The first attempt ended before the next F9
sample after enlarging. A clean rerun collected every sample.

```sh
python3 tools/stress_terrain_memory.py build/chartplotter ./terrain-msaa-resize \
  --cache-dir ./terrain-test-cache --duration 40 --size 1280x720 --resize-to 1920x1080 \
  --sample-every 1 --step-seconds 0.15 --msaa 4 --cpu-mib 64 --gpu-mib 64 \
  --replacement-grid "$terrain_packaged_grid" --replacement-grid "$terrain_medium_grid" \
  --refresh-every 7 --require-terrain-coverage
```

## Thread ownership

| Component | Ownership and handoff |
| --- | --- |
| SDL event loop and renderer | The UI thread drives Vulkan submission and mutates the render scene. Prepared charts and terrain arrive as immutable shared data. Presented picking keeps the referenced CPU objects alive. The renderer releases replaced GPU allocations after the last referencing submission completes. |
| Background chart loader | The loader coordinates viewport requests and preparation through the worker pool. It publishes result state to the UI mailbox under a mutex and posts a wake event after publication. |
| Relief loader | The loader owns its tile and dependency tracking. Source transfers and datum requests have dedicated workers. Normalization jobs use the shared preparation pool and publish immutable height tiles after successful sampling. |
| Raster tile cache | The cache synchronizes resident and pending tiles. Its writer thread drains pending disk work. A worker uses a leased GDAL raster dataset exclusively while decoding a window. |
| SQLite feature store | Each store serializes access to its SQLite connection and statements with the store mutex. Long-lived readers hold a generation reference while using immutable source records. |
| Scheduler and resource accounting | Pool jobs own cancellation tokens and hold admission through reservations. GPU reservations remain with the allocation through fence retirement. Release or cancellation changes available capacity before waiting jobs are notified. |

### Optional ENC preparation while navigating

The single-worker loader waits for a one-second viewport pause before
starting optional offscreen mesh warming and maintenance of pinned cells.
The visible batch publishes completion before the optional maintenance
wait. New viewport requests interrupt that wait. With multiple workers,
the independent cache-warming lane retains its existing schedule.

In matched 60-second Boston Harbor replays, the original loader started
the offscreen cell US5BOSCE 121 times. Deferring only the mesh sweep
reduced the count to 86. Deferring both optional paths reduced it to
zero. The visible cell US5BOSCD prepared once in each run. All three
replays completed 17 tours and drew terrain at all 54 relief-active
checkpoints. The final replay reported chart annotation candidates at
eight of nine home checkpoints. The original reported them at nine
of nine. CPU/GPU p95 changed from 19.77/17.58 to 20.80/18.70 ms in
the single matched pair. This measures eliminated repeated preparation
under this navigation sequence. Interactive frame times and chart
presentation timing can still vary.

The regression fixtures exercise idle warming and pinned-cell
maintenance separately, including eventual offscreen preparation once
navigation stops. The stress reader requests a fresh diagnostic sample
if a background log write interrupts its first sample.

## Integrated validation

The Debian Trixie amd64 and arm64 jobs passed component tests, Vulkan
fixtures, installation, empty-cache terrain startup, and all installed
CLI smoke checks. The arm64 job used software Vulkan. The runtime workflow
passed ASan, UBSan, LSan, TSan, Vulkan synchronization, and the live NOAA,
ELWIS and USACE sanitizer replay. The worldwide visual regression passed.
[Debian Trixie](https://github.com/bareboat-necessities/bbn-chartplotter/actions/runs/49169019515) ·
[Runtime reliability](https://github.com/bareboat-necessities/bbn-chartplotter/actions/runs/49169019509) ·
[Worldwide visual regression](https://github.com/bareboat-necessities/bbn-chartplotter/actions/runs/49169019492)

The separate local provider replay exercised Brazil and Peru under ASan,
UBSan and Vulkan synchronization validation. Its eight rendered screens
matched their Release counterparts byte for byte. The six CodeRabbit
inline threads were resolved when inspected on the pull request.
[PR #105](https://github.com/bareboat-necessities/bbn-chartplotter/pull/105)

### Earlier packaged real-provider replay

The Debian Trixie amd64 Release viewer with SHA-256 prefix
`28ef22e9220b` ran the local-seed vector and raster checks at 640×400.
The package binaries produced from `8e8d20f` and `3300bfd` matched
byte for byte. Replays used software Vulkan with Khronos synchronization
validation and two Lavapipe workers. The fixture scripts prepared the
original provider archives into fresh caches with offline mode enabled
and proxy settings that reject uncached requests. No Vulkan validation
diagnostic was reported.

| Provider and area | Vulkan captures | Matched reference |
| --- | ---: | --- |
| NOAA Boston Harbor, US5BOSCD and US5BOSCE | 5 | Byte-identical |
| ELWIS Koblenz and Mainz | 10 | Byte-identical |
| USACE Pittsburgh and Cincinnati | 10 | Byte-identical |
| Brazil DHN sheet 1501 | 4 | Byte-identical |
| Peru DIHIDRONAV sheet 2235 | 4 | Byte-identical |

The comparison reused the earlier integrated real-provider snapshots
listed above. The exact `290ace73` package also reproduced all five
Koblenz snapshots byte for byte. Both `290ace73` and the final package
prepared 2,378 Boston Harbor soundings, 1,233 render batches, and
291,318 triangles. Matched `chart-query` output for the tested corridor
and the separate sounding, depth contour, wreck, and underwater rock
queries was byte-identical, including depth values, metadata, and exact
coverage-gap evidence.

| Replay group | Managed CPU | Decoded chart cache | Preparation | Managed Vulkan |
| --- | ---: | ---: | ---: | ---: |
| ELWIS | 128 MiB | 48 MiB | 48 MiB | 96 MiB |
| USACE, NOAA, and Brazil | 320 MiB | 192 MiB | 64 MiB | 128 MiB |
| Peru | 448 MiB | 192 MiB | 192 MiB | 128 MiB |

Pass these settings to the viewer through a wrapper using
`--managed-cpu-mib`, `--chart-cache-mib`, `--prepare-memory-mib` and
`--gpu-memory-mib` to repeat the provider scripts above. The 48 MiB
decoded cache rejected one Pittsburgh mesh. The 64 MiB preparation
budget rejected the Peru archive before extraction because the RAR
reader reserves 128 MiB for its dictionary and filter buffer. Both
providers completed at the larger budgets in the table.

### Release verification after the cancellation fix

The `8c8e0b4` Trixie amd64 package has viewer SHA-256
`f1cf21ef5bdd7387168f3f48fa793d301e8cce403a9872c1a7d63a67200012f9`.
All 33 provider captures were regenerated with the same source
archives, budgets and Vulkan synchronization checks. Each matched its
reference byte for byte. The Trixie ASan and UBSan build repeated the eight
Brazil and Peru captures with identical results. Local LeakSanitizer could
not attach to the process threads. Hosted leak checks passed on the CPU,
Vulkan and live NOAA, ELWIS and USACE fixtures.

A separate 47.6-second Boston replay exercised the new cancellation path
at 1920 × 1080 with the same managed budgets as the hosted Boston replay.
It completed 12 tours, three live grid replacements and 453 frames.
All 36 sampled relief-active frames drew terrain. All six home checkpoints
reported chart candidates. The viewer closed in 161 ms with zero current
managed allocations, pending reservations, queued jobs or results.

[Debian packages and CLI](https://github.com/bareboat-necessities/bbn-chartplotter/actions/runs/49179281072) ·
[Sanitizers and live charts](https://github.com/bareboat-necessities/bbn-chartplotter/actions/runs/49179281151) ·
[Worldwide visual regression](https://github.com/bareboat-necessities/bbn-chartplotter/actions/runs/49179280984) ·
[Matched timings](terrain-final-software-validation.md#release-check-after-the-cancellation-fix)
