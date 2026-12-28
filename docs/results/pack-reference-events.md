# NOAA reference station event checks

This report covers the snapshot exporter. The [offline station pack](../packs.md#offline-tides-and-currents) uses harmonics and calculates predictions on demand.

On 22 December 2026 the [90-day export diagnostic](https://github.com/bareboat-necessities/bbn-charts-packs/blob/980cfd8b798185ec8172b95e352463fe21cc4917/docs/results/forecast-963.md) had seven NOAA references with complete regular predictions but no supplementary event series. An optional viewer request could hide a network, decoding or file error from the batch exporter.

Snapshot generation now applies the existing event window validation and disjoint date retries to reference stations too. A confirmed denial must cover the entire date range and every segment. An unresolved HTTP error, partial reply or malformed sequence fails the export. A separate SQLite table, `reference_event_denials`, records the reason when only the extrema or slack product is unavailable. The station retains its time series. Live requests and offline readers continue to use their existing tables.

## Fresh subset replay

The corrected C++20 exporter used the original catalogue rows and fresh responses for 22 December 2026 through 22 March 2027. The Linux amd64 workspace checked the results against an independent repeat acquisition with the original exporter.

| Station | Bin | Regular samples | Events |
| --- | ---: | ---: | ---: |
| 8660754 | — | 13,104 | MLLW extrema denied |
| 8762483 | — | 13,104 | MLLW extrema denied |
| 9751388 | — | 13,104 | MLLW extrema denied |
| KOD0906 | 31 | 13,104 | 617 |
| SEA0304 | 12 | 13,104 | 699 |
| SEA0304 | 14 | 13,104 | 698 |
| SEA0710 | 21 | 13,104 | 708 |

The successful binary products matched byte for byte. The four current series contained 2,722 events. The cause of their original absence remains unknown. The three MLLW event denials persisted across the full request and the split ranges. An offline check of the earlier 7,657 series found 4,103,019 events and no window or continuity errors.

A separate repeat of 82 earlier unavailable station and bin pairs matched the expected list exactly, including ACT1746. The SHA-256 of the sorted external ID and bin list was `23851c2a8fe18d0f0cfd3f333c92733e0f066af03a2a684b1aa3e2b307029abb`. These diagnostics do not replace a complete production export.
