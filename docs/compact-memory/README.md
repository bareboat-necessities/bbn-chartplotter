# Chart memory and frame measurements

The baseline is main at `4bc65a8872ff308479375ab9c8fa2bb2f4228e05`, also the reviewed revision. The large change was on dense charts. The New York view used **50.9 MiB less process RSS** at steady state. Lahn used 3.4 MiB less. OSM and terrain process RSS rose 0.45 MiB and 6.5 MiB respectively. These figures describe individual workloads.

## Method

Debian 13 amd64, GCC 14.2, libstdc++, GDAL 3.10.3, Release, AMD EPYC 9V74 virtual machine. Mesa Lavapipe reported llvmpipe with LLVM 19.1.7. The Linux test adapter creates a Vulkan headless surface for SDL's dummy window driver. It does not replace any render code. Four Mesa threads, two preparation workers, offline, default day palette, 960 × 640, 100 requested frames. No physical Pi or discrete GPU measurements.

Each of three pairs alternates build order. Each process starts fresh. Preparation uses a new cache per build per pair with one German and three NOAA cells. NY and Lahn reopen those meshes, OSM uses the same prebuilt High cache, and Alaska uses packaged worldwide elevation with a fresh cache. The Linux filesystem cache is shared. Motion reopens NY and injects 30 SDL key events over three cycles of pan, rotation, tilt, zoom, unit and declutter changes. Event delivery follows successful presents.

Tables show medians across runs. RSS and PSS are KiB sampled from `smaps_rollup` approximately every 50 ms, taking the median of the second half excluding shutdown for each viewer. Preparation reports the kernel's `wait4` high-water RSS and highest sampled PSS. The application reports **peak** managed reservations for each category. Software Vulkan allocations can also appear in process RSS. Do not sum these columns. [Raw viewer and preparation samples](samples.json) include timings and individual resource counters.

## Viewer residency and Vulkan

Each cell gives baseline → candidate in KiB. The decoded column covers charts, basemaps or height tiles as applicable.

| View | Process RSS | Process PSS | Managed CPU peak | Decoded peak | GPU geometry | GPU textures | GPU staging |
|---|---:|---:|---:|---:|---:|---:|---:|
| NY Harbor | 230922 → 178768 | 218703 → 166549 | 78086 → 37039 | 59396 → 18424 | 16384 → 6144 | 12288 → 12288 | 12272 → 12272 |
| NY motion | 236530 → 183140 | 223213 → 170923 | 78086 → 37039 | 59396 → 18424 | 22528 → 6144 | 12288 → 12288 | 12272 → 12272 |
| Lahn | 145436 → 141916 | 133217 → 129699 | 18301 → 16145 | 2960 → 804 | 4096 → 2048 | 12288 → 12288 | 12272 → 12272 |
| OSM High | 106804 → 107268 | 94475 → 94940 | 2512 → 1414 | 1515 → 380 | 4226 → 2688 | 11 → 11 | 2400 → 2400 |
| Gulf of Alaska | 134932 → 141622 | 122698 → 129385 | 701 → 698 | 347 → 276 | 2063 → 2063 | 567 → 567 | 2400 → 2400 |

The OSM view loaded two pages, four compressed frames and 157,194 compressed bytes on both builds. The basemap-specific counters reported 1,551,224 → 389,336 decoded bytes and 2,100,064 → 524,288 GPU bytes. GPU geometry in the table includes other geometry and page slack. NY vector uploads fell from 15,823,488 to 4,247,912 bytes. The OSM process RSS changed by 464 KiB despite smaller buffers. Terrain residency varied between launches. The height-tile counter fell by 71 KiB, too little to explain the process-level variation.

## Time

Milliseconds from `--profile`, including presentation on software Vulkan. Columns report the median of the per-run percentiles and average CPU command recording time.

| View | CPU p50 | CPU p95 | GPU p50 | Record |
|---|---:|---:|---:|---:|
| NY Harbor | 32.88 → 26.56 | 42.71 → 34.50 | 32.27 → 25.70 | 0.29 → 0.47 |
| NY motion | 35.72 → 27.43 | 48.15 → 38.55 | 34.41 → 26.31 | 0.28 → 0.64 |
| Lahn | 13.15 → 8.35 | 21.11 → 10.66 | 12.92 → 8.09 | 0.07 → 0.07 |
| OSM High | 5.01 → 5.02 | 7.72 → 9.84 | 4.84 → 4.79 | 0.03 → 0.02 |
| Gulf of Alaska | 20.43 → 20.35 | 33.08 → 27.57 | 19.94 → 19.92 | 0.11 → 0.14 |

Separate vertex bindings limit draw merging across pages. NY averaged about 548 → 602 draws, adding 0.18 ms of command recording. The solid and uniform pipelines skip atlas filtering. The OSM pipeline resolves its one packed draw color directly from the palette token. Its median frame time was effectively flat, with p95 up 2.12 ms in these short runs.

## Preparation

| Four loose cells, new cache | Baseline | Candidate |
|---|---:|---:|
| Peak RSS, KiB | 90,608 | 86,344 |
| Sampled peak PSS, KiB | 87,447 | 81,045 |
| Managed CPU peak, KiB | 84,425 | 72,153 |
| Managed preparation peak, KiB | 69,848 | 69,848 |
| Wall time, s | 3.584 | 3.535 |

The preparation loader releases the 12,272 KiB atlas pixel buffer after verifying and caching the atlas. It retains the layout, colors and surface classes. The scheduler's worker reservations stayed the same. Peak RSS fell by less than the atlas size because building the atlas still needs its pixels.

The repository's [separate cached-package benchmark](preparation.csv) used the three NOAA ZIPs, two workers and three alternating pairs. Cold preparation took 2.830 → 2.702 s with peak RSS 88.7 → 84.1 MiB. Warm verification took 0.102 → 0.101 s with 54.9 → 54.5 MiB. Reportrayal with changed safety settings took 2.235 → 2.326 s with 75.0 → 64.7 MiB. All warm opens did zero source reprocessing. Safety changes re-portrayed all three cells from indexed records.

The four cells generated 3,264 point triangles in **14 visibility runs**. At 40 bytes per visibility and 96 per controller, the prior logical metadata was 443,904 bytes across the batches. The new 152-byte records use 2,128 logical bytes. The largest batch had 1,520 triangles. Peak run vector capacity in any one batch was 1,216 bytes. These are preparation counts. Spool rows additionally split on source and at 256 triangles. No renderer savings are attributed to these runs.

## Allocation and geometry probes

Seven alternating pairs using ordinary C++ `operator new` calls and the net change in glibc `malloc_usable_size` at each retention point. C and over-aligned allocations are outside this probe. Counts include all ordinary C++ allocations in the operation. The feature read includes geometry. [Raw probe results](allocations.csv).

| Operation | Calls | Retained usable bytes | Time, ms |
|---|---:|---:|---:|
| Eight live jobs after pattern warmup | 2264 → 48 | 209856 → 4624 | 3.145 → 2.822 |
| US4NY1AQ feature model, warm GDAL | 629455 → 494458 | 70651968 → 43857928 | 320.649 → 307.704 |
| Decode all four meshes | 20407 → 20361 | 63931848 → 19781888 | 37.703 → 40.595 |
| Eight snapshots of 32 synthetic regional sources | 1032 → 8 | 166704 → 6224 | 0.085 → 0.002 |
| Index 512 distinct raster keys with one shared pixel buffer | 5126 → 4614 | 144216 → 99944 | 0.754 → 0.833 |

Full mesh decoding took 2.9 ms longer in this sample. Individual times ranged from 36.9–45.5 ms before and 34.7–81.1 ms after. Raster lookup verified all 512 keys. The probe isolates index overhead from image decoding and disk I/O.

* US4NY1AQ returned 31,648 records with capacity 32,768, 149 type strings, 75,793 links, one association string and four role strings including empty values. 8,934 records had conversion explanations. Both reads held 408,669 source and normalized fields with 197 distinct names. Capacity fell from 511,595 to 410,936 fields. Only 11,733 names exceeded the 15-byte libstdc++ short-string limit.
* On amd64 the attribute, feature and link sizes changed from 72/288/136 to 48/224/64 bytes. A pointer-sized owning ID fits the 48-byte attribute layout. The fixed crosswalk dictionary is immutable. Extension dictionaries are private to reads, capped at 4,096 entries of up to 256 bytes. Retained names own their entries independently. Unchanged large buffers share one immutable owner within a feature. Scalars and small values stay inline.
* 3,293 tiles, 13,499 layout ranges, 1,935,234 corners and 645,078 triangles were preserved. Vertex and index capacity fell from 61,927,488 to 17,606,296 bytes. The tile header grew from 192 to 240 bytes. The new streams contain 847,499 solid vertices with 1,610,304 indices, 44,008 general vertices with 75,978 indices and 41,492 complete glyphs. Each glyph uses 64 bytes in place of 192 expanded bytes, retaining every rotated corner. Split or clipped pages stay indexed. The shader generates the six shared quad corners. Basemap positions use two floats with a palette token per draw.
* HeightTile fell from 3,864 to 2,880 bytes. Four explicit surface classes need 307 bytes for 1,225 samples, saving 918 bytes independent of elevation. Implicit attribution can avoid another 1,225 bytes when every sample agrees with the inferred owner. Signed heights, shared topology, CDLOD, exaggeration and palettes are unchanged.
* Four eight-character cell IDs already fit inline. Four 64-character fingerprints represented 256 characters for one copy of each. Selection borrows the residency map. Changing ownership across activation and retries offered little here. The catalogue had 217 duplicate rule keys including 77 long keys, 8,666 bytes of key objects and external capacity before hash nodes. Those maps are shared across jobs. We left those keys and additional lookup-table replacements alone. This workload did not demonstrate a material gain from more indexing changes.

## Visual comparison

All 15 baseline/candidate PNG pairs were byte-identical, including each replay's final frame. Each comparison below links the common output. The four generated mesh files also matched by SHA-256. Persistent formats are unchanged. The mark spool is private to the current preparation job. There is no cache migration or compatibility reader.

| New York Harbor | Lahn, Germany |
|---|---|
| [![NY Harbor](ny.png)](ny.png) | [![Lahn](lahn.png)](lahn.png) |
| OSM High, New York | Gulf of Alaska, 68° tilt |
| [![OSM High](osm.png)](osm.png) | [![Alaska](terrain.png)](terrain.png) |

Both builds reported GDAL warnings about S-57 attribute 17103 and `wtwdis` in the Lahn input. Exact round-trip tests cover unknown national fields supplied to the feature model. They cannot establish recovery of fields discarded upstream by GDAL. OSM data © OpenStreetMap contributors, ODbL. Terrain uses the packaged GEBCO data described in [the data notice](../../assets/GEBCO-NOTICE.md).

## Reproduce

Use a fresh shell in the candidate checkout with the repository's Debian build dependencies, Mesa Vulkan, Python 3, curl, tar, unzip and Git. The script creates isolated cache directories and expects an unused results path. NOAA refreshes its URLs. Keep the original packages to reproduce exact counts and verify hashes before comparing.

```bash
set -eu
src=$PWD
root=$(mktemp -d)
git worktree add --detach "$root/main" 4bc65a8872ff308479375ab9c8fa2bb2f4228e05
cd "$root"
mkdir -p samples/high raw/noaa raw/portrayal
for cell in US4NY1AQ US5NYCBG US5NYCDG; do
  curl -fLsS "https://www.charts.noaa.gov/ENCs/$cell.zip" -o "samples/$cell.zip"
  unzip -q "samples/$cell.zip" -d "samples/$cell"
  cp "samples/$cell.zip" raw/noaa/
done
curl -fLsS 'https://www.elwis.de/DE/dynamisch/IENC/File:WW28_2024-12-17_130_137:%20Lahn' -o samples/Lahn.zip
unzip -q samples/Lahn.zip -d samples/Lahn
curl -fLsS https://codeload.github.com/iho-ohi/S-101_Portrayal-Catalogue/zip/05063500e898544c90078ab78a61efc72b7e62f3 -o samples/PC.zip
cp samples/PC.zip raw/portrayal/Signed101_PC_2.1.0.zip
curl -fLsS https://github.com/chartcatalogs/shapefiles/releases/download/2024.4/basemap_high.tar.xz -o samples/osm.tar.xz
sha256sum -c "$src/docs/compact-memory/inputs.sha256"
tar -xJf samples/osm.tar.xz -C samples/high

# Only the standalone probe needs to read the baseline's vector capacity.
# Leave all baseline libraries and the viewer unchanged.
sed '/bytes += tile.vertices.capacityBytes();/,/format\[2\] +=/c\            bytes += tile.vertices.capacity() * sizeof(Vertex);' \
    "$src/tools/benchmark_chart_memory.cpp" >main/tools/benchmark_chart_memory.cpp
tail -n 2 "$src/CMakeLists.txt" >>main/CMakeLists.txt
cmake -S main -B base -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake -S "$src" -B compact -G Ninja -DCMAKE_BUILD_TYPE=Release
for build in base compact; do
  cmake --build "$build" -j4 --target chartplotter chart-memory-benchmark
done
base/chartplotter --cache-dir "$root/osm-cache" --import-basemap "$root/samples/high" --offline --prepare-jobs 4 --profile
c++ -std=c++20 -shared -fPIC "$src/tools/benchmark_headless.cpp" -o benchmark.so $(pkg-config --cflags --libs sdl2 vulkan) -ldl
(
  export VK_DRIVER_FILES=$(find /usr/share/vulkan/icd.d -iname 'lvp*json' | head -1)
  export SDL_VIDEODRIVER=dummy LD_PRELOAD="$root/benchmark.so" LP_NUM_THREADS=4
  python3 "$src/tools/compare_chart_memory.py" base/chartplotter compact/chartplotter samples osm-cache paired --replay
  python3 "$src/tools/compare_chart_memory.py" base/chartplotter compact/chartplotter samples osm-cache longer --world-only --frames 300 --repeat 4
)
python3 "$src/tools/benchmark_preparation.py" base/chartplotter compact/chartplotter \
  --cache-dir raw --mode enc --jobs 2 --runs 3 --stage-profile --safety-reopen
for i in {0..6}; do
  order="base compact"
  if ((i % 2)); then order="compact base"; fi
  for build in $order; do
    cache=paired/before-0/cache
    if [[ $build == compact ]]; then cache=paired/after-0/cache; fi
    mapfile -t meshes < <(find "$cache" -name '*.mesh' | sort)
    "$build/chart-memory-benchmark" samples/PC.zip "$(find samples/US4NY1AQ -name '*.000')" "${meshes[@]}"
  done
done
cmake --build compact -j4 --target all cache-reader-robustness
xvfb-run -a ctest --test-dir compact -j4 --output-on-failure
compact/cache-reader-robustness 4096 5248590
compact/cache-reader-robustness 4096 20261211
```

For Vulkan synchronization validation set `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation` and `VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT`. Run `compact/relief-render-tests` and repeat the paired viewer command with `--repeat 1` and a fresh output directory. The PR also runs the repository's Trixie arm64 software tests, Valgrind and ASan/UBSan mutation workflows.
