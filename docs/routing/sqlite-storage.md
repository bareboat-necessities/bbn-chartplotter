# Routing cache

`routing.sqlite` retains the existing `outlines_v1` table. `mesh_v1` is a
WITHOUT ROWID table with a text primary key, a portals blob and a checksum.
The key includes the source fingerprint and XXH64 of the original WKB.
A record contains three longitude/latitude pairs in signed little-endian
32-bit integers at 10⁻⁷ degrees, 24 bytes per triangle. This represents three
edges without separate edge rows. No C++ layouts or pointers are serialized.

Each preparation batch is transactional. Replacement of a chart produces
different keys and leaves unrelated keys reusable. The reader rejects malformed
payloads, invalid coordinate ranges and checksum mismatches. A local miss
regenerates from original geometry. Verification runs SQLite quick_check and
checks payloads. Checksums detect accidental corruption only. A completed
full scan removes records whose fingerprint no longer appears in the active
sources. Regional scans leave unrelated records intact. SQLite reuses the
free pages. The local database uses the diskCacheMiB setting as a growth
limit, with an existing larger file retaining its current page count.
The limit excludes temporary files and transaction journals. Delete only
the disposable routing index with the engine stopped to shrink it immediately.
