# OpenSeaMap matched-view comparisons

The left panels use the BBN native Vulkan renderer. The right panels use JOSM's standard OSM style and OpenSeaMap's INT-1 style on the same original vector snapshot. Each pair shares the same north-up EPSG:3857 view and 1200 × 800 map pixels.

BBN uses the darker blue S-101 `PRTSUR01` incompletely surveyed pattern over light blue water with unknown depths. It traces waterway banks from source polygons and retains selected shoreline streets and buildings as geometry. Street names and general-purpose points of interest are filtered during import. The reference keeps the original road context. © OpenStreetMap contributors, ODbL 1.0. [OpenStreetMap copyright](https://www.openstreetmap.org/copyright)

[Source and camera manifest](manifest.json) · [CI run](https://github.com/bareboat-necessities/bbn-chartplotter/actions/runs/48883243655)

## Suomenlinna harbour, Helsinki

![Matched comparison](helsinki-comparison.png)

[Native panel](helsinki-native.png) · [Reference panel](helsinki-reference.png)

Searchable names in BBN include Varvilahti, Länsi-Mustan salmi, Suomenlinna, Suomenlinnan Pursiseuran (SuPs) satama, Suomenlinna church, Suomenlinna, päälaituri. Excluded source names include Suomenlinnan huoltotunneli, Dementjevin sauna, Noakin arkki.

Indexed water-body names include Varvilahti, Länsi-Mustan salmi.

The SQLite audit confirms a shoreline street and building footprint without map labels or descriptive tags. The distant controls were excluded.

## Amsterdam North Sea entrance (IJmuiden)

![Matched comparison](amsterdam-comparison.png)

[Native panel](amsterdam-native.png) · [Reference panel](amsterdam-reference.png)

Searchable names in BBN include Oude Buitenhaven, Nieuwe Buitenhaven, Marina Seaport IJmuiden, Groene HL Nieuwe Zuiderhoofd kop, Kennemerstrand. Excluded source names include Kennemerboulevard, Kwelderpad.

Indexed water-body names include Oude Buitenhaven, Nieuwe Buitenhaven.

The SQLite audit confirms a shoreline street and building footprint without map labels or descriptive tags.

## Warnemünde harbour

![Matched comparison](warnemuende-comparison.png)

[Native panel](warnemuende-native.png) · [Reference panel](warnemuende-reference.png)

Searchable names in BBN include Alter Strom, Warnemünde. Excluded source names include Seestraße.

Indexed water-body names include Alter Strom.

## Malchow drawbridge and the Müritz–Elde waterway

![Matched comparison](malchow-comparison.png)

[Native panel](malchow-native.png) · [Reference panel](malchow-reference.png)

Searchable names in BBN include Malchow, Malchower See, Drehbrücke Malchow, Stadthafen Malchow, Tret-In Bootsverleih. Excluded source names include Lange Straße.

Indexed water-body names include Malchower See.

## Mirower See and Schlossinsel

![Matched comparison](mirow-comparison.png)

[Native panel](mirow-native.png) · [Reference panel](mirow-reference.png)

Searchable names in BBN include Mirow, Mirower See, Schlossinsel, Johanniterkirche. Excluded source names include Mühlenstraße.

Indexed water-body names include Mirower See.
