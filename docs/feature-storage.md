# Compact feature storage

The 61-cell workload used **152.23 MiB**, down from **353.16 MiB**. All 219,562 records, their geometry and links, and all eight Vulkan renders matched the baseline. These measurements apply to this workload and machine.

## Format and rebuild

Keep the chart sources, updates and signed portrayal catalogue. A writable open resets a superseded BBN-owned feature cache. Use `chartplotter --offline --prepare-cached` with the same cache and feature database paths to rebuild from retained chart sources. Prepare local files again if they are outside the inventory. A read-only query requires the current format. There is no migration or old schema reader. Foreign databases and newer versions are rejected.

* The SQLite application ID is BBNF. Schema 5 stores a single generation header and one integer-keyed row per ordinal. A nullable search name distinguishes unindexed records from searchable records with an empty name. Bounds, scale, identity, class and WKB stay independent of attribute decoding. R-tree and FTS row IDs point to the record. The inventory remains the authority for active and rollback generations.
* Payload version 1 stores ordered source fields followed by ordered normalized fields. Unsigned varints encode lengths, symbol IDs and counts. Signed integers use ZigZag. Binary64 values are little endian. SQLite real columns use an eight-byte escape for negative zero and nonfinite values. Numeric runs and exact value references preserve floating-point bits. A reference can point only into the preceding source list. The transient model spool uses the same field codec.
* Fixed IDs are assigned explicitly in [storage_symbols.inc](../src/enc/storage_symbols.inc) and checked against the compiled crosswalk. Append assignments without changing existing IDs. Zero escapes to literal UTF-8. IDs from 1024 refer to byte offsets in one immutable dictionary per dataset, limited to 512 entries and 16 KiB. Large or excess keys remain literal. SQL columns without affinity distinguish numeric symbols from arbitrary strings, including numeric-looking text.
* Canonical spatial IDs store the 32-bit suffix and a four-bit prefix code. Noncanonical spellings survive verbatim. Links keep their ordinal, independent target layer, association and role. Boundary rows may point back one row within the same dataset after byte-for-byte field comparison. They retain independent geometry, identity and visibility. The writer keeps at most 64 KiB of prior fields.
* Contentless FTS5 uses the same indexed column projection for insert and explicit delete within the generation transaction. JSON is produced for indexing, deletion and API responses. Read reservations account for expanded fields, shared values, dictionary space and a bounded 96 KiB statement pool. There is no attribute decompression workspace in production.

## Matched results

Baseline `13f576cbee94b622ef717f9e8fd9cdf3a250a342` includes the Arabic shaping work after the original review. The measured executable was built at `2d58fb387c0ea3530eea82e67f380d7d09af3ea6`. Rebuilding after the explicit prefix assignments and physical checks at `c93737a27ebb666c1af49e50f088edd54cbca6fa` produced the identical chartplotter SHA-256 `6aa6670566acda3a4236f58289b31bc59fbddfe3f049a790bda983e1fc3213cb`.

| Metric | Before | After | Improvement |
|---|---:|---:|---:|
| Total feature database size | 353.16 MiB | 152.23 MiB | 56.9% |
| NOAA database size | 80.07 MiB | 32.47 MiB | 59.4% |
| Inland database size | 39.72 MiB | 20.63 MiB | 48.1% |
| OSea database size | 233.37 MiB | 99.13 MiB | 57.5% |
| Attribute storage | 113.84 MiB | 15.75 MiB | 86.2% |
| FTS5 storage | 66.84 MiB | 25.73 MiB | 61.5% |
| B-tree index storage | 25.68 MiB | 12.71 MiB | 50.5% |
| Geometry | 61.51 MiB | 61.51 MiB | 0% |
| R-tree | 5.85 MiB | 5.88 MiB | −0.5% |
| Overflow pages | 16,434 | 7,454 | 54.6% |
| Unused page space | 44.92 MiB | 8.91 MiB | 80.2% |
| Temporary staging peak | 160.05 MiB | 152.16 MiB | 4.9% |
| Feature WAL peak | 55.68 MiB | 26.95 MiB | 51.6% |
| Cold output blocks | 3,684,464 | 2,677,096 | 27.3% |
| Cold preparation | 38.733 s | 32.423 s | 16.3% |
| Warm preparation | 0.602 s | 0.700 s | −16.4% |
| Peak RSS | 125.96 MiB | 126.25 MiB | −0.2% |
| Sequential replay | 331,157 records/s | 351,359 records/s | 6.1% |
| Random retrieval p95 | 236.2 µs | 90.7 µs | 61.6% |
| Feature inspection p95 | 301.4 µs | 56.7 µs | 81.2% |
| Text search p95 | 19.908 ms | 3.849 ms | 80.7% |
| Spatial search p95 | 8.248 ms | 1.889 ms | 77.1% |
| Safety re-portrayal | 17.177 s | 16.309 s | 5.1% |

Warm cache-hit times varied. In the three primary trials NOAA and Inland were slower and OSea was faster. A [separate 12-pair check](feature-storage/warm.json) alternating launch order without process polling returned 0.549 s and 0.477 s overall. NOAA changed from 150 to 154 ms. No consistent aggregate warm speedup is claimed. NOAA text search p95 increased from 1.112 to 1.310 ms in the primary runs. The larger OSea workload dominated overall search gains. Peak RSS was essentially unchanged. See [all trials, object sizes, plans and digests](feature-storage/report.json) for each provider.

### Where the bytes went

Attribute storage counts the record fields, their duplicate JSON and the entire extension dictionary. It excludes dataset headers and the original fixed bounds and scale suffix. The audit re-encodes every record with the candidate writer, verifies the stored lengths and measures each step before boundary sharing.

| Component | Measured effect |
|---|---:|
| Remove duplicate record JSON | 34.75 MiB saved |
| Encode 1,974,849 keys and their lengths | 32.66 → 2.03 MiB |
| Encode 146,008 visibility strings before sharing | 10.52 → 2.70 MiB |
| Other compact counts, tags, numbers and values, net of version byte | 19.90 MiB saved |
| Normalized references to exact source values | 0.66 MiB saved |
| Share 55,977 verified boundary payloads | 4.52 MiB saved |
| Extension dictionaries | 191,182 bytes added |
| Combined typed record fields | 79.10 → 15.56 MiB |

Bounds and scales account for 10.00 MiB removed from the original payloads and now reside in SQL columns. Record identity, type and conversion bodies fell from 8.91 to 4.86 MiB. Link targets, layers, associations and roles fell from 3.06 to 1.18 MiB. These are logical bytes. Physical changes overlap them and must be counted separately. The duplicate feature table occupied 95.89 MiB, FTS content occupied 41.21 MiB and the unused reverse link index occupied 5.68 MiB. Geometry remains the largest component. The 8.91 MiB of slack and 7,454 overflow pages are the main remaining layout costs.

### Physical layout and compression

* [Layout trials](feature-storage/layout.jsonl) used real OSea records, a 2 MiB SQLite cache, FULL synchronization and three fresh stores per case. At 4 KiB, ordered integer rowids used 74.11 MiB, WITHOUT ROWID used 82.67 MiB and a split body used 74.43 MiB. Unordered insertion took 2.00 s versus 0.95 s ordered. Deferring indexes saved 0.93 MiB but requires a rebuild across installed charts. Partial class indexes saved 1.26 MiB versus full indexes. The bulk transaction took 0.95 s versus 1.69 s for 54 commits. Production retains one transaction per generation for publication, cancellation and recovery. The scan here reads lengths only.
* [Full-store trials](feature-storage/pages.json) replayed 54 generations through the public staging API with FTS, R-tree and attached inventory. At 4/8/16 KiB the files took 99.13/98.10/97.13 MiB and restaging took 4.80/4.23/4.65 s. The larger pages improved replay but raised the observed WAL from 26.95 MiB to 29.26/28.85 MiB and inspection p95 from 29.7 µs to 46.2/55.8 µs. Keep the Debian 4 KiB default for random access and write pressure. Checkpoint times in the isolated layout trial measure truncation after commit and automatic checkpointing.
* Query plans start with the R-tree or FTS virtual table followed by integer rowid lookups. Both partial class indexes participate in the class-only OR query. Ordinals use the unique dataset index. Outgoing links use the ordered primary key. [Disabling statement reuse in an isolated build](feature-storage/statements.json) raised OSea lookup p95 from 38.2 to 171.8 µs and inspection from 40.4 to 190.9 µs.
* [Zstandard level 1](feature-storage/compression.jsonl) tested thresholds of 128, 512 and 4096 bytes. A disjoint eighth of rows trained the optional 16 KiB dictionary. At 128 bytes the remaining 14,312,865 bytes became 13,351,081 without a dictionary or 10,612,361 with it. The latter took 74.4 ms to encode and 31.0 ms to sequentially decode and verify 34,524 frames. Shuffled decode p95 was 2.17 µs. Encoder and decoder workspace reached 390,365 and 386,287 bytes. At 512 bytes the dictionary saved 843,221 bytes overall. These are payload measurements before SQLite packing. A dictionary adds format and per-worker costs for a further 3.53 MiB in the best case. The default uses the compact codec alone, pending Pi CPU measurements.
* [Other stores](feature-storage/other.json) used 736 KiB for inventory and 8.24 MiB for area geometry, unchanged. Area chunks held 6,288,841 position bytes and only 23,744 digest bytes. The offline terrain fixture had 20 normalized tiles in 60 KiB and three regional sources in 16 KiB. Repetition of generation, source, version and datum cost 1,593 bytes in the tile rows. At the 8,192-entry certificate cap the separate synthetic fixture occupied 1.29 MiB including 144 KiB of generation strings. The encoded generation also validates tile identity. These small fixtures cannot characterize worldwide caches. No terrain format was changed. Temporary geometry, mark, coverage and label databases remain disposable. The normalized spool shares the compact codec.

## Evidence and reproduction

Debian 13 amd64 VM, Xeon Platinum 8573C, GCC 14.2, Release `-O3 -DNDEBUG`, SQLite 3.46.1, GDAL 3.10.3, Zstandard 1.5.7. Both builds used one preparation worker, offline native rendering with relief off and the signed IHO 2.1.0 catalogue. Cold means fresh application databases with retained input files. The kernel cache remained enabled. Linux process accounting measures output blocks. Physical SD-card writes were unavailable. WAL and live generation staging peaks were sampled every 10 ms, including open unlinked staging files when visible in procfs. They are lower bounds and exclude unrelated temporary files. No physical Raspberry Pi was available.

Three pairs ran before/after, after/before, before/after. Each fresh cache was reopened warm and then with safety depth/contour 10/10, shallow/deep 2/30 and four shades. Each run sums the three provider times, takes the largest memory and disk peaks, divides total records by full replay seconds and pools each latency sample type before taking nearest-rank p95. The table reports medians across runs. Per group and run there are 512 deterministic ordinal reads, 512 inspections, 24 quoted searches repeated three times and 128 small viewport searches with limit 25.

Ordered record digests cover metadata, source and normalized values, binary64 bits, identities, links and WKB. All six runs matched across the 122 mesh files and 61 manifests. One earlier exploratory Boston safety mesh differed before the paired series. Its cause was not established. All six retained Boston files subsequently had the same hash. [Collection and reinstallation](feature-storage/removal.json) matched all ordered result identities and exact BM25 scores for 31,201 hits, 19,406 with the largest cells removed and 31,201 after reinstall. [Eight 1100×760 Vulkan PNGs](feature-storage/screens.json) matched byte for byte using Mesa llvmpipe with an SDL dummy window and headless surface. The offline rebuild check repopulated 51,100 NOAA records from a copy of a superseded index using four workers. Both the model and query hashes matched.

[Forced interruption tests](feature-storage/recovery.json) used eight workers and fresh private OSea caches. After the WAL crossed 128 KiB, 2 MiB or 10 MiB, the test stopped its own preparation process with SIGKILL and checked the database, foreign keys and FTS index. The three interrupted stores had 4, 14 and 44 committed cells. Every restart recovered all 54 cells and 146,222 records with matching model and query digests.

Use a separate directory for each build and an empty output path. Input files are identified by [SHA-256](feature-storage/inputs.sha256). Public releases change. Supply the retained editions for a byte-identical comparison.

* Put the signed catalogue ZIP at the root of the input directory. Put extracted [NOAA](https://charts.noaa.gov/ENCs/ENCsIndv.shtml) US3NY1AE, US4NY1AQ, US5BOSCD, US5NYCBG and US5NYCDG with updates in `noaa/`.
* Put [USACE U37AG001](https://ienccloud.us/ienc/products/files/u37/ienc_s57/U37AG001.zip) with updates and [ELWIS Weser 1W7WE220](https://www.elwis.de/DE/dynamisch/IENC/File:WW52_2026-09-02_210_367:%20Weser) in `inland/`. The initial DE5NOBRM candidate exceeded the baseline Chart 1 pattern repetition limit and was excluded from both builds.
* [OSea source slice manifest](feature-storage/slices.json) lists the original offsets, checksums and regional pack URLs. The 54 cells span bands 1–6 with counts 24/4/7/7/10/2 including Mallorca and Gibraltar. Repack locally from retained .osea generation sources or the original .pack files. The subset catalogue is only for these offline trials. © OpenStreetMap contributors, ODbL 1.0, OpenSeaMap, OpenCPN OSMSHP.

From the candidate checkout with the normal Debian build dependencies, set INPUTS and SLICES to absolute paths. Reserve several GiB of temporary space.

```sh
set -eu
git worktree add --detach ../storage-base 13f576cbee94b622ef717f9e8fd9cdf3a250a342
cmake -S ../storage-base -B ../base -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake -S . -B ../candidate -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build ../base -j4 --target chartplotter
cmake --build ../candidate -j4
ctest --test-dir ../candidate -j3 --output-on-failure
T=tools/storage
bash "$T/build-tools.sh" ../storage-base ../base ../candidate
python3 "$T/pack.py" docs/feature-storage/slices.json "$SLICES" "$INPUTS"
manifest=$PWD/docs/feature-storage/inputs.sha256
(cd "$INPUTS" && sha256sum -c "$manifest")
export OPENBLAS_NUM_THREADS=1 OMP_NUM_THREADS=1
python3 "$T/paired.py" ../base ../candidate "$INPUTS" ../paired
bash "$T/experiments.sh" ../base ../candidate "$INPUTS" ../paired ../measurements
python3 "$T/recovery.py" ../candidate "$INPUTS" ../measurements/report.json > ../measurements/recovery.json
xvfb-run -a python3 "$T/screens.py" ../base/chartplotter ../candidate/chartplotter \
  "$INPUTS" ../paired ../images > ../measurements/screens.json
```

The screenshot comparison needs the same Vulkan implementation, fonts and display configuration for both sides. Cross-machine PNG hashes can vary. The benchmark tools inspect the baseline with its own build. Only the new schema ships in the application.
