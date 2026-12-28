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

For `--prepare-cached`, automatic preparation memory grows toward 48 MiB per worker. Growth is limited to one eighth of physical RAM and 1 GiB. Explicit preparation or managed CPU limits disable this increase. The loader queues OSEA cells until their estimated decoder and buffer space fits. SQLite feature writes still share one writer. Use `--profile` to check the budget, scan time, parallel time, serial retries and, on POSIX, average CPU cores used during ENC preparation. Installed basemaps run separately before the ENC scan.

Compare the requested worker count with peak simultaneous jobs and waits for memory. Summed job time includes waits and can exceed elapsed time when jobs overlap. Use process CPU time to assess CPU utilization. For object inspection, run the interactive viewer with `--profile` and select the same objects in each trial.

## 80 NM preparation benchmarks

Choose **Run workflow** in either manual test.

- [Regional vector preparation](https://github.com/bareboat-necessities/bbn-chartplotter/actions/workflows/vector-preparation.yml) defaults to Japan OSEA around Tokyo Bay (139.8° E, 35.5° N). Select ARM64 to run on a hosted ARM machine.
- [NOAA ENC preparation – Statue of Liberty](https://github.com/bareboat-necessities/bbn-chartplotter/actions/workflows/noaa-liberty.yml) covers NYC (74.0445° W, 40.6892° N) independently.

Each job builds Release, prepares the IHO catalogue and downloads chart packages with `--download-radius` and relief disabled into an empty cache. The radius applies only to downloads. Every cell in the downloaded packs is included, even when an OSEA pack extends outside the circle. Two offline `--prepare-cached` processes default to four workers. Set `PREPARE_JOBS` for the shell script or select the worker count in Regional vector preparation. The cold pass builds the index and meshes. The warm pass must reuse them. Both passes must publish the expected cells with valid manifest paths. Catalogue setup, download and coverage checks are timed separately. Logs and resource measurements are retained for seven days.

| [ARM64 calibration](https://github.com/bareboat-necessities/bbn-chartplotter/actions/runs/50380101587) | Cells | Cold | Cold limit | Warm | Warm limit |
|---|---:|---:|---:|---:|---:|
| Tokyo Bay OSEA | 716 | 15.62 s | 24 s | 0.16 s | 0.50 s |
| NYC NOAA ENC | 350 | 25.61 s | 40 s | 0.21 s | 0.50 s |

These are single runs on hosted Linux runners. Raspberry Pi storage and CPU performance can differ. Live catalogue contents can change. To repeat locally with Bash, Python 3 and GNU time, run either command from the repository root. The script removes its temporary cache on exit.

```sh
bash tools/storage/regional-preparation.sh build/chartplotter osea-japan
bash tools/storage/regional-preparation.sh build/chartplotter noaa-liberty
```

## Full vector collections

Select `osea-japan-full`, `osea-australia`, `osea-europe` or `noaa-usa` in Regional vector preparation or pass that name to the same script. These runs verify coverage and warm reuse without applying the radius time limits. The `osea-japan` option still selects the Tokyo Bay radius.

[Paired four-worker ARM64 run](https://github.com/bareboat-necessities/bbn-chartplotter/actions/runs/50380101587/job/155430141933) over all 19,281 European OSEA cells compared the same download on a hosted Linux runner. Cold preparation fell from 569.79 to 505.87 seconds and warm verification from 28.55 to 25.84 seconds. Cold process output fell from 72.3 to 39.9 GiB. The two runs matched on mesh hashes, 7,496,953 records, spatial counts and six text searches.

Regional vector preparation also offers full Europe OSEA and NOAA USA downloads without performance limits.

[18 December 2026 measurements](https://github.com/bareboat-necessities/bbn-chartplotter/actions/runs/50341702838) from commit `10e12c4` used separate four-core x86-64 runners with Debian Trixie. Each row represents one run, before geometry schema creation was combined with the first write. Cache sizes include source packages. These runs used fresh application caches without flushing the OS page cache.

| Collection | Cells ready | Download | Cold | Warm | Final cache |
|---|---:|---:|---:|---:|---:|
| Europe OSEA | 19,281 / 19,281 | 31.68 s | 522.69 s | 19.23 s | 27 GiB |
| NOAA USA ENC | 7,114 / 7,114 | 61.92 s | 497.41 s | 8.06 s | 19 GiB |

### Raspberry Pi 5 storage targets

Run one command from a working directory on the device being tested. Substitute the absolute paths to the script and Release executable. Allow at least 35 GiB free for the collection and temporary files. The script requires GNU time and Python 3.

```sh
bash /path/to/tools/storage/regional-preparation.sh /path/to/chartplotter osea-europe nvme
bash /path/to/tools/storage/regional-preparation.sh /path/to/chartplotter osea-europe microsd
```

Each command downloads all of Europe into a separate temporary cache under the working directory. Only the first offline four-worker preparation counts toward the limit. NVMe must finish in less than 600 seconds and microSD in less than 1,500 seconds. Both passes must publish all cells and the warm pass must reuse the meshes. Omitting the storage argument keeps the full Europe run untimed for pass/fail purposes.

Verify the printed board model and mount before comparing results. The argument selects the time limit. It does not move the cache or select hardware. The script deletes the temporary cache on exit and keeps logs and timings under `preparation-report/osea-europe-<storage>/`. On Linux, `fs_outputs` counts 512-byte units charged to the process, including temporary writes. Physical device traffic can differ.

For comparisons on flash storage, record cold `fs_outputs`, elapsed time, peak resident memory and the number of cells together. A warm pass can reuse the final meshes even if building them required extensive temporary writes. The [full Europe comparison](https://github.com/bareboat-necessities/bbn-chartplotter/pull/177) separates regular Release timings from file-level tracing.

Prepared vector meshes use `enc-pages-18`, which stores light rings, sector arcs and short sector legs at their display size. Since `enc-pages-17`, rocks, wrecks and obstructions are ranked by depth, so that crowded views keep the most dangerous one. Installed packs with `enc-pages-16` or `enc-pages-17` meshes still open. Until the pack is rebuilt, both keep the earlier ring size, and the overlapping hazards of `enc-pages-16` are not ordered by depth. After upgrading, run `chartplotter --prepare-cached` to rebuild meshes from the existing charts. The inventory format is unchanged. New feature databases use schema 11. It stores [edge references](feature-storage.md#edge-references) for S-57 features, packed soundings and [dictionary-compressed payloads](feature-storage.md#payload-dictionaries), in addition to the [OSEA boundaries as runs of their polygons](feature-storage.md#derived-boundaries) of schema 10. Existing schema 9 and 10 databases remain usable. Mesh blocks store differences between unsigned bit patterns in separate byte planes before Zstandard compression. This preserves the exact vertex positions, triangle order and feature references.

Line and pen strokes are quads of six corners that repeat one colour, texture coordinate and width. Since `enc-pages-15` such a quad is stored as one segment: its start, its direction and the residual of its side offset against four predicted widths. Other triangles keep the corner dictionary. Decoding restores the same four vertices and six indices bit for bit. In a grouped Japan preparation the meshes fell from 633 to 448 MB, and NOAA New York harbour meshes fell from 194 to 153 MB.

Bulk preparation does not write the reusable area geometry database. Only a later recompilation reads it, and the viewer creates it then. In a Japan cache it held 13% of the bytes and needed several syncs per cell. A grouped preparation that previously made 6,719 syncs, 6,136 of them for that database, now makes 581. Nearly all of these are SQLite commits of the feature shards and the inventory. NOAA generations hard-link the cached archive instead of copying it when the archive is inside the cache directory.

| Grouped preparation | Before | After |
| --- | --- | --- |
| Japan OSEA, 1,633 cells, final cache | 1.7 GB | 1.2 GB |
| Japan bytes written | 2.22 GB | 1.67 GB |
| Japan CPU time | 139 s | 80 s |
| NOAA New York harbour, 350 cells, final cache | 679 MB | 566 MB |
| Japan, modelled slow board and microSD | 183 s | 116 to 122 s |

The modelled board limits the container to 1.2 CPUs, 20 MB/s and 400 write operations per second and adds 15 ms to every sync call. It is not a substitute for a run on a Raspberry Pi. With an existing feature database, the same Japan cells are also grouped. Before, each was published separately with about 15 syncs.

| Japan OSEA, 1,633 cells, existing feature database, modelled board | Before | After |
| --- | --- | --- |
| Sync calls | 25,413 | 172 |
| Bytes written | 3.44 GB | 2.73 GB |
| Time | 440 s | 144 s |

For these runs one cell was prepared first, and the remaining 1,632 were new. A NOAA New York harbour cache with one prepared cell made 122 syncs for the other 349. The replayed records of every dataset and all mesh files matched those of a fresh grouped preparation.

Bulk preparation can reserve up to 38 MiB of optional buffers per active OSEA worker and 34 MiB per S-57 worker within the existing preparation budget. This includes up to 8 MiB of normalized records shared by indexing and portrayal. Overflow uses independently compressed 64 KiB blocks. Dense S-57 cells use a larger share of the portrayal buffer for symbols and labels. Smaller reservations and spill files allow work to continue under memory pressure.

The bulk feature writer requests a 32 MiB page cache when the CPU memory budget outside the temporary pool is at least 256 MiB. The shards divide it equally. A 128 MiB cache reduced grouped Japan feature file writes from 801 to 714 MB and syncs from 581 to 499, but the modelled microSD run took 138 s instead of 122 s. The writes moved from spills during the group into its commit, which every worker waits for. The bulk feature index writer in WAL mode checkpoints after 65,536 WAL pages (256 MiB at 4 KiB per page). A long-lived reader can allow the WAL to grow beyond this threshold. SQLite uses full synchronization at commit, except in the grouped preparation of an existing database and for the progress reports described below.

For a fresh default feature database, multi-worker `--prepare-cached` runs with at least 64 cells, all NOAA ENC or OSEA, use the SQLite rollback journal for the initial load. A fully synchronized transaction covers up to 192 cells for OSEA alone or 64 cells when NOAA is included. The smaller groups bound the number of NOAA archive locks and coverage spools held through publication. After the feature commit, one inventory transaction publishes the group. Failed validation or a conflicting publication rolls the entire inventory transaction back. This avoids writing every newly allocated page to both the WAL and the database. On a group failure the loader retries individually. After interruption, rerun the same command to resume. See [the paired storage measurements](https://github.com/bareboat-necessities/bbn-chartplotter/pull/178).

When the default feature database already exists, for example after the viewer prepared some charts, the same groups apply on Linux 5.8 or later to cells that are not installed yet and whose NOAA archive or OSEA pack is in the cache. At least 64 such cells are needed. The feature shards stay in WAL mode, but commits skip their WAL sync. The `syncfs` call of the group makes the feature commits durable together with the bundles, before the group's single inventory transaction. Restoring normal mode syncs every WAL, so later per-cell publications can reuse rows from a failed group.

Per-cell commits also rewrite the same type index, R-tree and full-text pages. In one Japan shard the WAL received 2.6 times the final file size, and checkpoints after about 4 MiB per shard copied many versions of these pages. During grouped preparation, a writer thread therefore keeps its transaction open for the next queued cell, for at most one second and no longer than 200 ms after the last. Each cell uses its own savepoint, so a failed cell does not roll back its neighbours. Another process that writes to the same shard can wait up to about a second, within its two-second busy timeout. The shards also checkpoint after 256 MiB of WAL in total, 32 MiB each with eight shards and 128 MiB with two. Together these changes reduced Japan feature WAL and database writes from 2.42 to 1.66 GB. The modelled board ran the previous amd64 layout of eight shards. With 64 MiB per shard it took 135 s instead of 144 s.

Updates of installed cells, and visible cells in the viewer, are published individually. So were the viewer's background cells until the change described in the next section. Each cell reported about nine progress states, each in its own fully synchronized inventory transaction, and the area geometry database used four syncs of its rollback journal per cell. Progress reports now commit without a WAL sync. The next synchronized commit, at the latest the activation, makes them durable, so a power loss can only drop the latest reports. The area geometry database commits without syncs. Its chunks carry checksums, and on a read error the cell is prepared without it and the file is rebuilt. Generations still sync their files and directories before activation, at about 13 calls per cell.

| NOAA New York, 79 cells prepared four at a time, existing index, modelled board | Before | After |
| --- | --- | --- |
| Sync calls | 2,309 | 1,305 |
| Time with 1.2 CPUs | 61.6 s | 45.8 s |
| Time with 4 CPUs | 53.5 s | 39.9 s |
| Device writes | 519 MB | 507 MB |

One shared `syncfs` per publication step instead of the file and directory syncs cut the calls to 456. With four CPUs it took 37.1 s, but it wrote 571 MB to the device. A file-system writeback also flushed the temporary decode files of concurrent workers, which are otherwise deleted before they reach the card, so cells prepared by the viewer keep their targeted syncs.

A failed group is prepared individually, and grouping stops after a second failure. Installed cells, cells without a cached source, custom feature database paths and other providers keep the per-cell path.

### Background preparation in the viewer

Online, the viewer prepares nearby cells after the visible ones, and then the rest of the downloaded archives. On Linux, new NOAA ENC and OSEA cells of these background jobs are published in groups. A group starts once four cells have finished, or two seconds after the first, and takes every cell that has finished by then. Workers build each cell in a private directory and commit its rows without a WAL sync. A separate thread then syncs the files of the group, the feature WALs and the directories, and activates all its cells in one inventory transaction. Nothing refers to a cell before its files and rows are durable. If a group fails, its cells are published individually.

| NOAA New York harbour, modelled board and card | Before | After |
| --- | --- | --- |
| Visible charts ready | 13.2 to 13.8 s | 11.3 to 11.7 s |
| 25 cells prepared | 32 to 33 s | 23 to 26 s |
| 41 cells prepared | 46 to 48 s | 33 to 34 s |
| Bytes written | 350 MB | 305 to 323 MB |
| Flushes | 911 to 949 | 700 to 793 |
| Random writes | 2,400 to 2,550 | 1,200 to 1,370 |
| Peak memory of the test process | 152 to 154 MB | 158 to 160 MB |
| Cells prepared in 45 s while the view moves every 2 to 4 s | 32 to 44 | 51 to 57 |

| The same area, archives already downloaded | Before | After |
| --- | --- | --- |
| 40 cells prepared | 50 to 51 s | 36 to 37 s |
| Bytes written | 329 MB | 294 MB |
| Flushes | 818 to 829 | 565 to 570 |
| Random writes | 1,860 to 1,910 | 780 to 820 |
| Peak memory of the test process | 197 MB | 210 to 211 MB |

Each range covers at least two runs. Downloads came from a local copy, so the network is not part of these times. The board has 1.2 CPUs. The card is an ext4 image that writes 20 MB/s, reads 40 MB/s, needs 15 ms per flush and adds 1.8 ms to a random write. It is not a substitute for a run on a Raspberry Pi.

- **A new view does not wait for the card.** The publishing thread belongs to the loader, not to the batch, and finishes the group after the view has moved on. In two pairs of runs with a moving view, the median wait for background work to stop fell from 0.16 and 0.30 s to 0.02 and 0.03 s, and the longest from 2.0 to 1.4 s.
- **Checkpoints do not block commits.** The viewer's feature writer uses an 8 MiB page cache, and checkpoints after 4,096 WAL pages (16 MiB) instead of 1,000. During background preparation the publishing thread copies these pages over a second connection. Closing the viewer in the middle of the preparation took 3.0 s instead of 1.7 s, as the last pages are copied then.
- **The mesh and the feature rows of a cell are written at the same time**, instead of one after the other.
- **Scratch files stay off the card.** ext4 starts to write a file when it is closed after being truncated, even if it is deleted next. Scratch files are therefore opened without truncation.
- **Interrupted runs keep complete cells only.** 24 simulated power cuts, each checked with all unflushed blocks lost and with a random half of them lost, left no installed cell without its files or rows. The same check reported lost cells when the flushes were disabled.

### Feature indexing and writer scaling

Multi-worker CLI runs and viewer preparation use the same encoding code. Chart workers pack geometry, encode attributes, identify shared boundary fields, compute record order, project extents and build search text. Up to 2 MiB per cell is reserved for the queue. Oversized cells and workers without queue space use streaming insertion. The writer processes visible requests ahead of queued background work. The SQLite transaction and the mesh must both succeed before inventory publication. The active feature database remains a single file.

With `--profile`, the feature writer reports cumulative encoding, queue and mutex wait, insertion and commit times. Waiting intervals can overlap across workers. R-tree and full-text times are included in the insertion total. Streaming insertion includes record encoding.

### Geographic feature shards

New default caches use four SQLite feature shards on all platforms. The previous defaults were two on arm64 and eight on amd64. In a fresh Japan preparation on the modelled board, two shards made 201 syncs and four made 337, in the same time within the run-to-run variation: 129 and 125 s with 1.2 CPUs, 89 and 88 s with four. An explicit `--feature-db` creates a standalone index. Existing indexes keep their layout. The root `features.sqlite` of a sharded store holds the routing directory. Keep it and its `.part-N.sqlite` siblings together. A chart's assignment survives updates and restarts.

For OSEA, the planner weights each logical view by compressed bytes plus 128 bytes per advertised feature. For cached NOAA charts it uses the archive size. It sorts coverage centres along a Morton curve and distributes contiguous groups by estimated load. Charts without matching catalogue entries use a stable hash. Each writer owns a separate R-tree and FTS index. Full-text ranks use shard-local statistics, so ordering can differ from a standalone index. A failed group can leave unpublished rows in a committed shard. Only the shared inventory makes new generations visible.

The [cache defaults workflow](../.github/workflows/portable-cache-defaults.yml) compares Japan index replay with the previous architecture default, using four workers and alternating the order across two runs per layout. The hosted amd64 and arm64 jobs report timing, peak memory, I/O counters and storage. They also capture Boston day, dusk and night views and check that explicit four-shade rendering reuses the default mesh and produces identical images. Hosted arm64 measurements do not represent Raspberry Pi storage or CPU performance.

To measure indexing, start with a fully prepared idle Japan cache. Use a new output directory for every run. Enable tests and the feature database when configuring CMake.

```sh
cmake --build build --target feature-writers
python3 tools/storage/feature_regions.py "$cache"/providers/openseamap/japan-catalog-v7.json.zst > japan.tsv
for shards in 1 2 4 8; do
    build/feature-writers "$cache/features.sqlite" "out-$shards" "$shards" 8 parallel japan.tsv
done
```

To measure queries on a published Japan cache, run `build/feature-writers --query-japan "$cache/features.sqlite"`. The test discards five warmups and reports 30 timings per operation. It queries five windows around Tokyo Bay, searches for Tokyo and measures one-nautical-mile proximity queries. Index-only outputs lack the published inventory needed for these probes.

Eight producers share the preparation queue. The index writers divide a 32 MiB page cache budget. Timing includes record replay, index creation, reopening and checking every managed record order. It excludes source downloads, mesh compilation and inventory publication. The output has no active inventory heads and cannot serve as a viewer cache.

A local amd64 experiment used 1,633 Japan cells and 822,990 records from the same standalone input. Runs rotated the order of the layouts. Some runs shared the host with compilation. Four shards here simulated an earlier arm64 layout on amd64.

| Files | Run 1 (s) | Run 2 (s) | Run 3 (s) | Median (s) | Reduction |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 23.51 | 22.75 | 23.93 | 23.51 | baseline |
| 4 | 20.19 | 16.67 | 17.64 | 17.64 | 25.0% |
| 8 | 19.07 | 14.21 | 15.24 | 15.24 | 35.2% |

## Pack installation on microSD

| NOAA Pacific pack, modelled board and card | Before | After |
| --- | ---: | ---: |
| Charts, 533 MB in 9,347 files, downloaded at 10 MB/s | 71 s | 56 s |
| Charts, installed from USB | 36 s | 35 s |
| Terrain, 2.07 GB, installed from USB | 232 s | 110 s |

Each value is one run and includes the time until all data is on the card. The model is an ext4 image that writes 20 MB/s, reads 39 MB/s and needs about 35 ms to sync a 4 KiB write. The process has 2.5 GB of page cache, about a third of each x86-64 core and no SHA-256 instructions. It is not a substitute for a run on a Raspberry Pi. The USB drive is not modelled, so its reads cost almost nothing.

A later series compares extraction before and after it started to overlap the download of the same pack:

| Modelled board and card, network at 20 MB/s | Before | After | Card reads before | Card reads after |
| --- | ---: | ---: | ---: | ---: |
| NOAA West charts, 1.95 GB, downloaded, 1 GB of cache | 119 s | 82 s | 2,290 MiB | 55 MiB |
| NOAA West charts, installed from another drive, 1 GB of cache | 69 s | 51 s | 1,315 MiB | 87 MiB |
| World 3D, NOAA Pacific and two small packs, downloaded, 2.5 GB of cache | 121 s | 102 s | 440 MiB | 120 MiB |

Each value is one run with both versions side by side. This model writes 40 MB/s and reads 80 MB/s. It does not limit small writes, so a slow microSD card takes longer in both cases. The archives account for about a third of all bytes written. They stay on the card so that an interrupted download can resume.

- **The world basemap no longer holds back the card.** A pack is unpacked from the growing archive if no complete one is waiting. Its bytes are still in the page cache and do not have to be read back.
- **Databases are checked as they are extracted.** A check at the end reads a pack that is larger than the page cache from the card again.
- **The current installer overlaps extraction with other downloads.** The figures above predate the four-transfer scheduler. The installer reads each volume directly into the decoder queue. Decoding, hashing and file output have one thread each. Up to four workers check independent SQLite databases as each closes. The final flush overlaps any remaining scans. The world basemap and selected worldwide relief take priority over regional packs.
- **Writing starts at once.** The kernel leaves up to a tenth of the memory unwritten, and then stops the installer until it has caught up. On Linux the installer reserves space for files of 8 MiB or more where supported and starts writeback itself for files of 1 MiB or more. Smaller files stay with the kernel, which merges them into larger writes.
- **The card holds the data before the pack activates.** One `syncfs` call replaces a sync per file. For large prepared packs the final flush overlaps read-only validation. Activation waits for both to succeed. Before, `Activated` appeared up to 13 s before the last write reached the card. A chart pack installed from USB therefore reports its activation later, after 35 s instead of 23 s, although the card finishes at the same time.
- **Verification reads ahead.** `PRAGMA quick_check` visits most pages of a database from the end to the start, which defeats the readahead of the kernel. If a terrain database no longer fits in the page cache, each 4 KiB page costs one random read. The installer requests the preceding 2 MiB instead. With 600 MB of cache, the check of the terrain database read 33 MB/s instead of 4 MB/s. Pages of the volumes are dropped from the cache early, so that a database is often still cached when its check starts.

## Dynamic overlays

```sh
chartplotter --overlay-benchmark --frames 60
```

The scene contains 1,000 simulated AIS targets, a 100,000-point track, routes and a raster. Each phase warms both Vulkan frame buffers, then measures one change at a time. The four changes are an ownship move, a single AIS target move, a raster update and a camera pan.

Compare CPU update and projection times, frame time, rebuilt meshes and vertices, uploaded bytes, draw calls, chart and relief uploads, resource-limited overlays and peak managed memory.

## Basemap installation

```sh
cache=$(mktemp -d "$HOME/chart_api-basemap.XXXXXXXX")
echo "$cache"
chartplotter --cache-dir "$cache" --install-basemap all --profile
chartplotter --cache-dir "$cache" --basemap-status
```

The first line creates an empty cache. Repeat only the two `chartplotter` commands to measure reuse. Capture the edition, download times, number of decoders, extraction time, preparation time and final storage. To isolate concurrency, vary `--download-jobs` and `--prepare-jobs` separately. The installer follows the [upstream catalogue](https://raw.githubusercontent.com/chartcatalogs/catalogs/master/OSMSHP_Catalog.xml).

The following sizes are for the [2024.4 shapefiles](https://github.com/chartcatalogs/shapefiles/releases/tag/2024.4). They exclude prepared databases, temporary files and any edition retained during an update. Display thresholds follow [BBN's scale selector](../src/charts/basemap_runtime.cpp).

| Resolution | Initial scale denominator D | Archive bytes | Extracted source bytes |
| --- | ---: | ---: | ---: |
| Low | D > 50,000,000 | 4,533,544 | 19,055,695 |
| Medium | 2,000,000 < D ≤ 50,000,000 | 13,364,844 | 43,919,994 |
| High | 100,000 < D ≤ 2,000,000 | 137,179,220 | 356,166,261 |
| Full | D ≤ 100,000 | 633,899,372 | 1,892,749,267 |

At 1:2,000,000 the viewer starts at High. During zoom it uses 15% hysteresis to avoid switching back and forth. Zooming in from Medium selects High at 1:1,700,000. Zooming out from High returns to Medium only when D exceeds 2,300,000. Use the same starting view and zoom direction for comparisons.

Low through High total about 155 MB compressed. Full adds about 634 MB compressed and 1.89 GB extracted. See the [archive extraction benchmark](basemap-visual-validation.md#archive-extraction-benchmark) for the test procedure.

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
