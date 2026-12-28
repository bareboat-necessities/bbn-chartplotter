# Routing storage in Pack v5

Every vector region carries a read-only `routing.sqlite` with SQLite user version 5.
The writable cache uses the same schema. Remove an obsolete writable
`routing.sqlite` with the application closed before preparing charts again.
Keep the chart database and the separate routing preferences.

The `sources` table interns each generation fingerprint once. A single
`geometry` row holds both hints, keyed by source ID and the 64-bit hash of
the original chart WKB. The table uses WITHOUT ROWID. Counts and checksums
cover the stored payload and its source identity.

* Outlines store a retained-vertex bit mask per changed coordinate run and
  a rotation for closed rings whose starting vertex changed. Unchanged runs
  require only a tag.
* Triangles store three delta-coded vertex ordinals. The reader reconstructs
  the same edge midpoints on the existing 10⁻⁷ degree grid.
* A literal payload represents coordinates introduced during processing that
  cannot be expressed as chart references. Each record carries one encoding.
  All fixed-size fields are little-endian.

Preparation reuses connections across batches of up to 4 MiB of input,
checks each new encoding against its decoded bytes before committing and
prunes retired sources only after a complete stable scan. Installed hits
stay in the pack. The checksum scan runs with `--verify-routing`.
Reading a hint also checks the reconstructed bytes. Route validation
continues to use the original chart features and their full precision.

## Measurements

Local comparison with 4 KiB SQLite pages, one transaction and the same sorted
records, including database overhead. The v5 writer and reader checked every
outline and portal against the original byte sequence.

| Sample | Outlines | Triangles | Prior bytes | v5 bytes | Reduction factor |
| --- | ---: | ---: | ---: | ---: | ---: |
| Three GDAL S-57 fixtures | 14 | 2,083 | 217,088 | 24,576 | 8.83× |
| Japan OSEA sample, 121 tiles | 3,049 | 0 | 30,412,800 | 512,000 | 59.4× |
| Natural Earth polygon stress test | 5 | 56,380 | 2,285,568 | 335,872 | 6.80× |

The polygon stress test uses synthetic water polygons. Production ratios
depend on chart complexity, page occupancy and mesh coverage. Compare
the sum of installed routing file sizes across the same 18 regions against
17,679,077,376 bytes. A fivefold reduction requires at most 3,535,815,475
bytes. Compare cold routing time on the same inputs separately.
