# Feature payload dictionaries

`feature-payload-s57-1.zdict` and `feature-payload-osea-1.zdict` are
Zstandard dictionaries for the attribute payloads of feature schema 11. The
build embeds them in the program. A dictionary holds byte sequences that
recur in the encoded attribute fields of its training charts, such as field
codes, values, units and common texts. It contains no geometry. Changing
either file would make existing schema 11 databases unreadable, so a new
dictionary takes a new number.

The S-57 dictionary was trained on 40 NOAA ENC cells and 6 USACE inland ENC
cells. Works of the US government are in the public domain in the United
States.

The OSEA dictionary was trained on 854 OpenSeaMap community tiles from
Europe, Australia and Japan. It contains fragments of OpenStreetMap data.

© OpenStreetMap contributors, available under the
[Open Database License 1.0](https://www.openstreetmap.org/copyright) •
OpenSeaMap • OpenCPN OSMSHP

`docs/feature-storage.md` in the source tree describes how to train and
evaluate a dictionary.

SHA-256 of the supplied files:

* `feature-payload-s57-1.zdict`
  `fa1b9658c1cc7ff88675a29a81fac3bd44853da4de5259b432903e179da0416c`
* `feature-payload-osea-1.zdict`
  `54287736f121e3c166974e20fc366ed558cda3add4c8fe60b6fed5e8cd84a814`
