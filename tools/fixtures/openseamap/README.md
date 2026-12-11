# OpenSeaMap comparison snapshots

The compressed XML extracts pin original OpenStreetMap features for Helsinki, the Port of Amsterdam’s North Sea entrance at IJmuiden, Melbourne’s Hobsons Bay, Warnemünde, Malchow, and Mirow. `sources.json` records the Map API requests, acquisition times, latest element timestamps, decompressed SHA-256 hashes, and comparison cameras. The Warnemünde extract also contains the complete, version-matched members of its harbour water relation. The GeoJSON surface files preserve the full-resolution FOSSGIS coastline geometry within the corresponding test bounds. Melbourne’s land is the complement of the cropped water polygons within those bounds. The surface sources, checksums, and crop commands are also in `sources.json`.

The comparison script verifies all input hashes before it imports or renders them. BBN and JOSM read the same decompressed XML. CI archives those inputs, the separately sourced surfaces, and the exact camera alongside the rendered panels. The reference uses JOSM's standard OSM style with its street labels enabled at the comparison scale and the OpenSeaMap INT-1 style with locally pinned SVG assets.

On Debian Trixie with the build dependencies, `xvfb`, a Vulkan driver, Vulkan validation layers, a JDK, Pillow, and DejaVu installed, run the comparisons with:

```sh
export VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
export VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
export VK_LOADER_DEBUG=layer
xvfb-run -a -s '-screen 0 1400x1000x24 -noreset' python3 tools/compare_openseamap.py \
  build/chartplotter /tmp/openseamap-comparisons --cache-dir /tmp/openseamap-cache
```

© OpenStreetMap contributors. The extracts and derived surfaces are under ODbL 1.0. [OpenStreetMap copyright](https://www.openstreetmap.org/copyright)
