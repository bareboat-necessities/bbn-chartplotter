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
