# CM93 version 2 reader

Reads CM93 version 2 cells that a user already owns. No CM93 data is included or downloaded.

## Credits

The CM93 version 2 file format has no public specification. This reader relies on what [OpenCPN](https://opencpn.org) found out about it and published in [`gui/src/cm93.cpp` and `gui/include/gui/cm93.h`](https://github.com/OpenCPN/OpenCPN/blob/0d3e5d905ee9f3289f64f7f23e997550e135f08b/gui/src/cm93.cpp):

* Copyright (C) 2010 by **David S. Register**, author of OpenCPN and its CM93 support
* with later work by the [OpenCPN developers](https://github.com/OpenCPN/OpenCPN/blob/0d3e5d905ee9f3289f64f7f23e997550e135f08b/Authors.adoc)

Those files are free software under the GNU General Public License, version 2 or, at your option, any later version.

## What comes from OpenCPN

* the byte substitution table of the cells
* the layout of the cell header, geometry tables and object records
* the encoding of attribute values, soundings and positions
* the grid of cells, their file names and the compilation scale of each letter
* the dictionary files and their columns
* the meaning of object classes and attributes that S-57 does not have, such as `ITDARE`, `_m_sor`, `_slgta` and `COLMAR`
* the meaning of the general marks `_boygn`, `_bcngn` and `GENNAV` and of the attributes `CATTOW` and `_lcode`, from its S-52 symbol table `data/s57data/chartsymbols.xml`
* the drawing instructions for text, traffic lines and boundaries
* the unit and sign of the position offsets `_wgsox` and `_wgsoy`, which OpenCPN applied until March 2011

## What is different here

The code in this folder is a new implementation in 2026 by Mikhail Grushinskiy for BBN Chartplotter. It shares no classes with OpenCPN and does not use its drawing code. It checks every record against the length of its table, converts objects to the S-101 feature model with the crosswalk that BBN uses for S-57 cells and leaves meshes, indexes and drawing to the common chart pipeline.

This folder is distributed under the GNU General Public License, version 3 or later, like the rest of BBN Chartplotter. See `COPYING`.

CM93 is a product of C-MAP. Neither C-MAP nor the OpenCPN project endorses this reader.
