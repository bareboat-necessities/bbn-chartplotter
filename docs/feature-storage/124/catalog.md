# Retained OSEA catalog memory

The 9,523,046-byte catalog pinned in inputs.sha256 covers 29,957 cells and 391 packs. The benchmark used the same 42,043 map buckets and working limits on Debian Trixie amd64. It checks a digest of cell identity, tile and pack versions, URL, size, offsets and bounds. Both adapters yielded 8091698061412576498. Each value below is the median of six fresh processes run in alternating order.

| Measurement | c4ed98b | Shared pack and binary tile digest |
|---|---:|---:|
| Retained C++ allocation count | 299,483 | 180,828 |
| Retained requested bytes | 30,228,468 | 19,389,602 |
| Allocator slack, bytes | 2,224,580 | 1,205,326 |
| Total C++ allocation calls | 1,881,933 | 1,614,667 |
| Peak live requested bytes | 52,708,078 | 52,708,078 |
| Load and map construction, ms | 761.8 | 713.8 |
| High-water RSS, KiB | 110,656 | 110,882 |
| Post-load PSS, KiB | 84,579 | 84,843 |

Build tools/storage/catalog.cpp against the chart-data link dependencies used by provider-catalog-tests, adding -DORIGINAL on the baseline. Pass the catalog filename. The counter covers ordinary C++ new allocations. Each has a measurement header. Slack uses glibc usable size less that header and requested size. Process memory also includes the allocator, parser, libraries and measurement overhead. Retained allocation requests fell 35.9%. Peak allocation stayed unchanged during JSON parsing and neither RSS nor PSS improved. Load times fluctuated across the trials.

## Other structures

Build layout_counts.cpp with the same libraries and pass the 56 prepared meshes for both safety profiles in the one-worker run. Across 59,786 tiles there were 79,600 layout ranges, of which 78,013 visibility values were unique within their tile. Sharing all exact repetitions could save at most 63,480 bytes before references. Only 352 of 704 controllers had empty 40-byte support, a gross ceiling of 14,080 bytes. The four annotation vectors held 9,707,244 bytes of capacity across all tiles. There were 144,032 empty vectors. Their inline headers are a candidate for a separate representation experiment that includes the renderer and picking.

A height tile was 2,880 bytes including 40 bytes of provenance. The shallow size of the raster tile key is 72 bytes excluding the path payload. These are shallow sizes. They do not establish a residency gain from changing the cache layouts. No mesh, terrain, basemap or raster layout changed. The five headless llvmpipe snapshots used in the serialization study matched after catalog compaction.

## Typed inventory fields

The second comparison used the shared pack implementation at 387bedd99990da3a110d38227526506155851745 as its baseline. Use the updated catalog.cpp probe for both builds. Supply the same pinned file alone for the resident catalog or append `--revisions` for the full publication vector. The latter uses the tile SHA as a same-length stand-in for the generated fingerprint. An unchanged catalog refresh skips that vector in normal use.

Producer, standard, horizontal CRS and measurement units use separate enum classes in memory. Empty strings retain their meaning. Unrecognized text owns its original spelling, including local codes and mixed scripts. On this amd64 build ProviderCell fell from 352 to 336 bytes and InventoryRevision from 768 to 688 bytes. SQLite still receives the exact text.

Each column reports the median of six fresh processes, alternating implementations within each workload. Both retained the same map and catalog contents. The revision digest was 6577692701482008545 in every expanded trial.

| Measurement | Catalog, strings | Catalog, enums | With revisions, strings | With revisions, enums |
|---|---:|---:|---:|---:|
| Retained requested bytes | 19,389,602 | 17,981,623 | 64,380,687 | 59,647,481 |
| Retained allocations | 180,828 | 150,871 | 450,354 | 390,440 |
| Allocator slack, bytes | 1,205,310 | 936,273 | 2,947,041 | 2,644,791 |
| Total allocation calls | 1,614,667 | 1,584,710 | 2,273,634 | 2,213,720 |
| Peak live requested bytes | 52,708,078 | 52,708,078 | 64,444,809 | 59,711,634 |
| Load including optional expansion, ms | 1,172.48 | 1,074.38 | 1,312.81 | 1,248.14 |
| High-water RSS, KiB | 110,614 | 110,210 | 110,728 | 110,178 |
| Post-load PSS, KiB | 93,665 | 93,690 | 102,806 | 97,302 |

The catalog saved 1,407,979 requested bytes beyond shared packs. The vector alone saved 3,325,227 bytes, bringing the combined saving to 4,733,206 bytes. The two optimizations together reduced resident catalog allocation requests by 40.5% from c4ed98b. JSON parsing still set the catalog peak. Process RSS changed little. Compare timings within each experiment only, as host load changed between series.

To write an isolated inventory, append a new directory after `--revisions`. Both builds produced byte-identical inventory.sqlite files (SHA-256 `28bdcd3e87b595aaf9f0d7337400e0a0372fe99d15b6b829e63543a481467eb5`). Run `python3 tools/storage/enum_probe.py NEW_DIRECTORY/inventory.sqlite` for the separate disk experiment. It copies 29,957 rows in ID order into two fresh in-memory SQLite tables with 4096-byte pages. Replacing only known producer and standard strings with integers reduced revision table pages from 12,304,384 to 11,120,640 bytes. The restored row digests matched. This excludes indexes and other tables. The experiment leaves the on-disk schema unchanged.

Provider, inventory, ELWIS, BSB and OSEA tests passed. Cold, warm and changed-safety offline runs over 21 sampled tiles matched the 99,538 ordered records and all prepared meshes and manifests. Palma, Gibraltar and Helsinki llvmpipe PNGs were byte-identical with the same neighboring tiles.

The producer and product types are supplied by [osm-chart-tiles](https://github.com/bareboat-necessities/osm-chart-tiles/blob/e7219abac3db4f69a0ab2d4588b18cb91f515158/include/osea/identity.hpp). BBN stores these enum values directly beside its other provider domains. The reader version selects the product spelling. This keeps the active product unchanged while the v3 publication is checked separately.
