# BBN Chartplotter user guide

[Installation, controls and chart gallery](../README.md) · [Chart sources](#choose-a-chart) · [Offline use](#prepare-for-offline-use) · [Display](#chart-portrayal) · [Routes](#plan-a-route) · [Find places](#find-places-on-the-chart) · [Search](#search-chart-objects) · [Basemap](#basemap) · [Relief](#relief) · [Resource limits](#resource-limits) · [Export](#snapshots-and-pdfs)

## First launch and network access

Complete [Setup](setup.md) to choose a language, enter boat and antenna measurements and install the required world basemap. Add detailed [chart packs](packs.md) for the waters you want to view. Press **F6** to revisit settings. **Ctrl+K** opens chart installation directly.

New viewer profiles start in **packs-only** mode. Choose the mode that matches how you want to get charts.

| Viewer option | While browsing | Pack installation |
| --- | --- | --- |
| `--packs-only` | Uses installed and cached data | Allows catalogue access and explicit downloads |
| `--offline` | Uses local data | Import local manifests and volumes |
| `--online` | Allows provider downloads and background preparation | Allows catalogue access and explicit downloads |

These flags override the saved mode for one run. For interactive examples that need uncached charts, add `--online`. Batch commands use their own arguments. Pass the same `--packs-dir` if Setup uses a custom folder.

## Choose a chart

Use `--area` to select overlapping charts and fit them to a box. Use `--view` for a frame without the usual margin. Both take **west, south, east, north** in decimal degrees. If the window has a different aspect ratio, the viewer expands the frame to fit. Add `--size 1280x800`, `--rotation 30` or `--tilt 65` to set window size, clockwise rotation and tilt from overhead (0–80°).

```sh
chartplotter --list-chart-providers
chartplotter --area=-74.04,40.68,-73.99,40.71
chartplotter --chart-provider noaa --chart-provider usace --area=-79.965,40.455,-79.928,40.483
chartplotter --cell US4NY1AQ --cell US5NYCBG --cell US5NYCDG
```

The viewer starts with the visible area. Broader charts can appear first while finer detail loads. At world scale the basemap takes over. A location or file on the command line takes precedence over the starting view in Setup. Without either, the viewer can restore the last saved NOAA view, including rotation and tilt. Use **Home** to return to the starting view during a session.

To add [prepared charts](packs.md), tap **Packs** in the status bar or Layers menu, or press **Ctrl+K**. The same screens are available in Setup. Choose **Browse catalogue** to find a region, turn on **3D relief** for matching terrain, then tap **Download**. Use **Hide** to keep using the chart while installation continues. Reopen **Packs** to check progress or manage installed charts.

For USB installation, open **Packs → Import from files** and select the folder containing the manifest and numbered volumes. Follow the [offline installation instructions](packs.md#usb-and-offline-use). To check a pack, tap it on the **Charts** page and choose **Verify installation**. To uninstall it, choose **Remove** and confirm. **Check for updates** on the same page looks for newer revisions of your installed charts, and **Update all** installs them. See [chart updates](packs.md#maintenance).

Press **Shift+L** to switch individual providers, including **Local ENC files** when present. **Show all** followed by **Apply** also enables NOAA online tiles and can start downloads. **Nautical charts** hides the whole group without losing the individual selections. The basemap and 3D relief have separate switches. The **Layers hidden** notice indicates a filter on a layer enabled at startup.

**German inland (ELWIS)** and **US inland (USACE)** start enabled. The online viewer queues overlapping waterway packages from a country or regional view, starting near the center. A country view can fetch the whole inland catalog. ELWIS groups several charts in one ZIP. At country scale, blue lines trace the charted waterways over the map as packages arrive, even while the camera stays still. The overview uses generalized waterway axes, tracks or banks from cached charts. It also works offline. Zoom closer for detailed inland charts. The blue lines show where charts are available and do not indicate depth or a safe route. Use `--prefetch-nm 0` to skip read-ahead, or turn off an inland layer to exclude it.

### Local charts and updates

Open an exchange-set ZIP, a single cell or a directory. Keep `.001`, `.002` and subsequent updates alongside the base `.000` file. Keep supporting `.TXT` files there too. For NOAA downloads, see the [individual cells](https://charts.noaa.gov/ENCs/ENCsIndv.shtml), [regional ZIP files](https://charts.noaa.gov/ENCs/ENCs.shtml) and [ENC User Agreement](https://charts.noaa.gov/ENCs/ENC_Agreement.shtml).

```sh
chartplotter /path/to/NOAA-charts.zip
chartplotter /path/to/US5BOSCD.000
chartplotter /path/to/ENC_ROOT
```

For NOAA ENC Viewer imagery, switch on **NOAA online tiles** or use `--portrayal noaa`. Zooming requests an image at the new scale. Reopen the same extent, window size and [scale](#larger-text-and-symbols) to reuse a cached image. The composite covers the charts selected in the piano. Turn it off to see individual charts.

```sh
chartplotter --cell US5BOSCD --portrayal noaa --size 1280x800 --prepare-only
chartplotter --cell US5BOSCD --portrayal noaa --size 1280x800 --offline
```

### S-101 charts

BBN opens unencrypted S-101 charts: one `.000` file, a folder, or an S-100 exchange set with its `CATALOG.XML`, as a folder or a ZIP.

```sh
chartplotter /path/to/S100_ROOT
chartplotter /path/to/exchange-set.zip
```

![A made-up S-101 chart by day and at night](s101/harbour.png)

*A made-up chart. The names, light sectors and restricted area are drawn by the rules of the IHO.*

BBN keeps each S-101 chart in the cache folder. An update set can hold only the new files, so open it the same way when it arrives.

- Updates are applied in order. When one is missing, damaged or too old, the chart stays at its last good update and BBN names the problem. A later update waits until the missing one arrives.
- A new edition or a reissue replaces the chart. A cancellation removes it.
- When you have the S-57 and the S-101 chart of the same cell, BBN draws the one with the later issue date, or the S-101 chart if the dates are equal. The [chart piano](../README.md#chart-piano) shows both and marks the other one **Replaced**. Tap that key to draw it instead. **Reset** returns to the automatic choice.

The details panel shows restrictions, contacts, service hours, nautical information and quality, along with the edition and issue date. Text appears in the interface language where the chart has it, then in English, then in the first language it has. `chart-query` prints the same details with its `search` and `point` commands. Choose the language with `--language`, for example `--language fr`.

Read the warnings in the [status bar](#status-bar) and the details panel. BBN draws a chart that has names from outside the IHO feature catalogue 2.1.0, and lists those names. Charts of the 1.x editions are test data. **BBN does not check signatures**, so it cannot tell whether a chart is genuine. Encrypted charts do not open.

### Raster sheets

Use `--chart-cell` with the matching provider to request a sheet. To prepare a particular view, specify the same size, position and filter you plan to use in the viewer. Repeat the command without `--prepare-only` and add `--offline` to check it.

```sh
chartplotter --chart-provider brasil --chart-cell brasil:1501 --prepare-only \
  --view=-43.21,-22.94,-43.10,-22.87 --size 1280x800
chartplotter --chart-provider peru --chart-cell peru:2235 --prepare-only \
  --view=-77.175,-12.062,-77.137,-12.038 --size 1280x800
```

For Brasil, `--download-brazil-raster-snapshot` installs the entire [OpenCPN Brasil RNC bundle](https://github.com/chartcatalogs/br_rnc_archive/releases/tag/2025-11-13). A radius download that includes Brasil also caches the whole archive. In the viewer, a server that declines partial requests can trigger a full download. A local import scans subdirectories and keeps newer installed sheets. Check each chart's own edition and notices.

```sh
chartplotter --download-brazil-raster-snapshot
chartplotter --offline --import-brazil-raster /path/to/OpenCPN/RNC/BRASIL
```

For Perú, zoom from the country view into a port or river. Teal outlines show approximate coverage. A country view can download all 104 sheets. To limit transfers, start with a close view and `--prefetch-nm 0`. Use `--refresh` to check both publisher listings. Neither listing establishes chart currency.

The Amazon uses IDs `peru:4101-01` through `peru:4101-25`. An existing national Amazon bundle remains available as `peru:4101` in place of the individual sheets. Ucayali IDs run from `peru:5301-01` at Atalaya to `peru:5301-67`. **SEHINAV river rasters are for reference only and do not replace official paper charts.**

```sh
chartplotter --chart-provider peru --view=-82,-19,-68,1
chartplotter --chart-provider peru --view=-77.6,-12.3,-76.8,-11.5
chartplotter --chart-provider peru --chart-cell peru:4151 --view=-73.27,-3.78,-73.18,-3.71
```

To save Pucallpa's overlapping Ucayali sheets 23 and 24, then prepare and open them without a connection, use the same cache for all three commands. The separate harbor plan 5371 is unavailable.

```sh
chartplotter --chart-provider peru --no-relief --download-radius=-74.50,-8.41,1
chartplotter --chart-provider peru --offline --prepare-only --view=-74.51,-8.42,-74.49,-8.40
chartplotter --chart-provider peru --offline --view=-74.51,-8.42,-74.49,-8.40
```

For both countries, `--raster-scaling detail` is the default. Use `smooth` for plain area averaging when zooming out or `original` to disable filtering. **O** compares original and filtered marks. Printed depths are part of the image. Object searches and depth queries need vector data. See [raster scaling](raster-scaling.md) and [provider coverage and reuse terms](chart-provider-access.md#brazil-and-peru-raster-charts).

### CM93 files

BBN opens CM93 version 2 cells from local files. It has no download or chart pack for them. Point `--import-cm93` at a folder that contains the cells, plain or compressed with `.xz`, in any depth of subfolders. The import also needs `CM93OBJ.DIC` and either `ATTRLUT.DIC` or `CM93ATTR.DIC`. It looks for them in the folder and in the folders above it.

```sh
# Import all cells and prepare them
chartplotter --import-cm93 /path/to/CM93v2 --prepare-cached
# Or import all cells and prepare one view
chartplotter --import-cm93 /path/to/CM93v2 --view=-74.2,40.4,-73.7,40.9
# Prepare all cells imported earlier
chartplotter --chart-provider cm93 --prepare-cached
```

Run the first preparation while online. It downloads the IHO S-101 portrayal catalogue with the symbols, which CM93 files do not contain. `chartplotter --prepare-catalogue` downloads it alone. Without the catalogue `--prepare-cached` stops with an error, and the viewer draws simplified built-in symbols and shows a warning in the upper left corner of the chart. Close and reopen the viewer after the catalogue is there. It then prepares the cells again with the S-101 symbols.

The import copies each cell with the dictionary entries it uses into the cache, so the original folder may go away afterwards. A repeated import keeps unchanged cells and replaces changed ones. Cells that cannot be read are listed and left out. The viewer prepares a cell when you first look at it and continues with the other imported cells while it is idle. A worldwide set takes a long time and a lot of disk space.

Each scale letter has a fixed usage band:

| CM93 scale | Compilation scale | Usage band |
| --- | --- | --- |
| Z, A | 1:20,000,000, 1:3,000,000 | 1 Overview |
| B | 1:1,000,000 | 2 General |
| C | 1:200,000 | 3 Coastal |
| D | 1:100,000 | 4 Approach |
| E, F | 1:50,000, 1:20,000 | 5 Harbor |
| G | 1:7,500 | 6 Berthing |

BBN converts the objects to the S-101 feature model, as it does with S-57 cells, so depth shading, safety contours, light sectors, object details and `chart-query` work the same way. An object class that S-57 does not have becomes the closest S-57 class and keeps its CM93 name in the source attribute `CM93_CLASS`. CM93 often stores a buoy or beacon as a general mark. BBN then finds its class from the category or the colors, for example a cardinal buoy from yellow and black. If CM93 does not state the shape of the mark, BBN draws a buoy as a pillar, or as a superbuoy if it is an ocean data or large navigational buoy, and a beacon with the general beacon symbol. It then adds the source attribute `CM93_NOTE`. An installation buoy has one symbol for all shapes and needs no note. Many cells also place a light or topmark at a buoy without linking the two. BBN joins an unlinked light or topmark to a buoy or beacon within 10 m and moves it to the position of that mark. It joins such a light to a tower or building too. Text on the chart, traffic lines and boundaries have no such class. BBN draws them the way OpenCPN does and leaves out text that repeats the name of an area. It stores objects of any other class without drawing them and lists these classes when it prepares a cell.

After the first import these charts belong to the default providers. **C-MAP CM93** in **Layers** switches them on and off. Within a usage band official charts go first and lie on top. **Do not use CM93 for navigation.** The data has not been updated for many years.

Some cells state how far their positions are from WGS 84. The import counts these cells and prints the largest offset. By default BBN shows the charts as they are, like OpenCPN, which stopped using the stated offsets in 2011. To shift the cells by them, repeat the import with `--apply-cm93-offsets`:

```sh
chartplotter --import-cm93 /path/to/CM93v2 --apply-cm93-offsets
```

Compare the result with an official chart or your GPS track, because the stated offsets can be wrong. Import again without the option to go back. The chart index keeps the offsets as `_wgsox` and `_wgsoy` on the coverage objects.

The file format is known from [OpenCPN](https://opencpn.org), whose CM93 support was written by David S. Register. See the [credits](../src/legacy_cm93v2/NOTICE.md).

## Prepare for offline use

For the [New York example](../README.md#prepare-an-area-for-offline-use), `--download-radius` takes longitude, latitude and nautical miles, up to 500 NM. It downloads packages that intersect the area and available terrain data. Use `--no-relief` for charts alone, or repeat `--chart-provider` to limit sources.

For one chart, `--prepare-only` runs without a display. Use `--refresh` while online to check for a new edition. For periodic checks as you encounter charts, set `--cell-max-age HOURS` and `--catalogue-max-age HOURS`. Zero disables the corresponding age check. A failed update leaves the previous installed edition available.

```sh
chartplotter --prepare-catalogue
chartplotter --cell US5BOSCD --refresh --prepare-only
chartplotter --cell US5BOSCD --offline
```

The default cache is `$XDG_CACHE_HOME/chartplotter` or `~/.cache/chartplotter`. Keep the same `--cache-dir DIR`, `--feature-db FILE` and portrayal settings during preparation and viewing. Use `--catalogue /path/to/Signed101_PC_2.1.0.zip` to prepare a local copy of the IHO portrayal catalogue.

`--prepare-cached` prepares cached vector charts, including inland ENCs, and installed basemaps. Use [view-specific preparation](#raster-sheets) for raster charts. Keep source files, updates and the catalogue. For an incompatible feature index, select a fresh `--feature-db` path before running `chartplotter --offline --prepare-cached` and prepare any unregistered local files again. Repeat for each custom index before using `--prune-cache`. See [rebuild instructions](feature-storage.md#format-and-rebuild).

Installed [prepared packs](packs.md) already include standard meshes and vector routing indexes. You can use them without running `--prepare-cached`.

### Copy a prepared cache to another computer

A prepared cache directory works on another computer, including between Linux and Windows and between x86-64 and ARM. Prepare charts, basemaps and relief on a fast computer, then unpack the cache on the boat. The cache records its own files relative to itself. Sources outside it, such as a local chart folder, stay at their absolute paths and must exist at the same place on the other computer.

Close every `chartplotter` and `chart-query` process that uses the cache before you pack it, so SQLite finishes its write-ahead logs. Then archive the whole directory with an archiver that keeps modification times, such as `tar`, which is also built into Windows:

```sh
cache="${XDG_CACHE_HOME:-$HOME/.cache}/chartplotter"
chartplotter --cache-dir "$cache" --offline --prepare-cached
chartplotter --cache-dir "$cache" --offline --prepare-cached-relief
tar -C "$cache" -czf chartplotter-cache.tar.gz .
```

On the other computer, unpack into an empty cache directory. On Windows the default is `%LOCALAPPDATA%\bbn-chartplotter\cache`:

```sh
mkdir -p "$HOME/.cache/chartplotter"
tar -C "$HOME/.cache/chartplotter" -xzf chartplotter-cache.tar.gz
```

The `fingerprints` directory remembers the digest of each source by its place in the cache, size and modification time, so the unpacked cache opens without reading its sources again. A copy that loses modification times still works, such as `cp -r` without `-p` or copying the directory through a FAT-formatted USB drive. Its first start reads each source once to check it. Keep the feature index at its default place, `features.sqlite` in the cache. An index outside the cache names the cache by its absolute path and must be prepared again on the other computer with a fresh `--feature-db`. For incompatible cache formats, follow the [rebuild instructions](feature-storage.md#format-and-rebuild).

### Download a whole chart collection

Choose any combination of regions. Each OSEA option downloads a separate catalog and every published scale in that region. Each shared pack is downloaded once. NOAA includes every active US ENC in its catalog, including Alaska, Hawaiʻi and US territories. Inland providers and relief have separate downloads.

```sh
chartplotter --download-osea-europe
chartplotter --download-osea-australia
chartplotter --download-osea-japan
chartplotter --download-noaa-usa
chartplotter --offline --download-osea-europe --download-noaa-usa
```

When any NOAA cells need downloading, `--download-noaa-usa` fetches one [All_ENCs.zip](https://charts.noaa.gov/ENCs/ENCs.shtml) alongside the separate catalog check. It copies the compressed data of each needed cell, its updates and supporting files into the usual per-cell ZIP cache without recompressing it, then removes the national ZIP. Allow space for both during import. A complete, current cache skips the ZIP transfer. For a small area, use `--download-radius` to fetch individual charts.

Plan for several gigabytes per collection and additional space for preparation. The commands run without a display. Online, they check the latest catalogs, reuse valid files and retry missing or damaged packages. Run the same command again after an interruption. Add `--refresh` to check cached NOAA cells for updates. Use `--download-jobs 2` to reduce concurrent package downloads from four to two. This setting does not split the national ZIP transfer.

The last command checks both collections against the saved catalogs without network access. A missing or invalid package, or an OSEA release still being published, results in a nonzero exit code. To prepare downloaded charts before leaving the network, run `chartplotter --prepare-catalogue` followed by `chartplotter --offline --prepare-cached`.

After a second without a pan or zoom, the viewer starts preparing cached charts for enabled providers, including other tiles in downloaded OSEA packs. It can prepare two cells at once after three seconds and up to four after six seconds, subject to worker and memory limits. A new view cancels unfinished background work and gives visible charts priority. This sweep uses only local files. The nearby download radius still controls speculative transfers.

### Check installed charts

```sh
cache="${XDG_CACHE_HOME:-$HOME/.cache}/chartplotter"
chart-query "$cache/chart-inventory.sqlite" inventory installed
chart-query "$cache/chart-inventory.sqlite" inventory installed US5BOSCD
```

Omit `installed` to include catalogue entries. The results show source availability, freshness, preparation, activation and any reported failures.

### Cache European OpenSeaMap tiles

**For evaluation only. Depths are unknown. Do not use OSEA for navigation.** Cache the Helsinki packs and the portrayal catalogue online, then test the view offline. Use the same provider in each chart command.

```sh
chartplotter --prepare-catalogue
chartplotter --chart-provider openseamap --no-relief --download-radius=24.96,60.15,4
chartplotter --chart-provider openseamap --offline --prepare-cached --prepare-jobs 4
chartplotter --chart-provider openseamap --offline --view=24.935,60.134,24.995,60.154
```

On a Raspberry Pi, use a separate cache for a short trip if you already have a whole region downloaded. A radius selects complete OSEA packs. The offline command prepares all cells in those packs, plus any other cached cells from the selected provider. To reuse the results, open the viewer with the same cache directory.

```sh
cache="$HOME/.cache/chartplotter-tokyo"
chartplotter --cache-dir "$cache" --prepare-catalogue
chartplotter --cache-dir "$cache" --chart-provider openseamap --no-relief --download-radius=139.8,35.5,80
chartplotter --cache-dir "$cache" --chart-provider openseamap --offline --prepare-cached --prepare-jobs 4
chartplotter --cache-dir "$cache" --chart-provider openseamap --offline --view=139.6,35.3,140.0,35.7
```

Use `--chart-cell openseamap:b5_247500000_600000000` with `--chart-provider openseamap` to select a specific Helsinki tile. See [European coverage, zoom bands and cache checks](openseamap.md).

## Chart portrayal

**P** cycles palettes. **D** selects standard, overview or full detail for native charts. Overview hides more optional detail. Full still respects scale limits encoded in the chart and portrayal catalogue. Press **F9** for visibility counts and reasons near the pointer. [Scale-dependent portrayal](scale-dependent-portrayal.md)

| Setting | Effect |
| --- | --- |
| `--palette day\|dusk\|night` | Select the initial IHO palette. Press `P` to change it while the chart is open. |
| `--symbols traditional\|simplified` | Select buoy and beacon artwork. Traditional is the default. |
| `--label-scale PERCENT` | Bring chart text in at closer zoom levels. Defaults to 100. Use 50 for half the normal scale denominator or 0 to hide chart text. |
| `--declutter standard\|overview\|full` | Set the vector chart visibility mode. Press `D` to cycle modes while the chart is open. |
| `--symbol-density PERCENT` | Adjust the scale at which optional symbols become eligible. Range 25–200, default 100. |
| `--sounding-density PERCENT` | Adjust the selection density of original vector soundings. Range 25–200, default 100. |
| `--soundings on\|off` | Show depth soundings. Defaults to on. |
| `--sounding-units meters\|feet\|fathoms` | Set the units for vector chart depth labels, tide levels, current station depths and depths in the `Ctrl+G` information panel. Press `U` to cycle units while the chart is open. Safety thresholds remain in metres. |
| `--layer NAME` | Use `relief` for terrain alone, `nautical` for charts alone, `all` for every layer, or select an individual layer listed by `chartplotter --help`. |
| `--boundaries symbolized\|plain` | Select the area boundary style. |
| `--safety-depth M` and `--safety-contour M` | Set the sounding and contour thresholds. |
| `--shallow-contour M`, `--deep-contour M` and `--depth-shades 2\|4` | The default is four shades, including PDF output. Explicit `--depth-shades 4` reuses the default mesh. Use `--depth-shades 2` to prepare a separate two-shade mesh. Older default meshes need one preparation with the new settings. |
| `--shallow-pattern on\|off`, `--contour-labels on\|off` and `--data-quality on\|off` | Select chart overlays. |
| `--shallow-water-dangers on\|off` | Use isolated-danger symbols for hazards in shallow water. |
| `--date-range YYYY-MM-DD,YYYY-MM-DD` | Show date-dependent features active in the inclusive range. |

**F7** edits the safety contour and **F8** edits the safety depth in the native viewer. Enter metres and press **Enter** to apply or **Esc** to cancel. The [status bar](#status-bar) shows preparation progress and failures. Expand it to compare requested and effective values. If a change fails, the previous settings stay active. Re-enter the value to retry.

Each cell uses the requested safety contour or its next deeper encoded contour. If neither exists, the viewer reports the contour as unavailable and applies the requested threshold to depth areas. The safety depth controls sounding emphasis separately. Changing display units leaves both thresholds in metres. See [IHO S-52 §3.2.2](https://iho.int/uploads/user/pubs/standards/s-52/S-52%20Edition%206.1.1%20-%20June%202015.pdf#page=40) and [IHO S-98 §11.6.1](https://iho.int/uploads/user/pubs/standards/S-98/S-98%20Ed%203.0.0_FINAL.pdf#page=29).

### Without the S-101 catalogue

While the IHO S-101 portrayal catalogue is missing, the viewer draws S-57 and CM93 charts with simplified built-in symbols and shows a warning in the upper left corner of the chart. Connect to the internet and run `chartplotter --prepare-catalogue` to get the full symbols.

The built-in symbols cover:

- **Dangers:** rocks, wrecks, obstructions, foul ground, islets, drying ledges of rock or coral, piles, bridge supports, fish stakes, marine farms, log ponds, oil barriers, breakers and overfalls, rapids, sand waves, kelp, ice, magnetic anomalies and new objects. The water over a danger is shaded when it is no deeper than the safety contour. It is also shaded when the depth is unknown, except over foul ground and wrecks charted as not dangerous. Overhead cables, pipelines and conveyors show their clearance.
- **Buoys, beacons and lights:** the charted shape, colors and topmark. When a cell leaves out the colors of a cardinal, isolated danger, safe water or special mark, the IALA colors apply.
- **Areas:** the limits of restricted, caution, precautionary, military, dumping, cable, pipeline, anchorage and offshore production areas, with signs for no entry, no anchoring and no fishing. Large areas repeat their signs. Traffic lanes have an arrow in the direction of traffic.
- **Zones:** harbor, fishery, customs and territorial limits, as thin dashed lines.

These parts of S-101 portrayal are missing: the isolated danger symbol that depends on the surrounding depth, data quality, magnetic variation, tidal stream tables, radar reflectors, inland notice marks, the pattern fills of areas, and the dusk and night palettes. Search and inspection still find objects that have no symbol.

### Larger text and symbols

If letters and symbols are too small to read, or the screen is large and far away, press **Ctrl** with **+**. **Ctrl** with **−** goes back a step and **Ctrl+0** returns to normal. You can also choose **Magnification** in the menu **☰**. The same settings are in Layers, in steps of 25%.

| In Layers | Option | Effect |
| --- | --- | --- |
| **Magnification** | `--magnify FACTOR` | Enlarge text, panels and the chart together. |
| **Chart symbol size** | `--symbol-scale FACTOR` | Set the size of chart symbols, soundings and names. It follows the magnification unless you change it. |
| **Button size** | `--button-scale FACTOR` | Set the size of buttons and touch rows. They grow half as much as the text unless you change it, because they start out large and cover the chart. |

Factors run from 1 to 4. `--magnify 2` is 200% in Layers, with buttons at 150%. Changing the magnification makes the other two follow it again.

- Panels need at least 320 logical pixels on the short side of the window. In a small window they stop growing there, while chart symbols continue to the size you chose.
- Magnification enlarges what is in view, so less of the chart fits. Zoom out to see more. On vector charts, a start with a fixed `--view` keeps the whole area, with the detail of a smaller window. Soundings may then appear only after you zoom in. Larger symbols alone keep the same area in view, but crowded names and soundings give way to each other.
- Symbols and text printed on raster charts are part of the picture. They grow with the magnification or when you zoom in, not with the symbol size. A start with `--view`, `--area` or a chart ID that shows Brasil or Perú sheets, or uses `--portrayal noaa`, therefore zooms in by `--magnify` and `--ui-scale` and shows the middle of the area. Zoom out to see all of it. Snapshots do the same.
- In a small window, raster charts stop growing where the panels do. Zoom in to go further.
- **NOAA online tiles** also grow with the magnification, not with the symbol size. NOAA draws the image again with larger symbols and text, so it stays sharp. Zooming out at a larger size leaves out buoys and soundings sooner, as in a smaller window.

The viewer remembers a change made with the keys, the menu or Layers for the next start. Options take priority for that run, and are not remembered themselves. Snapshots and batch renders use only the options.

### Phones and touchscreens

The chart has zoom and menu buttons at the lower right on every screen, for a mouse as well as a finger. A touchscreen, or a display under 500 logical pixels on its short side, adds the keypad and larger rows. The layout adapts to upright and sideways phones from 320 pixels across.

- **MOB** at the lower left marks a [man overboard](#man-overboard).
- **+** and **−** zoom. You can also pinch. Drag with one finger to pan and with three to rotate and tilt.
- **☰** opens the menu. The first row opens panels. Below it are switches, which light up when they are on, then settings with their present value. **Hold a symbol to see its name** without using it, or point at it with a mouse. Switches and settings change with each tap and leave the menu open. Tap ✕ or the chart to go back.
- **Safety contour** and **Safety depth** open a keypad. Enter metres and tap **Apply**. Without a touchscreen, type the number and press **Enter**.
- In the route editor, names have a full keyboard and boat dimensions a number pad with **−** and **+** steps. A value you open is highlighted and the first key replaces it. Tap the value to edit it instead.
- Tap near a symbol to inspect it. Tap the same place again for the next object there. For small or crowded objects, turn on **Center cursor** and move the chart under it.
- Swipe sideways in Layers to change pages. Hold a chart key for its options.

| Option | Effect |
| --- | --- |
| `--touch-controls auto`, `on` or `off` | Show the zoom and menu buttons, with the keypad and larger rows once a touchscreen is found or first used (default), show all of them, or show none. |
| `--ui-scale auto` or `0.5`-`4` | Enlarge the controls, texts, chart symbols and [raster charts](#larger-text-and-symbols) together. Automatic scaling enlarges them only on phones with dense displays, to about 160 logical pixels per inch. Set it yourself if they look too small or too large. [Magnification](#larger-text-and-symbols) comes on top of it. |

### Status bar

The bottom row shows the display scale, coordinates at the center of the view, active chart and ground resolution. Icons mark rotation, tilt, depth units, background work and coverage warnings. On narrow screens, warnings and progress take priority.

Tap the row or press **F10** to see the full report. Repeat to advance through longer reports and close the last page. Press **Esc** to collapse the report at any time.

**Ctrl+S** hides or restores the row for this session. The [chart piano](../README.md#chart-piano) moves down when you hide the row. **F7** and **F8** still show the editor and any input errors. Snapshots and batch renders omit the status bar.

### Overlapping charts and objects

The [chart piano](../README.md#chart-piano) shows charts at the center, including sheets underneath the top chart. Hold or hover over a key to preview its footprint. A gold border marks the choice or preview. When a key reads **Unavailable**, BBN keeps your choice while showing available coverage. Zooming manually, pressing **Home** or leaving the chosen chart returns to automatic selection and preserves individual exclusions.

Tap or click a vector object to highlight it and see its attributes, edition and updates. Press **A** or tap **More** for additional records. Start with `--touch-crosshair` or press **C** to inspect with a fixed center target. Pan the object under the target and press **Enter** or tap **Inspect**. Use **Next** or **Tab** to cycle objects. Adjust the selection radius with `--pick-tolerance` in logical pixels.

The details panel also displays supporting text from the selected ENC, including national-language notes. Use **Back** and **More** to read longer notes. Missing, ambiguous or truncated text is flagged. A sounding may have several matching source coordinates. In that case the viewer retains the plotted depth and reports the ambiguity.

### Man overboard

> The mark is where the boat was, not where the person is now. Wind and current move them, so keep somebody watching. The line back ignores land, depth and hazards.

The red **MOB** button, with a person in the water on it, is at the lower left of the chart in every window, or beside a panel that is open there. The menu **☰** covers it and has a **Man overboard** tile instead. Tap the button once, or hold it for a second like on other plotters. **Ctrl+Space** and **Pause** do the same from the keyboard, under every menu and panel.

The mark is the boat's position when your finger came down, not when it lifted. If you touched the button by accident, slide off it and lift within that second. After that, use **End**.

The viewer closes whatever covers the chart, turns off **Follow vessel** and brings the boat and the mark into view. It keeps both there until you move the chart. The panel shows:

- The time since the press, and its UTC time.
- The distance and the true bearing back to the mark.
- Which way to turn, and how far. This needs a heading, or a course at more than 1 knot.
- The position of the mark in degrees and minutes, to read out on the radio.

**Show** brings the boat and the mark back into view. **Move mark** lets you tap a better place on the chart. **End** removes the mark after you confirm. Pressing the button's keys again only shows the mark, so a second press cannot move it. **Esc** asks to end instead of closing the viewer. The mark is saved at once and returns when you restart the viewer.

The mark depends on what the GPS knows:

| Position | Mark |
| --- | --- |
| Current | The boat's position. |
| Lost or old, up to two minutes | The last position, with its age in yellow. |
| None, or older | None yet. The clock starts, and the next tap on the chart sets the mark. |

Distance and bearing disappear while the position is lost or old. The standalone viewer has no built-in GPS input. It gets positions from an [application that embeds it](navigation-api.md), and otherwise asks you to tap the chart.

Snapshots and batch renders omit the button and the mark.

### Measure distance

> The ruler ignores land, depth and hazards. Choose **Make route** to [check the measured path](#plan-a-route).

Tap the ruler button near the right edge, press **M** or choose **Measure distance** in Layers. Two points appear in view. Drag the round grip beside each point to move it. The small ring marks the exact position, and the grip keeps your finger off it. Points stay fixed to the chart while you pan and zoom.

The line follows the shortest path on the WGS84 ellipsoid, so it curves on wide charts. It crosses land and the 180° meridian without going around. The panel shows:

- The distance in nautical miles, or in whole metres below 0.1 NM.
- The true bearing at the start and on arrival.
- **Constant heading**, the extra distance along a line of constant true bearing. It appears when that adds more than 1%.

**Add** appends a point, up to 32. The panel then shows the total and the leg that ends at the point you touched last. **Undo** removes the last point and **Clear** starts again with two. **Close**, **M** or **Esc** hides the tool. Reopening it brings the points back if any of them is in view. Otherwise it discards them and places two new ones. Snapshots and batch renders omit the measurement.

![Two legs measured on the NOAA chart of the approach to New York Harbor](measure-distance/harbor.png)

![New York to Lisbon, and California to Japan on world charts centered on Greenwich and on either side of the Pacific](measure-distance/passages.png)

![Night palette, a tilted chart and a window 320 pixels wide](measure-distance/views.png)

## Plan a route

Open **Routes** from the menu **☰** or press **Ctrl+Alt+Q**. The first time, tap the chart right away.

1. **Draw.** Each tap adds a point: A, B, C. Drag the chart to pan. **Add at center** places a point exactly and **Ownship** starts from your position. Tap the last point again, **✓** or **Enter** to finish. Each leg follows the same shortest WGS84 path as the ruler. On a wide view this can be a curve.
2. **Convert.** **Auto route** turns the plain legs into a passage around land and shallow water, through all your points. Your own line stays visible underneath. **Use route** accepts the proposal and the back arrow keeps your line. **Compare** requests alternatives. **Check** tests the route as drawn, and **Show issue** centers a reported problem. If the route starts or ends in a marina without enough charted depth, **Move to water** takes that point to the nearest usable water and calculates again. **Cautions** lists the charted rules and notes along the route, e.g. a no-wake zone or a security zone. **Next** also turns the page of a long note. Read them before you go. A passage of 100 NM through a busy harbor can take a minute or more. An orange line has not been checked and a red one has a conflict.
3. **Go.** **Start guidance** appears once a route is checked and there is a [position](navigation-api.md).

The first check asks for your boat. Choose its type and enter the **Length**. Beam, draft, air draft, speed and margins are then filled in as estimates, marked **≈**. **Compare them with your boat's papers, above all the draft and the height of the mast.** Tap a value to change it, in metres or feet. **Clearance** has the safety margins. Details from the [setup](setup.md) are used if you entered them there. The calculation continues after **Save**. See [vessel profiles](routing/vessel-profiles.md).

**New** always begins with an empty route. The previous one moves to **Saved** under its name, or the date if it had none. To change a route, drag a point, or tap it for **Delete** and its name. Tap a leg and choose **Insert** to add a point there. **More** has the list of points, marks, reverse and [GPX](routing.md#storage-viewer-and-guidance). To start with a measurement, choose **Make route** in the ruler. Moving a generated turn makes it a required stop and clears the previous assessment.

**Start guidance** requires a current assessment and a usable position feed. Under **Boat → Clearance**, set **XTE ±** to the cross-track error you accept. The boat must stay within this distance of the leg. The route check covers the extra width. On the command line use `--cross-track-limit`. Editing a draft leaves the active route unchanged. A lost fix removes live estimates. The planned arrival remains labeled.

See [editor screenshots](routing/route-editor/implementation.md), [keyboard shortcuts](routing.md#additional-viewer-shortcuts) and [routing limitations](routing/limitations.md). A validated candidate is a planning aid and cannot guarantee safe passage.

## Find places on the chart

Open **☰ → Search** or press **Ctrl+F**. The search covers every prepared chart and installed pack, also the ones out of sight, and needs no connection.

1. **By type.** Tap **Marinas**, **Anchorages**, **Fuel**, **Bridges** or another picture. The chart moves to the nearest ones, marks all that were found and lists them beside the chart, or below it on a phone.
2. **By name.** Tap the field and type the beginning of one or more words, for example `cast isl` for Castle Island. Accents and capitals do not matter. The list follows while you type. Tap an entry to go there.

![Marinas around Boston marked on a NOAA chart, with their distances and bearings in a list](object-search/chart.png)

- Tap a row to point it out on the chart, or a mark on the chart to find its row. Tap the row again for a closer look, or tap the marked place itself to [inspect](#overlapping-charts-and-objects) the charted object.
- **2 NM**, **10 NM** and **50 NM** limit the distance. It counts from the boat, if it is in view, or else from the center of the chart. The first page and the button beside the distances change that. Bearings are true. Distances are straight lines that ignore land and depth, so they are not a route.
- **‹** folds the list to a card, which steps through the objects and keeps the distance from the boat up to date. The list also makes room for the ruler, a route or another panel by itself. In the route editor a tap on a mark adds a point there.
- **✕** or **Esc** removes the marks.

The nearest 120 objects are listed. Details come from the chart, such as the lowest charted clearance of a bridge, the light of a lighthouse or the services of a harbor. Clearances and depths are rounded down. An object that several charts show is listed once.

**What is missing here may still exist.** Charts differ in what they record. The NOAA charts of the San Juan Islands, for example, contain no marina. [OpenSeaMap packs](openseamap.md) add marinas, fuel and moorings that the community has mapped.

![The first page, a list of bridges and a search by name on a phone](object-search/phone.png)

![Anchorages near the boat at night](object-search/night.png)

## Search chart objects

The default search index is `features.sqlite` in the cache. Use `--feature-db` to make a separate index. Search works independently of the viewer, even for objects hidden at the current scale.

```sh
chartplotter --cell US5BOSCD --prepare-only --feature-db boston.sqlite
chart-query boston.sqlite search 'Boston Harbor'
chart-query boston.sqlite nearby -71.04 42.35 10 AnchorageArea
chart-query boston.sqlite point -71.04 42.35
chart-query boston.sqlite nearest -71.04 42.35 1 --type WRECKS
chart-query boston.sqlite polyline -71.05,42.35 -71.02,42.36
chart-query boston.sqlite polygon -71.06,42.34 -71.02,42.34 -71.02,42.37 -71.06,42.37
chart-query boston.sqlite corridor 0.1 -71.05,42.35 -71.02,42.36 --shallow-metres 4 --all-pages
```

Enter longitude first. The nearby and nearest radii are in nautical miles. A corridor width applies on **each side** of the route. Filters accept S-101 feature classes and S-57 acronyms. Use `--all-pages` to continue through bounded results.

To include supporting text in a geographic query, add `--text`. If the database is outside the cache, specify the chart cache separately.

```sh
chart-query boston.sqlite point -71.04 42.35 --text --cache-dir "${XDG_CACHE_HOME:-$HOME/.cache}/chartplotter"
```

Check coverage, completeness, datums and units in the results. A query can miss data because of chart coverage or processing limits. **An empty match list gives no assurance of navigability.**

## Basemap

The online viewer automatically downloads and prepares the worldwide OpenStreetMap coastline in order from Low through Medium, High and Full. Chart downloads take priority. You can keep navigating on the bundled [Natural Earth coastline](https://github.com/nvkelso/natural-earth-vector/blob/v5.1.2/geojson/ne_50m_land.geojson) or an earlier level. Each completed level becomes available immediately, even if the view stays still. World views target Low. BBN switches to Medium around 1:50,000,000, High around 1:2,000,000 and Full around 1:100,000. A 15% margin limits switching near each boundary. Low is the minimum prepared level. If no usable shoreline mesh is available, the bundled Natural Earth coastline remains visible.

For offline relief use `chartplotter --download-pack world-shapes --with-3d` or select `world-3d` by itself. Both worldwide packs follow the same four scale bands. See [prepared packs](packs.md) for release availability.

The initial transfer can take hundreds of MB and the installed sources and meshes need several GB outside the chart cache quota. BBN reuses completed levels and resumes interrupted transfers when the server supports it. On a metered connection, use `--no-basemap-auto-download` to keep cached basemaps while other charts stay online. `--offline`, snapshots and fixed-frame runs skip the automatic installation.

Use these commands to prepare a specific level in advance, check installed levels or refresh the sources manually.

```sh
chartplotter --install-basemap high
chartplotter --basemap-status
chartplotter --install-basemap all
chartplotter --install-basemap all --refresh
```

To reuse OpenCPN shapefiles, keep the `.shx`, `.dbf` and WGS 84 `.prj` companions beside each `.shp` file. BBN recognizes `basemap_low.shp`, `basemap_medium.shp`, `basemap_high.shp` and `basemap_full.shp`. Reserve `--wrap-basemap-antimeridian` for custom rings that intentionally cross 180° by the shorter longitude path.

```sh
chartplotter --offline --import-basemap /path/to/basemap_shp
chartplotter --offline --prepare-basemap --prepare-jobs 8
chartplotter --offline --basemap-only --view=-74.19,40.52,-73.83,40.84
```

Use `--no-basemap` to return to the bundled coastline. Inland coverage varies. The basemap can omit lagoons or small islands. Treat all basemap water as unknown depth. Map data © [OpenStreetMap contributors](https://www.openstreetmap.org/copyright), [ODbL 1.0](https://opendatacommons.org/licenses/odbl/1-0/).

## Relief

Use **Shift+L** to adjust land and seabed exaggeration, lighting, opacity and detail. In automatic mode, tilting above 60° shows terrain under chart overlays. `--relief-mode shaded` gives a planar view, `--relief-mode 3d` keeps opaque chart colors and `--relief-mode exploration` exposes the surface beneath the symbols. Use `--relief-nautical off` to hide nautical overlays.

Over the seabed, in automatic and exploration modes, the chart keeps only geographic names, buoys and lighthouses. Contours, area boundaries, soundings and other symbols would float at sea level, so they are hidden. Each floating buoy hangs from a short chain that reaches the seabed below it. Nearer terrain hides the lower part of a chain. Buoys appear at 4 m per pixel or closer. Lighthouses appear at every scale where their chart shows them. The **Buoys and lighthouses** and **Geographic labels** switches under **3D relief**, or `--relief-aids off` and `--relief-labels off`, hide them. `--relief-mode 3d` keeps the full chart portrayal, including the safety contour.

```sh
chartplotter --area=-70.995,42.327,-70.975,42.342 --rotation 300 --tilt 70
```

![Buoys on chains over the President Roads seabed in Boston Harbor, with geographic names and no contours](terrain-views/boston-buoys.png)

Light comes from the northwest (315°) at 20° above the horizon by default. With north up, this lights the terrain from the upper left. Use `--relief-light-azimuth` and `--relief-light-elevation` to change the angles at startup.

In online mode the viewer downloads regional terrain and bathymetry from enabled providers for the current view and prefetch area. The current view takes priority. Requests continue after you pan, lower the tilt or hide the relief layer. Cached regional rasters are prepared on startup and as new files arrive, including during offline use. The basemap level is independent of these downloads.

With [regional 3D packs](terrain-architecture.md#regional-chart-depths-in-pack-v5), the viewer reads original geometry through the matching vector pack’s depth index. Where those references are unavailable, it can reuse the finest covering `world-3d` tile.

For locally prepared charts, active NOAA approach, harbor and berthing cells can refine the coarse worldwide seabed at close range. This requires the local feature index. Detailed coastal grids retain priority. Use chart soundings for depths. The interpolated surface is a visual estimate.

`--no-relief-auto-download` allows chart downloads while keeping regional terrain offline. `--no-relief` disables terrain, background acquisition and preparation and caps tilt at the configured threshold. Use `--offline` to stop all downloads, or `--packs-only` to stop all except [packs](packs.md#use-packs-only) and the IHO portrayal catalogue.

### Install relief data

The bundled [GEBCO grid](../assets/GEBCO-NOTICE.md) provides Medium detail offline at startup, with roughly 7.4 km spacing at the equator. Continental views use up to one extra terrain detail level. The full grid has 15 arc-second spacing and requires a 7.47 GB download. Choose the resolution you need. Repeat the download to resume it.

```sh
chartplotter --download-relief-world --relief-resolution medium
chartplotter --download-relief-world --relief-resolution full
chartplotter --relief-cache-status
```

For a smaller area, list [regional providers](world-relief-providers.md) and inspect their coverage first. Bounding boxes can cross the antimeridian when west exceeds east. Both `--download-relief-radius` and `--relief-radius` take longitude, latitude and nautical miles.

```sh
chartplotter --list-relief-providers
chartplotter --relief-provider-info gebco
chartplotter --download-relief-bbox=-74.1,40.5,-73.9,40.7 --relief-providers gebco
chartplotter --offline --prepare-cached-relief --prepare-jobs 8
chartplotter --offline --prepare-relief --view=-74.1,40.5,-73.9,40.7
chartplotter --relief-cache-status
chartplotter --relief-cache-verify
```

Use `--offline --prepare-relief` without a view to prepare cached terrain in bulk. `--relief-cache-prune` with `--disk-cache-mib` trims prepared terrain while keeping source downloads. Elevations and colors are visual aids. [Charted depth and terrain datums](relief-datum-boundaries.md)

### World and island views

The [terrain gallery](../README.md#terrain-examples) uses the bundled GEBCO grid for the world and North Atlantic. The three closer views add regional data from [NOAA NCEI, ETOPO 2022](https://doi.org/10.25921/fd45-gt74). For each of those views, run its download command online first. Append `--snapshot view.png` to a viewing command to save a screenshot.

```sh
# World overview
chartplotter --offline --basemap-only --relief-mode exploration --size 1200x675 \
  --view=-179,-67,179,67 --tilt 50

# North Atlantic
chartplotter --offline --basemap-only --relief-mode exploration --size 1200x675 \
  --view=-78,0,-7,49 --tilt 65

# Andes and the Peru–Chile Trench
chartplotter --relief-providers etopo --download-relief-bbox=-95,-40,-50,0
chartplotter --offline --basemap-only --relief-providers etopo --relief-mode exploration --size 1200x675 \
  --view=-90,-36,-55,-10 --tilt 65

# Puerto Rico and the Virgin Islands
chartplotter --relief-providers etopo --download-relief-bbox=-71,15,-60,24
chartplotter --offline --basemap-only --relief-providers etopo --relief-mode exploration --size 1200x675 \
  --view=-69,16,-62,21 --tilt 65

# Island of Hawaiʻi
chartplotter --relief-providers etopo --download-relief-bbox=-157.2,18.5,-153.8,21.4
chartplotter --offline --basemap-only --relief-providers etopo --relief-mode exploration --size 1200x675 \
  --view=-156.4,18.8,-154.45,20.3 --tilt 65
```

[Himalayas and western Pacific](terrain-large-area-previews.jpg) · [Hawaiʻi with regional ETOPO data](world-relief-hawaii.png)

### Harbor and river views

To recreate the [harbor gallery](../README.md#harbor-and-river-charts), use this New York command and replace its last line with another location from the table. Allow downloads on the first run. Use `--layer all` to restore chart overlays or `--layer nautical` for charts alone.

```sh
chartplotter --portrayal native --size 1200x800 --prefetch-nm 0 \
  --layer relief \
  --relief-providers noaa-crm --relief-lod-error 1 \
  --area=-74.07,40.55,-73.99,40.62 --rotation 340 --tilt 76
```

| Location | Camera options |
| --- | --- |
| Boston Harbor | `--area=-71.03,42.30,-70.94,42.36 --rotation 300 --tilt 76` |
| Bar Harbor | `--area=-68.24,44.36,-68.16,44.42 --rotation 0 --tilt 72` |
| Hudson Highlands | `--area=-74.02,41.36,-73.92,41.44 --rotation 0 --tilt 72` |
| Port of Albany | `--area=-73.789,42.603,-73.72,42.67 --rotation 0 --tilt 72` |

An inland river can sit above sea level. Its visible outline depends on chart coverage and terrain resolution. The color does not indicate a measured depth. These views use the [NOAA Coastal Relief Model](https://doi.org/10.25921/5ZN5-KN44) over the [GEBCO 2026 grid](../assets/GEBCO-NOTICE.md).

## Resource limits

**Relief CPU · 16** means 16 relief tiles are waiting for memory. The viewer keeps coarser terrain and retries. Run `chartplotter --profile` and look for `Relief memory` to see separate counts for height tiles and regional downloads.

On Raspberry Pi, CPU and GPU share physical memory. Try `--prefetch-nm 0 --prepare-jobs 2` to limit concurrent work. Keep the cache to avoid repeating downloads. **F9** reports current resource usage and chart visibility.

| Option | Effect |
| --- | --- |
| `--msaa 1\|2\|4` | Limit multisampling. Automatic mode uses up to four samples for charts and one for steep relief. |
| `--gpu-cache-mib MIB` | Set the GPU geometry cache target. The default is 128 MiB. |
| `--chart-cache-mib MIB` | Budget memory for decoded charts. The default is one eighth of physical memory, limited to 64–1,024 MiB. |
| `--prepare-memory-mib MIB` | Limit memory for concurrent preparation. Small budgets can defer work on dense charts. |
| `--managed-cpu-mib MIB` | Set the total managed CPU memory budget for charts and preparation. |
| `--gpu-memory-mib MIB` | Set the total managed Vulkan memory budget. |
| `--disk-cache-mib MIB` | Set a quota for disposable chart meshes and raster tiles. The default is 2,048 MiB. Downloads and installed data can use additional space. |
| `--present fifo\|mailbox` | Show frames in order (default) or the newest available frame at each refresh on supported displays. |
| `--download-jobs COUNT` | Download 1–8 chart packages in parallel. The default is 4. |
| `--feature-writers COUNT` | Limit simultaneous feature inserts per store to 1–8. New default caches use four geographic shards on all platforms. Keep `features.sqlite` and its four siblings `features.sqlite.part-0.sqlite` through `features.sqlite.part-3.sqlite` together. Existing databases retain their stored layout. By default each shard can write independently. The limit leaves the cache layout and preparation worker count unchanged. |
| `--prepare-jobs COUNT` | Use 1–64 preparation workers for headless jobs, or reduce concurrency in the viewer. Available memory can limit simultaneous jobs. |
| `--prefetch-nm RADIUS` | Set the nearby download radius in nautical miles. The default is 200. Use 0 to disable read-ahead. |

### Measuring cached chart preparation

Run `chartplotter --offline --prepare-cached --prepare-jobs 4 --feature-writers 2 --profile` after downloading charts. The ENC stages line includes the peak number of simultaneous feature writes and the time spent acquiring writer slots. Timings are summed across workers and can overlap. File and directory sync counts cover application cache operations. SQLite manages its own synchronization. Linux write_bytes reports process storage accounting during the ENC phase.

During a long run, `ENC live` reports cumulative measurements every 15 seconds, even when publication is waiting for a group. Each stage shows completed calls, calls still running and summed milliseconds in completed calls. Check `mesh` for work inside a group, `file-sync` and `directory-sync` for filesystem waits, and `feature-commit` for SQLite commits. The `ready` counter counts cells after publication. Up to 192 OSea cells can appear together.

On Linux 5.8 or later, bulk ENC imports of new cells build new generations in a private directory. A single `syncfs` call per group flushes the filesystem containing the cache, which can also include unrelated writes. The importer renames the durable bundles, synchronizes the directories, commits feature transactions, then activates the inventory. When the feature database already exists, feature commits skip their own WAL sync and the same `syncfs` call makes them durable. The profiler reports this filesystem wait as `group-sync`. Existing generations, installed cells and other platforms retain per-file synchronization.

For a cold comparison, use a fresh cache with the same downloaded charts for each run. Running the command again checks already prepared charts. The regional benchmark script creates an isolated cache for each invocation.

```sh
FEATURE_WRITERS=2 PREPARE_JOBS=4 bash tools/storage/regional-preparation.sh build/chartplotter osea-japan-full
```

## Simulated passage

`--overlay-demo` replaces the GPS with a simulated boat. It sails from Juan de Fuca Strait across the shipping lanes to Friday Harbor at 30 times real speed, meets six other vessels and then starts over.

| With NOAA charts installed | Without charts |
| --- | --- |
| [![Simulated boat with range rings on its route to Friday Harbor over a NOAA chart, with names, speeds and course lines of the other vessels](images/overlay-demo-charts.png)](images/overlay-demo-charts.png) | [![The same passage over the bundled coastline](images/overlay-demo.png)](images/overlay-demo.png) |

All controls of the viewer work. Press **Space** to follow the boat. The route, past track, targets and range rings use S-101 colors. The demo shows the installed charts and basemap of this area, or the bundled coastline without them, and stays offline unless you add `--online` or `--packs-only`. It does not change the saved view, your routes or a man overboard mark.

## Snapshots and PDFs

`--snapshot` saves a PNG of the fitted chart once loading finishes and exits. Use an explicit `--size` and `--view` to return to the same frame. Add `--grid off` for a picture without the [coordinate grid](navigation-overlays.md#coordinate-grid), or `--grid-frame off` to leave out only its frame. A picture of the [simulated passage](#simulated-passage) always shows the same moment.

```sh
chartplotter --cell US1GLBCF --portrayal native --size 1600x1000 --snapshot US1GLBCF.png
chartplotter --overlay-demo --rotation 32 --tilt 72 --frames 6 --snapshot demo.png
```

Use `xvfb-run -a` for viewer snapshots without a desktop. `chart-pdf` runs without a display. It exports one S-57 chart with vector symbols and text, or the full IHO ECDIS Chart 1 when you omit the source.

```sh
chart-pdf --pdf chart-1.pdf
chart-pdf --list-panels
chart-pdf --panel AA5C1HIO --pdf depths-and-currents.pdf
chart-pdf --cell US5BOSCD --pdf-layout paper --pdf boston-paper.pdf
chart-pdf --pdf-layout furniture-reference --pdf compass-and-datums.pdf
chart-pdf --offline --enc /path/to/US5NYCBG.zip --pdf-layout paper --pdf new-york.pdf
```

For offline export, prepare the portrayal catalogue and use a local `.000` or single-cell ZIP with `--enc`. For a remote chart, run `chart-pdf --cell US5BOSCD --prepare-only` while online before using `--offline`. The viewer and exporter share the portrayal catalogue. The exporter keeps its own downloaded chart sources. Use `--url` for a single-cell HTTPS ZIP.

Use `--pdf-scale N` for a 1:N plot. Every chart has latitude and longitude lines inside a frame with alternating degree or minute bars. Unless the page is very short, it also has a metric scale at 1:50,000 or larger. Add `--pdf-grid off` to leave them out. The paper layout adds a compass rose, datum notes and depth conversions. **Use `--pdf-layout paper` with `--pdf-tables`, `--pdf-tide-stations` or `--pdf-magnetic-point`.** When a chart supplies several magnetic observations, `--pdf-magnetic-point LAT,LON` selects the nearest one. This option takes **latitude first**.

Add `--pdf-tables` to include charted tidal streams, services and caution notes. To supply extra tide station levels, use `--pdf-tide-stations stations.csv` with a UTF-8 header of `station,latitude,longitude,datum,units,mhhw,mhw,mlw`. Use signed coordinates, `m` or `ft` units and blank fields for missing heights. The release examples use illustrative station data.

### Preview a GPX route

In a build with chart queries, [save and activate a routing profile](routing/vessel-profiles.md) first. The snapshot uses the active profile or a saved profile named `default`. It reads a GPX route of up to 8 MiB and validates the points against local chart data. If the check finds no verified passage, the image shows **UNVERIFIED GPX** with the reason. A successful PNG export alone does not establish validation.

Choose a view covering the route and a separate output file.

```sh
chartplotter --offline --view=-74.1,40.5,-73.9,40.8 \
  --snapshot-route harbor.gpx --snapshot harbor.png
```

### Download reference plots

| Download | Contents |
| --- | --- |
| [S-57 Chart 1 composite](https://github.com/bareboat-necessities/bbn-chartplotter/releases/download/chart-pdfs/s57-chart-1.pdf) | All 14 cells on one sheet. |
| [ECDIS Chart 1 plot booklet](https://github.com/bareboat-necessities/bbn-chartplotter/releases/download/chart-pdfs/ecdis-chart-1.pdf) | The 14 numbered reference plots, the buoyage-directions detail, and the Day, Dusk, and Night colour tests. |
| [Compass rose and datum examples](https://github.com/bareboat-necessities/bbn-chartplotter/releases/download/chart-pdfs/chart-no-1-furniture.pdf) | A NOAA B70/H20 reference sheet and a paper-layout chart using encoded S-57 data. |
| [Paper chart additions](https://github.com/bareboat-necessities/bbn-chartplotter/releases/download/chart-pdfs/chart-no-1-paper-additions.pdf) | Geographic border and scale, magnetic variation lines, tide tables, marina services and caution notes. |
| [ENC portrayal additions](https://github.com/bareboat-necessities/bbn-chartplotter/releases/download/chart-pdfs/chart-no-1-enc-additions.pdf) | Depth and seabed quality, grouped sector lights, fog and virtual AIS aids, and IALA A/B lateral marks. |
| [Individual PDF plots and manifest](https://github.com/bareboat-necessities/bbn-chartplotter/releases/download/chart-pdfs/chart-1-pdfs.zip) | Individual ECDIS plots, the composite and both additions booklets, plus source metadata and plot settings. |

[Return to the chart gallery](../README.md#charts-and-examples)

## Local weather forecasts

Choose **Weather** in the touch menu or press **F4**. Choose **Open** to browse files or enter a local path. Use **Fit** to move to the forecast region. Tap the field or model run to cycle through the available choices. Use the time bar to scrub and the triangle to collapse the controls. **Layers → Weather** hides the forecast and pauses playback. See [weather fields, units, playback and examples](weather.md).
