# Chartplotter benchmarks

Use the same build, driver, display dimensions, chart editions and portrayal settings for each run. Record the cache state and the device. A software Vulkan run includes CPU work that a Raspberry Pi or a discrete GPU handles differently.

## Cached chart and preparation

Download Boston Harbor once, then measure the same view offline. The first two commands populate the cache. Time the third command separately.

```sh
chartplotter --prepare-catalogue
chartplotter --cell US5BOSCD --prepare-only
chartplotter --offline --cell US5BOSCD --size 1280x800 --frames 120 --profile
```

`--profile` reports frame times, draw counts, peak allocations, preparation activity and device wait time at shutdown. GPU timing depends on timestamp support. Press **F9** in the viewer for visibility, CPU and Vulkan memory, and Linux process RSS. RSS includes driver and library allocations. Do not add it to the managed memory totals.

For bulk preparation, use a dedicated cache with a known set of chart packages and terrain sources. Run each command twice to distinguish work on missing data from verification of prepared data.

```sh
chartplotter --offline --prepare-cached --prepare-jobs 8 --profile
chartplotter --offline --prepare-cached-relief --prepare-jobs 8 --profile
```

Compare the requested worker count with peak simultaneous jobs and waits for memory. Summed job time includes waits and can exceed elapsed time when jobs overlap. Use process CPU time to assess CPU utilization. For object inspection, run the interactive viewer with `--profile` and select the same objects in each trial.

## Full vector collections

In GitHub Actions, open [Regional vector preparation](https://github.com/bareboat-necessities/bbn-chartplotter/actions/workflows/vector-preparation.yml), choose **Run workflow**, and select a region. The workflow runs only on request. The default is Japan OSEA. Europe OSEA and NOAA USA are also available.

The job builds Release, creates an empty cache, prepares the IHO catalogue and downloads one entire collection. It times two separate offline processes with four preparation workers. The cold pass builds the index and meshes. The warm pass verifies the same cache without rebuilding meshes. Download and catalogue setup times appear separately. The test compares the installed cell IDs and manifests with the expected collection after each pass. The job summary gives wall time and the artifact retains logs, IDs and memory figures for seven days.

Japan must finish within **120 seconds cold** and **5 seconds warm** on the hosted Linux runner. The other regions report times without a performance limit. To repeat locally with Bash, Python 3 and GNU time, run from the repository root with sufficient free space. The script removes its temporary cache on exit.

```sh
bash tools/storage/regional-preparation.sh build/chartplotter osea-japan
```

[18 December 2026 measurements](https://github.com/bareboat-necessities/bbn-chartplotter/actions/runs/50341702838) from commit `10e12c4` used separate four-core x86-64 runners with Debian Trixie. Each row represents one run, before geometry schema creation was combined with the first write. Cache sizes include source packages. These runs used fresh application caches without flushing the OS page cache.

| Collection | Cells ready | Download | Cold | Warm | Final cache |
|---|---:|---:|---:|---:|---:|
| Europe OSEA | 19,281 / 19,281 | 31.68 s | 522.69 s | 19.23 s | 27 GiB |
| NOAA USA ENC | 7,114 / 7,114 | 61.92 s | 497.41 s | 8.06 s | 19 GiB |

## NOAA ENC within 150 NM of the Statue of Liberty

Open [NOAA ENC preparation – Statue of Liberty](https://github.com/bareboat-necessities/bbn-chartplotter/actions/workflows/noaa-liberty.yml) and choose **Run workflow**. This manual job runs independently of Japan. To run it locally, use the same prerequisites as above.

```sh
bash tools/storage/regional-preparation.sh build/chartplotter noaa-liberty
```

The job downloads NOAA ENCs within 150 NM of 40.6892° N, 74.0445° W into an empty cache with relief disabled. It checks the radius selection against the downloaded ZIPs and verifies all installed cells and manifests after each offline `--prepare-cached` pass. With four workers, the cold pass must finish within **90 seconds** and the warm pass within **2 seconds**. A warm mesh rebuild also fails the job. Catalogue setup, download and coverage checks are timed separately.

The [calibration run](https://github.com/bareboat-necessities/bbn-chartplotter/actions/runs/50346948791) downloaded 737 cells in 7.81 seconds and prepared all 737 in 47.99 seconds cold and 0.23 seconds warm. The live NOAA selection can change.

## Dynamic overlays

```sh
chartplotter --overlay-benchmark --frames 60
```

The scene contains 1,000 simulated AIS targets, a 100,000-point track, routes and a raster. Each phase warms both Vulkan frame buffers, then measures one change at a time. The four changes are an ownship move, a single AIS target move, a raster update and a camera pan.

Compare CPU update and projection times, frame time, rebuilt meshes and vertices, uploaded bytes, draw calls, chart and relief uploads, resource-limited overlays and peak managed memory.

## Basemap installation

```sh
cache=$(mktemp -d "$HOME/bbn-basemap.XXXXXXXX")
echo "$cache"
chartplotter --cache-dir "$cache" --install-basemap all --profile
chartplotter --cache-dir "$cache" --basemap-status
```

The first line creates an empty cache. Repeat only the two `chartplotter` commands to measure reuse. Capture the edition, download times, number of decoders, extraction time, preparation time and final storage. To isolate concurrency, vary `--download-jobs` and `--prepare-jobs` separately. The installer follows the [upstream catalogue](https://raw.githubusercontent.com/chartcatalogs/catalogs/master/OSMSHP_Catalog.xml).

The following sizes are for the [2024.4 shapefiles](https://github.com/chartcatalogs/shapefiles/releases/tag/2024.4). They exclude prepared databases, temporary files and any edition retained during an update. Display thresholds follow the [OpenCPN scale table](https://opencpn-manuals.github.io/main/api-docs/shapefile__basemap_8cpp_source.html#l00193).

| Resolution | Initial scale denominator D | Archive bytes | Extracted source bytes |
| --- | ---: | ---: | ---: |
| Crude | D > 15,000,000 | 1,832,160 | 6,173,810 |
| Low | 1,000,000 < D ≤ 15,000,000 | 4,533,544 | 19,055,695 |
| Medium | 300,000 < D ≤ 1,000,000 | 13,364,844 | 43,919,994 |
| High | 10,000 < D ≤ 300,000 | 137,179,220 | 356,166,261 |
| Full | D ≤ 10,000 | 633,899,372 | 1,892,749,267 |

At 1:1,000,000 the viewer starts at Medium. During zoom it uses 15% hysteresis to avoid switching back and forth. Zooming in from Low selects Medium at 1:850,000. Zooming out from Medium returns to Low only when D exceeds 1,150,000. Use the same starting view and zoom direction for comparisons.

Crude through High total about 157 MB compressed. Full adds about 634 MB compressed and 1.89 GB extracted. See the [archive extraction benchmark](basemap-visual-validation.md#archive-extraction-benchmark) for the test procedure.

## Measurements and reproduction

| Workload | Reports |
| --- | --- |
| Chart preparation, viewer memory and frame times | [Chart memory](compact-memory/README.md) and [cached package results](compact-memory/preparation.csv) |
| Feature database and European chart storage | [Storage measurements](feature-storage.md) and [OSEA 4 workload](feature-storage.md#reproduce-the-osea-4-workload) |
| Raster scaling | [Zoom and pan replay](raster-scaling.md#motion-replay) and [timing and storage](raster-scaling.md#timing-and-storage) |
| Chart detail by scale | [Matched views and frame measurements](scale-portrayal-validation.md) |
| Terrain rendering | [Renderer replay](terrain-benchmarks.md), [land and shelf detail](terrain-surface-benchmarks.md) and [software Vulkan results](terrain-final-software-validation.md) |
| Worldwide relief | [Grid downloads and native reads](world-relief-benchmarks.md) and [Raspberry Pi 4 and 5 runs](world-relief-benchmarks.md#opt-in-raspberry-pi-4-and-5-benchmark) |
| Long sessions | [Terrain navigation and memory](runtime-reliability.md#long-terrain-navigation-and-memory) |

## Scale comparisons

The two New York comparisons use identical charts, camera settings and basemap data within each pair. Compare how many local aids, names and individual soundings are visible at each scale.

![New York and the US East Coast at 4,610 ground metres per pixel before and after decluttering](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/scale-portrayal/new-york-4610-mpp-comparison.png)

![New York Harbor at 10 ground metres per pixel before and after decluttering](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/scale-portrayal/new-york-10-mpp-comparison.png)

[Gulf of Mexico comparison](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/scale-portrayal/gulf-4610-mpp-comparison.png) · [Matched New York Harbor OpenCPN reference](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/scale-portrayal/new-york-10-mpp-opencpn-comparison.png)

[Viewer settings and resource limits](user-guide.md#resource-limits) · [Build and test](development.md) · [README](../README.md)
