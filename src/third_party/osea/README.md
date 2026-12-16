The MIT-licensed reader and header are copied unchanged from
[osm-chart-tiles](https://github.com/bareboat-necessities/osm-chart-tiles/tree/7cd399302a5120037b792363fe15d76322b70b03)
at revision 7cd399302a5120037b792363fe15d76322b70b03.
Update src/reader.cpp, src/frames.hpp, include/osea/reader.hpp and LICENSE together.

The format-independent producer and product enums in `include/osea/identity.hpp`
come from [osm-chart-tiles at e7219ab](https://github.com/bareboat-necessities/osm-chart-tiles/tree/e7219abac3db4f69a0ab2d4588b18cb91f515158).
The inventory uses those types directly. The active reader still selects the v2 product.
