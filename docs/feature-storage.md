# Compact feature storage

The 61-cell workload used **152.24 MiB**, down from **353.16 MiB**. All 219,562 records, their geometry and links, and all eight Vulkan renders matched the baseline. These measurements apply to this workload and machine.

## Format and rebuild

Chartplotter creates feature schema 11 and inventory schema 5. It also reads and writes existing feature schema 9 and 10 databases in their own forms: neither uses the [schema 11 forms](#schema-11-forms), and schema 9 also lacks [derived boundaries](#derived-boundaries). Earlier releases reject schema 11. Chartplotter rejects other versions without migrating or clearing them. Inventory schema 5 stores files inside the cache relative to it, so a whole cache can be moved, copied or unpacked on another installation.

If only the feature index is incompatible, close all viewers and chart tools. Keep the current inventory, downloaded sources, updates, installed generations and signed portrayal catalogue. Choose an unused database path and use that same path for preparation, viewing and queries. To keep the default path instead, back up the old `features.sqlite` and any matching `-wal`, `-shm` and `-journal` files together outside the cache before rebuilding. Repeat for each custom index.

```sh
chartplotter --offline --cache-dir "$CACHE" --feature-db "$NEW_DATABASE" --prepare-cached
```

If the inventory is incompatible, keep the old cache intact. Start with a fresh `--cache-dir`, download current chart packages and the portrayal catalogue, then run `--offline --prepare-cached` in that directory. Prepare local files again from their original paths. Verify coverage before pruning or retiring the old cache. Library callers opening a managed writer should pass the inventory path in `FeatureStore::Options::inventory`.

Pruning requires an exclusive lease on the generation. For a chart still in use, repeat the prune after closing the viewer. A superseded mesh can be reclaimed once a current mesh exists for the same configuration and selector. The collector keeps the sources, publication manifests, unmatched variants and record orders used by other registered indexes. Retired bundles remain subject to the normal age and active/rollback checks.

* The SQLite application ID is BBNF. The index stores a single generation header and one integer-keyed row per ordinal. A nullable search name distinguishes unindexed records from searchable records with an empty name. Bounds, scale, identity, class and geometry stay independent of attribute decoding. R-tree and FTS row IDs point to the record. The inventory remains the authority for active and rollback generations.
* With a null `wkb_bytes`, the geometry column holds raw WKB or SQL NULL. Otherwise the column holds little-endian 2D geometry with coordinate deltas encoded as signed varints in ten-millionths of a degree. A point, line, polygon or flat collection qualifies only if every coordinate round-trips exactly, the original fits in 2 MiB and the result is smaller. Schema 11 also packs multipoints, multilines, multipolygons and soundings. Negative zero, off-grid values, unsupported shapes and larger records retain raw WKB. Inspection and spatial query budgets use the decoded length. The feature APIs return the original WKB in either case.
* A streaming XXH64 digest covers ordered record identities, typed fields, geometry, scale rules, associations and the extension dictionary. Staging commits `dataset.record_order` with the rows. Every prepared mesh directory includes the committed digest, even when a concurrent writer supplied the record order. This prevents a restart between index commit and mesh publication from reusing obsolete pick ordinals. Builds without a feature database use a separate directory.
* Payload version 1 stores ordered source fields followed by ordered normalized fields. Unsigned varints encode lengths, symbol IDs and counts. Signed integers use ZigZag. A scalar double uses a binary32 tag only when conversion back to binary64 is exact. Other doubles retain all 64 bits. Numeric fields are little endian. String values with fixed IDs 128 through 190 use their ID as a single tag byte. SQLite real columns use an eight-byte escape for negative zero and nonfinite values. Numeric runs and exact value references preserve floating-point bits. A reference can point only into the preceding source list. The transient model spool uses the same field codec. Both spool directions enforce the same 256 MiB decoded record limit, including expanded references, arrays and geometry.
* Fixed IDs are assigned explicitly in [storage_symbols.inc](../src/enc/storage_symbols.inc) and checked against the compiled crosswalk. Append assignments without changing existing IDs. Zero escapes to literal UTF-8. IDs from 1024 refer to byte offsets in one immutable dictionary per dataset, limited to 512 entries and 16 KiB. The decoder marks valid entry starts and rejects offsets inside an entry. Large or excess keys remain literal. SQL columns without affinity distinguish numeric symbols from arbitrary strings, including numeric-looking text.
* Replay resolves fixed name IDs directly to immutable names shared across readers. The table holds only the compiled vocabulary. User-defined names stay in the existing bounded reader scope. Each SQLite connection reuses the most recently used statements within its 96 KiB budget. Returning a statement resets it and clears every binding. Each search still takes a fresh snapshot of the visible generations.
* <a id="derived-boundaries"></a>In schema 10, a boundary row that points to its owner can also derive its geometry from it. This applies when each line of the packed boundary is one run along a packed owner ring, forward or reversed, possibly across the ring's closing point. The geometry column then keeps the packed structure with leading byte 2. In place of coordinates it stores, for each line, the ring number and the starting position with its direction. `wkb_bytes` holds the negated decoded length. The writer derives a row only when the restored bytes are identical and the owner's packed geometry is at most 256 KiB. Readers restore the packed coordinates from the owner row. The record order digest still covers the original WKB. In a Japan OSEA cache, 195,206 of 195,225 boundary rows qualified and the eight feature files fell from 637 to 545 MB.
* <a id="schema-11-forms"></a>Schema 11 adds three optional forms. Each row shows which form it uses, so one store can mix them. A writer keeps the plain row whenever a form is not smaller or does not restore the same bytes. The record order digest still covers the original WKB and payload.
  * Multipoints, multilines and multipolygons pack like collections. A 3D point or multipoint, such as a sounding, also stores its heights as signed varint deltas. They use the smallest decimal exponent from 0 to 3 that restores every height of the record exactly. Negative zero, nonfinite and finer heights keep raw WKB.
  * <a id="edge-references"></a>S-57 cells list their spatial edges before the features assembled from them. A feature line or ring that repeats whole edges can store the ordinals and directions of the edges in place of their coordinates. The geometry then starts with byte 3, and coordinates between edges stay packed. The writer indexes up to 512 KiB of packed edges per cell by their first and last segments. It keeps a reference only when it restores the identical packed bytes. Readers read the named edges from the same snapshot. Each edge must be an earlier spatial record whose first point continues the line. A scan over many records caches up to 512 KiB of edges.
  * <a id="payload-dictionaries"></a>A payload of 7 bytes to 64 KiB can be stored as a marker byte, 0x80 plus a dictionary number, followed by a Zstandard level 2 frame. The frame records the content size and has no magic number, checksum or dictionary ID. OSEA rows use the OSEA dictionary and other rows use the S-57 dictionary. Both are fixed and embedded in the program, see their [notice](../assets/FEATURE-PAYLOAD-NOTICE.md). A row stays plain unless the frame saves at least one byte. The search digest covers the stored bytes. A changed dictionary must take a new number so existing stores remain readable.
* Canonical spatial IDs store the 32-bit suffix and a four-bit prefix code. Noncanonical spellings survive verbatim. Links keep their ordinal, independent target layer, association and role. Boundary rows may point back one row within the same dataset after byte-for-byte field comparison. They retain independent geometry, identity and visibility. The writer keeps at most 64 KiB of prior fields.
* Contentless FTS5 uses the same indexed column projection for insert and explicit delete within the generation transaction. JSON is produced for indexing, deletion and API responses. Read reservations account for expanded fields, shared values, dictionary space and a bounded 96 KiB statement pool. Each independent replay connection reserves its page cache and 112 KiB for statements and the dictionary. A visible chart can use 512 KiB of pages and a nearby chart can use 256 KiB. Retirement streams the original text projection without sorting the fields. A connection that meets a compressed payload reserves 211 KiB of decompression memory until it closes. It holds the decoder, a 64 KiB output buffer and the shared dictionary tables. A streamed schema 11 cell reserves 2.2 MiB of preparation memory for the compressor, its shared dictionary tables, the edge index and its two 64 KiB reference buffers while it is written. If the reservation is refused, the cell is written without payload compression and edge references; its geometry is still packed. Matching the edges of a feature with more than 64 KiB of WKB also reserves twice its WKB and packed sizes until its row is written. If that is refused, the feature keeps its packed coordinates. A queued cell charges the compressor and edge index to its 2 MiB encoding budget as they grow, and grows its reservation in the same way to match a large feature.
* Each generation stores one 64-bit `dataset.search_digest` covering searchable row IDs, decoding budgets, types, names, effective field payloads and the dictionary. Before explicit deletion, retirement verifies the original search inputs in ordinal order. The two scans run in the same write transaction and skip geometry and links. This also catches changed text that still decodes successfully. Otherwise, a replacement chart could inherit a stale search hit when SQLite reuses a row ID.
* If the retiring data fails verification, the transaction rebuilds FTS5 from verified surviving datasets. An invalid survivor or cancellation aborts the transaction. Ordinary retirement reads only the retiring datasets. A four-row SQLite 3.46.1 experiment using contentless row-ID deletion changed the BM25 scores of surviving records. Explicit deletion preserved the reference scores.

## Schema 11 measurements

These measurements used 25 NOAA cells with 113,048 records on an amd64 VM. The cells were US2EC03M, US2GC09M, US2GRLBB, US2GRLCB, US3CA52M, US3EC10M, US3NY1AE, US4AK3JJ, US4NY1AQ, US4VA1EC, US5BOSCD, US5HI9AB, US5HI9CB, US5HI9CD, US5LCHMC, US5LGBBC, US5MD12M, US5NYCAH, US5NYCBG, US5NYCDG, US5PHLBC, US5SEAEL, US5TX2GM, US5TX2HO and US5WA22M. Release builds of `6acee4d` (schema 10) and this change wrote them through the streaming writer. The read timings cover every cell from VACUUMed files in the page cache.

| Measurement | Schema 10 | Schema 11 |
| --- | --- | --- |
| File after VACUUM | 56.36 MiB | 41.58 MiB |
| Stored payloads | 8.24 MB | 4.45 MB |
| Stored geometry | 16.6 MB | 6.4 MB |
| Record replay | 0.35 s | 0.40 s |
| Version spatial scans | 0.47 s | 0.54 s |
| Streamed writes, three runs | 2.08–2.19 s | 2.22–2.75 s |

In schema 11, 19,393 features referenced edges and all 926 sounding rows were packed. Both stores returned identical records through dataset loads, record replay and spatial scans, and every record order digest matched. Edge references reduced the feature geometry of 4 USACE inland cells from 3.81 to 1.46 MiB.

The dictionaries were evaluated on charts outside their training sets:

| Held-out payloads | Rows | Plain | Stored | Saved |
| --- | --- | --- | --- | --- |
| 25 NOAA cells above, S-57 dictionary | 113,048 | 7.86 MiB | 4.24 MiB | 46.1% |
| 4 USACE inland cells, S-57 dictionary | 71,727 | 4.49 MiB | 2.36 MiB | 47.5% |
| 369 European OSEA tiles, OSEA dictionary | 1,320 | 0.12 MiB | 0.06 MiB | 48.4% |
| 99 further European OSEA tiles, OSEA dictionary | 6,165 | 1.00 MiB | 0.72 MiB | 28.2% |

Levels 1 and 3 changed the stored NOAA payloads by less than one percent of their plain size, and level 3 needs 2.8 times the memory for the prepared compression dictionary. Only one payload in the 25 NOAA cells exceeds 16 KiB, at 20,945 bytes.

### Train a payload dictionary

Training reads plain payloads, so prepare each corpus into its own schema 10 store. Use a build of `6acee4d`, or set `PRAGMA user_version = 10` on a new empty store before writing to it. Then build and run the tool:

```sh
c++ -O2 -std=c++20 tools/storage/payload_dictionary.cpp -o payload-dictionary -lsqlite3 -lzstd
./payload-dictionary s57.zdict noaa-train.sqlite inland-train.sqlite -- noaa-eval.sqlite inland-eval.sqlite
./payload-dictionary --evaluate assets/feature-payload-s57-1.zdict noaa-eval.sqlite
```

The tool samples at most 24 MiB from each store and trains a 64 KiB dictionary with fastCover. It evaluates the frames that the writer stores. With Zstandard 1.5.5 it reproduces both supplied dictionaries byte for byte. The S-57 dictionary came from stores of 40 NOAA cells and 6 USACE inland cells, in that order. The NOAA cells were US1GLBCD, US2PACPE, US2PACPF, US3FL1FE, US3LA01M, US4AK3MR, US4AK4GB, US4AK4QS, US4AK4RF, US4AK6XO, US4CA2KD, US4FL1VO, US4LA1EC, US4MD1FC, US4SC11M, US4TX1LG, US4TX1LK, US4UM6DD, US4VA1CJ, US4VA1DC, US4VA1DE, US5AK2YP, US5FL1LG, US5FL2EL, US5FL2FE, US5FL2FI, US5FL2FM, US5FL2FO, US5FL2GF, US5HI7KK, US5HI7LB, US5HI7MC, US5HI7NA, US5MA1DM, US5MI6OD, US5MI6PC, US5MI71A, US5MI7KE, US5NC2NT and US6OH08M. The inland cells were U37AT046, U37GR001, U37IL082, U37MN001, U37MN042 and U37MO201. The OSEA dictionary came from a store of 388 European tiles followed by one of 302 European, 130 Australian and 34 Japanese tiles.

## Schema 7 verification

[Three interleaved pairs](feature-storage/schema7.json) compared the original layout at `472914d` with `a72c01f`. Both builds include the anchor-berth label lifetime fix. The study predates the change to OSea turbine placement and bridge labels in #125 to keep portrayal identical. These are medians on tmpfs. They measure application work with in-memory files. The separate block-device measurements below used schema 6.

| Metric | Original | Schema 7 |
|---|---:|---:|
| Database size | 353.16 MiB | 152.24 MiB |
| Cold preparation | 24.284 s | 21.208 s |
| Warm preparation | 0.437 s | 0.433 s |
| Safety re-portrayal | 12.836 s | 11.023 s |
| Peak RSS | 125.54 MiB | 125.99 MiB |
| Sequential replay | 428,309 records/s | 491,500 records/s |
| Random retrieval p95 | 203.5 µs | 21.5 µs |
| Feature inspection p95 | 145.4 µs | 22.3 µs |
| Text search p95 | 16.370 ms | 2.940 ms |
| Spatial search p95 | 6.884 ms | 1.066 ms |

Database size fell 56.9% and cold preparation time fell 12.7% in these runs. Peak RSS rose 0.45 MiB. Replay and warm-start timings have varied between studies. There are no physical SD-card measurements in this series.

The 61 charts matched the reference model, ordered query and mesh digests. All [eight rendered images](feature-storage/screens.json) matched byte for byte. The [24 search phrases](feature-storage/removal.json) matched the exact ordered identities and BM25 scores for 31,201 initial hits, 19,406 after collection and 31,201 after reinstall. SQLite used the dataset ordinal index and a primary-key lookup for the shared fields in the retirement query. Three interrupted eight-worker OSea preparations recovered all 54 cells and 146,222 records. Preparation also rebuilt empty bound default and custom indexes after the last cell retired.

## Schema 6 measurements

The baseline uses the storage implementation from main at `472914d90b651616432e0c8dc5b06430c9680b84`. Both builds include the anchor-berth label lifetime fix from `0b6f7ba` to isolate storage effects. The timed candidate is `1378d7cb9e278973f19f9d7d36379b949a284afb`. The subsequent ownership, retirement and pruning tests use the same schema with fixes through `bd749083593f7150d1a7cd3a43a849bae473bd27`. The Release executables have these SHA-256 digests.

| Build | SHA-256 |
|---|---|
| Baseline with label fix | `e328069ada9b2e91f16bdffece34bd5f5491d12e508abd20f56bf3e2ffcdfb20` |
| Timed candidate | `60a2e9a9a3c8a7e5044139dcf7fc21a1a46494dab6b1779d7deaf796fb053aaf` |
| Candidate with maintenance fixes | `94c47c0e44a9df67f6bd185f22ece4ed66325fe42f14e3024d6255d9af5bb286` |

The workload comprises 51,100 NOAA records, 22,240 US and German inland records and 146,222 OSea records. Storage numbers come from the [physical audit](feature-storage/report.json). Timings and peak usage come from a second series with the chart caches on a [block device](feature-storage/disk.json).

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
| Cold output blocks | 3,662,552 | 2,655,232 | 27.5% |
| Cold preparation | 30.130 s | 27.164 s | 9.8% |
| Warm preparation | 0.496 s | 0.657 s | −32.4% |
| Peak RSS | 125.51 MiB | 125.56 MiB | <0.1% higher |
| Sequential replay | 311,453 records/s | 371,939 records/s | 19.4% |
| Random retrieval p95 | 163.0 µs | 54.0 µs | 66.8% |
| Feature inspection p95 | 134.1 µs | 49.7 µs | 62.9% |
| Text search p95 | 17.061 ms | 3.744 ms | 78.1% |
| Spatial search p95 | 6.985 ms | 1.441 ms | 79.4% |
| Safety re-portrayal | 15.683 s | 13.874 s | 11.5% |

Warm cache-hit times varied. In the three disk trials NOAA and inland were slower and OSea was faster. A [separate 12-pair check](feature-storage/warm.json) alternating launch order on tmpfs without process polling returned 0.454 s and 0.429 s overall. None of these cache hits reprocessed charts. Peak RSS was essentially unchanged.

OSea drove the overall search improvement. Text search p95 fell from 54.390 to 7.317 ms on OSea but rose from 0.986 to 1.115 ms on NOAA and from 1.146 to 2.416 ms inland. OSea safety re-portrayal took 6.613 and 6.896 s. Replay varied enough that individual provider medians fell even though the median aggregate rate rose. In the first series on tmpfs, cold preparation took 26.746 and 26.935 s and aggregate replay fell from 367,540 to 320,103 records/s. The results show a repeatable storage reduction. They do not establish a general warm-start or replay speedup.

### Reader follow-up

The [nine-round comparison](feature-storage/replay.json) isolates reads on warm tmpfs caches. It rotates the order of three Release builds on the same amd64 VM. The original layout uses `472914d` with the label fix. The two schema 6 builds, `de22f02` and `4edd4e0`, share identical prepared files. Every pass checked record counts, model digests and ordered query digests against the original layout. These trials measure reads only. The earlier block-device trials cover preparation and writes.

| Metric | Original layout | Previous PR | Updated reader |
|---|---:|---:|---:|
| Replay, records/s | 400,324 | 420,504 | 448,484 |
| Random retrieval p95, µs | 169.51 | 47.38 | 25.27 |
| Inspection p95, µs | 207.97 | 42.40 | 23.83 |
| Text median, µs | 418.63 | 396.63 | 213.54 |
| Text p95, ms | 16.412 | 3.031 | 3.016 |
| Inland text p95, ms | 1.919 | 1.442 | 0.730 |
| NOAA text p95, ms | 1.955 | 1.035 | 0.695 |
| OSea text p95, ms | 51.699 | 7.067 | 8.433 |
| Spatial median, µs | 1,005.98 | 373.97 | 196.91 |
| Spatial p95, ms | 7.200 | 1.411 | 1.291 |

Replay is the median of nine full passes. Latency percentiles pool the individual calls across all nine rounds, including 648 text searches per provider group. An inland trace counting application calls to `sqlite3_prepare_v2` for the two search statements showed 72 text and 128 viewport prepares in the previous reader. The updated reader prepared each once.

OSea text p95 varied. It rose in the three-build trial. In [18 additional alternating pairs](feature-storage/replay-osea.json) with OSea alone it fell from 9.302 to 7.171 ms over 1,296 searches per build. OSea median latency improved in both trials. The two series do not establish a consistent change to OSea tail latency.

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

The following isolated experiments were recorded earlier in this PR at `24ea4e7`, before adding the order digest. They explain the layout and compression choices. The paired results above use schema 6.

* [Layout trials](feature-storage/layout.jsonl) used real OSea records, a 2 MiB SQLite cache, FULL synchronization and three fresh stores per case. At 4 KiB, ordered integer rowids used 74.11 MiB, WITHOUT ROWID used 82.67 MiB and a split body used 74.43 MiB. Unordered insertion took 2.00 s versus 0.95 s ordered. Deferring indexes saved 0.93 MiB but requires a rebuild across installed charts. Partial class indexes saved 1.26 MiB versus full indexes. The bulk transaction took 0.95 s versus 1.69 s for 54 commits. Production retains one transaction per generation for publication, cancellation and recovery. The scan here reads lengths only.
* [Full-store trials](feature-storage/pages.json) replayed 54 generations through the public staging API with FTS, R-tree and attached inventory. At 4/8/16 KiB the files took 99.13/98.10/97.13 MiB and restaging took 4.80/4.23/4.65 s. The larger pages improved replay but raised the observed WAL from 26.95 MiB to 29.26/28.85 MiB and inspection p95 from 29.7 µs to 46.2/55.8 µs. Keep the Debian 4 KiB default for random access and write pressure. Checkpoint times in the isolated layout trial measure truncation after commit and automatic checkpointing.
* Query plans start with the R-tree or FTS virtual table followed by integer rowid lookups. Both partial class indexes participate in the class-only OR query. Ordinals use the unique dataset index. Outgoing links use the ordered primary key. [Disabling statement reuse in an isolated build](feature-storage/statements.json) raised OSea lookup p95 from 38.2 to 171.8 µs and inspection from 40.4 to 190.9 µs.
* [Zstandard level 1](feature-storage/compression.jsonl) tested thresholds of 128, 512 and 4096 bytes. A disjoint eighth of rows trained the optional 16 KiB dictionary. At 128 bytes the remaining 14,312,865 bytes became 13,351,081 without a dictionary or 10,612,361 with it. The latter took 74.4 ms to encode and 31.0 ms to sequentially decode and verify 34,524 frames. Shuffled decode p95 was 2.17 µs. Encoder and decoder workspace reached 390,365 and 386,287 bytes. At 512 bytes the dictionary saved 843,221 bytes overall. These are payload measurements before SQLite packing. A dictionary adds format and per-worker costs for a further 3.53 MiB in the best case. The default uses the compact codec alone, pending Pi CPU measurements.
* [Other stores](feature-storage/other.json) used 736 KiB for inventory and 8.24 MiB for area geometry, unchanged. Area chunks held 6,288,841 position bytes and only 23,744 digest bytes. The offline terrain fixture had 20 normalized tiles in 60 KiB and three regional sources in 16 KiB. Repetition of generation, source, version and datum cost 1,593 bytes in the tile rows. At the 8,192-entry certificate cap the separate synthetic fixture occupied 1.29 MiB including 144 KiB of generation strings. The encoded generation also validates tile identity. These small fixtures cannot characterize worldwide caches. No terrain format was changed. Temporary geometry, mark, coverage and label databases remain disposable. The normalized spool shares the compact codec.

## Reproduce the OSEA 4 workload

The [pinned European slices](feature-storage/osea-v4/slices.json) come from [this public catalog](https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/tiles-europe-catalog-v4/6239432b3d8f009ed47881ff0836a1fac6c04f743c866075bc15a5ce12ac58a8.catalog.json). The workload requests 54 views across bands 1–6 (18, 10, 7, 7, 10 and 2), including Mallorca and Gibraltar. They occupy 48 physical slices. Harbor and Berthing use the same bytes as Approach in each detail cell. The packer checks the length and SHA-256 of each slice and repacks only those slices for offline use.

This benchmark is historical. Use a Release build of the matching OSEA 4 checkout (09a8b3d). Current tools accept only OSEA 5. Start in the repository root with an empty working directory for inputs and results. The commands use Bash, curl, jq, Python 3 and the [pinned file hashes](feature-storage/osea-v4/inputs.sha256). If you retained the original packs or matching extracted `.osea` files, set `SLICES` to that directory and skip the pack downloads.

```bash
set -euo pipefail
pins=$PWD/docs/feature-storage/osea-v4
work=$(mktemp -d)
INPUTS=$work/inputs
SLICES=$work/slices
mkdir "$INPUTS" "$SLICES"
python3 tools/storage/pack.py --check-catalog "$pins/slices.json"
curl --fail --location --retry 3 'https://registry.iho.int/cmm/downLoad.do?idx=1138' \
  -o "$INPUTS/Signed101_PC_2.1.0.zip"
jq -r '.assets | to_entries[] | [.key,.value.sha256,.value.url] | @tsv' "$pins/slices.json" |
  while read -r name digest url; do
    curl --fail --location --retry 3 "$url" -o "$SLICES/$name"
    (cd "$SLICES" && echo "$digest  $name" | sha256sum -c -)
  done
python3 tools/storage/pack.py "$pins/slices.json" "$SLICES" "$INPUTS"
(cd "$INPUTS" && sha256sum -c "$pins/inputs.sha256")
python3 tools/storage/prepare.py build/chartplotter "$INPUTS" "$work/results" osea
```

In the pinned run on Debian amd64, 54 chart identities used 48 unique source files on a filesystem with hard links. The selected pack contents occupied 27,601,728 bytes. BBN stored 121,885 records, 108 meshes and 54 manifests. The historical database measurements use different inputs.

The last command measures cold preparation, warm reopening and a change to the safety settings. It checks chart identities, SQLite integrity, mesh paths and manifest references. The run produces `$work/results/osea.json`. The repacked catalog refers to local test inputs only. Map data © OpenStreetMap contributors, ODbL 1.0, OpenSeaMap and OpenCPN OSMSHP.

## Historical storage measurements and reproduction

Debian 13 amd64 VM, Xeon Platinum 8573C, GCC 14.2, Release `-O3 -DNDEBUG`, SQLite 3.46.1, GDAL 3.10.3, Zstandard 1.5.7. Both builds used one preparation worker, offline native rendering with relief off and the signed IHO 2.1.0 catalogue. Cold means fresh application databases with retained input files. The kernel cache remained enabled. Linux process accounting measures output blocks. Physical SD-card writes were unavailable. WAL and live generation staging peaks were sampled every 10 ms, including open unlinked staging files when visible in procfs. They are lower bounds and exclude unrelated temporary files. No physical Raspberry Pi was available.

Each series ran three pairs in order before/after, after/before, before/after. Each fresh cache was reopened warm and then with safety depth/contour 10/10, shallow/deep 2/30 and four shades. Each run sums the three provider times, takes the largest memory and disk peaks, divides total records by full replay seconds and pools each latency sample type before taking nearest-rank p95. The table reports medians across runs. Per group and run there are 512 deterministic ordinal reads, 512 inspections, 24 quoted searches repeated three times and 128 small viewport searches with limit 25.

The first series retained the last pair on tmpfs for the page audit, query plans and render checks. Linux reported zero output blocks there. The second series used a virtual block device for chart caches, processing and releasing one provider at a time to limit scratch space. It used the same `prepare.run`, `storage-read` and `summary.trials` code. Each pass checked record, query and prepared file digests against the first series. The candidate OSea dataset table took one more 4 KiB page on disk. Both series round to 152.23 MiB overall.

An exploratory Boston mesh mismatch led to a reproducible heap-use-after-free in the original anchor-berth label code. AddressSanitizer caught it with the Spectacle Island fixture. The fixed label now lives through geometry processing and instruction generation. Both sides of the comparison use this fix.

* Ordered record digests cover metadata, source and normalized values, binary64 bits, identities, links and WKB. Each run matched the reference model and queries. All 122 mesh files matched byte for byte. The comparison checked the order key in each candidate mesh path against SQLite, verified the 61 manifests pointed at their corresponding meshes and removed only that new path suffix for the comparison.
* [Collection and reinstallation](feature-storage/removal.json) matched all ordered result identities and exact BM25 scores for 31,201 hits, 19,406 with the largest cells removed and 31,201 after reinstall.
* [Eight 1100×760 Vulkan PNGs](feature-storage/screens.json) matched byte for byte using Mesa llvmpipe with an SDL dummy window and headless surface.
* A four-worker offline rebuild from a copy of a schema 4 index restored all 51,100 NOAA records. Both the model and query hashes matched. The second pass reused all five cells without preprocessing.
* A separate test used a custom schema 4 index. Opening it from a second cache failed, leaving the original binding, version and 51,100 records intact. The owning cache rebuilt all five charts. Pruning freed 14.6 MiB, retained all five source manifests and reduced the mesh count from ten to five. Reopening reused every chart. With only retired cells left, a normal prune deferred all five bundles until an explicit custom-index rebuild, then collected them.
* A regression fixture rebuilds an index in a different record order and leaves two old safety variants in place. Both chart taps select the buoy. A control build with the order key disabled selected the wrong object.

[Forced interruption tests](feature-storage/recovery.json) used eight workers and fresh private OSea caches. After the WAL crossed 128 KiB, 2 MiB or 10 MiB, the test stopped its own preparation process with SIGKILL and checked the database, foreign keys and FTS index. The three interrupted stores had 3, 15 and 45 committed cells. Every restart recovered all 54 cells and 146,222 records with matching model and query digests.

### Original schema 6 and 7 comparisons

Run the following historical comparisons in the matching historical checkout. The [historical OSEA 4 workload](#reproduce-the-osea-4-workload) uses a different catalog, feature selection and checksum list.

Use a separate directory for each build and an empty output path. Input files are identified by [SHA-256](feature-storage/inputs.sha256). Public releases change. Supply the retained editions for a byte-identical comparison.

* Put the signed catalogue ZIP at the root of the input directory. Put extracted [NOAA](https://charts.noaa.gov/ENCs/ENCsIndv.shtml) US3NY1AE, US4NY1AQ, US5BOSCD, US5NYCBG and US5NYCDG with updates in `noaa/`.
* Put [USACE U37AG001](https://ienccloud.us/ienc/products/files/u37/ienc_s57/U37AG001.zip) with updates and [ELWIS Weser 1W7WE220](https://www.elwis.de/DE/dynamisch/IENC/File:WW52_2026-09-02_210_367:%20Weser) in `inland/`. The initial DE5NOBRM candidate exceeded the baseline Chart 1 pattern repetition limit and was excluded from both builds.
* [OSea source slice manifest](feature-storage/slices.json) lists the original offsets, checksums and regional pack URLs. The 54 cells span bands 1–6 with counts 24/4/7/7/10/2 including Mallorca and Gibraltar. Repack locally from retained .osea generation sources or the original .pack files. When several generations have the same filename, the packer checks each candidate against the pinned length and SHA-256. The subset catalogue is only for these offline trials. © OpenStreetMap contributors, ODbL 1.0, OpenSeaMap, OpenCPN OSMSHP.

With normal Debian build dependencies, set INPUTS and SLICES to absolute paths. The commands below start in the current checkout and switch to `a72c01f` for the schema 7 comparison, before subsequent changes to OSea normalization and portrayal. Substitute `1378d7c` for the original schema 6 study. Reserve several GiB of temporary space. Place `../paired` on tmpfs for the schema 7 timings or on a block-backed filesystem to measure output blocks. The `runs` and `medians` fields in the generated report correspond to those in the timing files.

```sh
set -eu
git worktree add --detach ../storage-study a72c01f
cd ../storage-study
git worktree add --detach ../storage-base 472914d90b651616432e0c8dc5b06430c9680b84
# Keep portrayal identical on both sides while using main's original storage.
git diff 472914d90b651616432e0c8dc5b06430c9680b84 1378d7cb9e278973f19f9d7d36379b949a284afb -- src/portrayal/enc.cpp | git -C ../storage-base apply -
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

To repeat the historical warm reader comparison, build `../candidate` from `4edd4e0c7a78f32e4b999c060b2dcc03ac4f29ef` and prepare fresh caches with that build using `paired.py`. Keep the last pair. Use the same compiler and Release flags for all three builds. The two schema 6 readers open the same files.

```sh
git worktree add --detach ../storage-previous de22f0285b00f2d9129102460e74e64fede1154d
cmake -S ../storage-previous -B ../previous -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build ../previous -j4 --target chart-feature-store
sh tools/storage/build-read.sh ../storage-previous ../previous
python3 tools/storage/replay.py ../paired ../base ../previous ../candidate > ../replay.json
python3 tools/storage/replay.py ../paired ../base ../previous ../candidate \
  --readers-only osea --rounds 18 > ../replay-osea.json
```
