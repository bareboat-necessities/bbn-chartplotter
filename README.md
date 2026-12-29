# BBN Chartplotter

Explore electronic navigational charts (ENCs), BSB/KAP raster charts and 3D terrain on Debian 13, a 64-bit Raspberry Pi 4 or 5, or Windows x64. The Vulkan viewer lets you measure distances, plan routes and check them against charts stored on your device.

**Use current official charts and approved equipment for navigation.** Terrain shading and community maps cannot establish water depth. A route check cannot guarantee safe passage.

[Install](#install-and-run) · [Setup](#first-launch) · [Routes](#plan-a-route) · [Chart gallery](#charts-and-examples) · [Offline use](#prepare-an-area-for-offline-use) · [Controls](#viewer-controls) · [Terrain](#terrain-examples) · [C++ SDK](#embed-the-chart-engine) · [User guide](docs/user-guide.md)

[![Two legs measured on a NOAA chart at the entrance to New York Harbor, with bearings and total distance in the ruler panel](docs/measure-distance/harbor.png)](docs/measure-distance/harbor.png)

*Approach to New York Harbor.* Press **M** to [measure distance](docs/user-guide.md#measure-distance). Drag the round grips to move the endpoints and choose **Add** for another leg. The ruler ignores land, depth and hazards.

## Install and run

### Debian 13 and Raspberry Pi

Download the [latest Debian Trixie package](https://github.com/bareboat-necessities/bbn-chartplotter/releases/latest) for `amd64` or `arm64`. In the download directory, run the following commands from an X11 or Wayland desktop.

```sh
sudo apt install ./bbn-chartplotter_*_$(dpkg --print-architecture).deb
chartplotter
```

On a Raspberry Pi, run `vulkaninfo --summary` to check for the [Broadcom V3DV driver](https://docs.mesa3d.org/drivers/v3d.html). [Build from source](docs/development.md#build-on-debian-13-trixie)

### Windows x64 (portable ZIP)

On Windows 10 or 11 x64, install a current Vulkan graphics driver. Download the `bbn-chartplotter-windows-amd64` artifact from a successful [Windows build](https://github.com/bareboat-necessities/bbn-chartplotter/actions/workflows/windows.yml). Extract the ZIP to a writable folder, keep its directories together and run `bin\chartplotter.exe`. The package also includes `chart-pdf.exe` and `chart-query.exe`.

The default cache is `%LOCALAPPDATA%\bbn-chartplotter\cache`. If Windows limits path lengths, choose a short path such as `--cache-dir C:\bbn-cache`. [Build on Windows](docs/development.md#build-on-windows-x64)

### First launch

1. Choose a language and depth units in [Setup](docs/setup.md). Enter the boat dimensions you know and leave unknown values blank.
2. Install the required world basemap. Select a region and add detailed [chart packs](docs/packs.md) for your waters. The basemap alone lacks nautical detail.
3. Choose a starting view and tap **Start Chartplotter**. Drag to pan, pinch or scroll to zoom, and tap an object to inspect it.

| Enter boat dimensions | Choose chart packs |
| --- | --- |
| [![My boat showing length, beam, draft and air draft on a motor yacht](docs/images/setup/boat.png)](docs/images/setup/boat.png) | [![European chart packs selected on the coverage map and in the list](docs/images/setup/selection.png)](docs/images/setup/selection.png) |

Press **F6** to revisit Setup or **Ctrl+K** to manage packs. To try the viewer without downloading charts, run `chartplotter --overlay-demo`. It sails a [simulated boat](docs/user-guide.md#simulated-passage) through traffic to Friday Harbor.

New profiles start in **packs-only** mode. You can [override the saved mode](docs/user-guide.md#first-launch-and-network-access) for one session.

| Start the viewer | Network access |
| --- | --- |
| `chartplotter --packs-only` | Browse installed and cached data. Open the catalogue to download packs explicitly. |
| `chartplotter --online` | Fetch missing charts and relief as you pan and zoom. |
| `chartplotter --offline` | Use local data only. You can [import packs from USB](docs/packs.md#usb-and-offline-use). |

## Plan a route

Open **☰ → Routes** or press **Ctrl+Alt+Q**. Tap the chart to add points, then press **Enter** or tap **✓**. To start from a measurement, choose **Make route** in the ruler.

- **Check** tests the path you drew against indexed vector charts. **Show issue** centers the chart on a reported problem.
- **Auto route** proposes a path through your stops. Review the clearance and distance before selecting **Use route**. Starting guidance is a separate step and requires a current check and a usable position feed.

Verify the [vessel dimensions and clearance margins](docs/routing/vessel-profiles.md) before relying on a check. Values marked **≈** are estimates. Pay particular attention to draft and air draft.

On this NOAA chart of Chicago, the original leg passes too close to a wreck with 7.6 m of water above it. The proposed detour leaves the original line visible for comparison.

| Chicago Harbor · Original leg | Proposed detour |
| --- | --- |
| [![Orange leg from A to B passing close to a wreck marked 7.6 m on the NOAA chart](docs/routing/route-editor/captures/chart-leg.png)](docs/routing/route-editor/captures/chart-leg.png) | [![Magenta route around the wreck with the original leg still visible underneath](docs/routing/route-editor/captures/chart-proposal.png)](docs/routing/route-editor/captures/chart-proposal.png) |

[Route editor](docs/user-guide.md#plan-a-route) · [Offline planning and GPX validation](docs/routing.md) · [Routing limitations](docs/routing/limitations.md) · [Regional chart tests](docs/routing/regional-validation.md)

## Charts and examples

[NOAA ENC](#noaa-enc) · [Brasil](#brasil) · [Perú](#perú) · [USA inland](#inland-enc-in-the-usa) · [Germany inland](#inland-enc-in-germany) · [OSEA](#openseamap-community-tiles) · [CM93](#cm93-files)

The online examples can download data. If you already have the charts, replace `--online` with `--offline`.

Press **Shift+L** to open **Layers**, select providers and choose **Apply**. On the command line, `--chart-provider` replaces the defaults. Repeat it to combine sources. Both `--area` and `--view` take **west, south, east, north** in decimal degrees. Use `--view` to frame the box without a margin.

### NOAA ENC

NOAA vector charts are on by default. Open New York Harbor by area, Boston by cell ID, or a local S-57 exchange set. BBN also opens local [S-101 charts](docs/user-guide.md#s-101-charts).

```sh
chartplotter --online --area=-74.04,40.68,-73.99,40.71
chartplotter --online --cell US5BOSCD
chartplotter /path/to/NOAA-charts.zip
```

Compare **New York Harbor** in BBN's native view on the left with the [NOAA ENC Viewer](https://nauticalcharts.noaa.gov/data/gis-data-and-services.html#enc-display-services) on the right. Switch on **NOAA online tiles** in Layers to see NOAA's image over the chart.

![New York Harbor, native Vulkan and NOAA ENC Viewer](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/noaa/new-york-harbor-comparison.png)

<details>
<summary>Boston Outer Harbor and the Golden Gate</summary>

![Boston Outer Harbor, native Vulkan and NOAA ENC Viewer](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/noaa/boston-outer-harbor-comparison.png)

![Golden Gate, native Vulkan and NOAA ENC Viewer](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/noaa/golden-gate-comparison.png)

</details>

[Local cells, updates and NOAA imagery](docs/user-guide.md#local-charts-and-updates) · [NOAA chart downloads](https://charts.noaa.gov/ENCs/ENCs.shtml) · [ENC User Agreement](https://charts.noaa.gov/ENCs/ENC_Agreement.shtml)

### Brasil

Open chart 1712 for the port of Santos or chart 1501 for Baía de Guanabara. BBN uses installed sheets first and fetches missing coverage from the [OpenCPN Brasil RNC snapshot](https://github.com/chartcatalogs/br_rnc_archive/releases/tag/2025-11-13).

```sh
chartplotter --online --chart-provider brasil --chart-cell brasil:1712 --view=-46.36,-23.966,-46.27,-23.91
chartplotter --online --chart-provider brasil --chart-cell brasil:1501 --view=-43.21,-22.94,-43.10,-22.87
```

Check the edition and notices on each sheet. `--refresh` stays on the same snapshot. To install newer BSB/KAP files, run `chartplotter --import-brazil-raster /path/to/BRASIL`.

### Perú

The **Peru raster** layer combines [DIHIDRONAV](https://www.dhn.mil.pe/portal/cartas-raster) coastal and port charts with [SEHINAV](https://www.dhn.mil.pe/sehinav/index.php?seccion=carta_bsb) sheets of the Amazon and Ucayali. Zoom in on the teal outlines to see individual sheets. **SEHINAV river rasters are for reference only. Use official paper charts for navigation.**

```sh
chartplotter --online --chart-provider peru --chart-cell peru:2235 --view=-77.175,-12.062,-77.137,-12.038
chartplotter --online --chart-provider peru --chart-cell peru:4101-06 --view=-73.29,-3.76,-73.18,-3.68
chartplotter --online --chart-provider peru --prefetch-nm 0 --view=-73.85,-10.70,-73.76,-10.63
```

For both Brasil and Perú, press **O** to compare filtered lettering and symbols with the original sheet. Press it again to return. Printed depths are part of the image. Object and depth queries require vector data. [Prepare raster sheets offline](docs/user-guide.md#raster-sheets) · [Provider terms](docs/chart-provider-access.md#brazil-and-peru-raster-charts)

### Inland ENC in the USA

**US inland (USACE)** is on by default alongside NOAA. In online mode the viewer starts caching inland packages at country and regional zooms. Blue waterway lines appear as packages arrive. Zoom in for detailed charts. The comparison shows the Allegheny River near Harmar in BBN on the left and [USACE IENCCloud](https://doi.org/10.21949/1528017) on the right.

```sh
chartplotter --online --chart-provider usace --view=-79.86056,40.52394,-79.82284,40.54306
```

![Allegheny River near Harmar, native Vulkan and USACE IENCCloud GIS map](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/inland/usace/allegheny-harmar-comparison.png)

<details>
<summary>Monongahela River at Braddock</summary>

```sh
chartplotter --online --chart-provider usace --view=-79.88117,40.38379,-79.84883,40.40021
```

![Monongahela River at Braddock, native Vulkan and USACE IENCCloud GIS map](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/inland/usace/monongahela-braddock-comparison.png)

</details>

Reference imagery courtesy of USACE, US Army Geospatial Center, US Coast Guard and IIC Technologies.

### Inland ENC in Germany

Zoom to Germany to start caching ELWIS waterway packages in the background. At country scale, blue lines trace the charted waterways over OpenSeaMap as the packages arrive. Zoom in for detailed inland charts. Use `--prefetch-nm 0` to disable read-ahead. Compare the Lahn at Lahnstein in BBN (left) and the [WSV Inland ENC service](https://via.bund.de/wsv/ienc/wms?service=WMS&request=GetCapabilities) (right).

```sh
chartplotter --online --chart-provider elwis --view=7.59805,50.29752,7.65195,50.32047
```

![Lahn River at Lahnstein, native Vulkan and WSV Inland ENC WMS](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/inland/elwis/lahn-lahnstein-comparison.png)

<details>
<summary>Peene River at Anklam</summary>

```sh
chartplotter --online --chart-provider elwis --view=13.64427,53.84216,13.71973,53.87183
```

![Peene River at Anklam, native Vulkan and WSV Inland ENC WMS](https://raw.githubusercontent.com/bareboat-necessities/bbn-chartplotter/chart-comparisons/inland/elwis/peene-anklam-comparison.png)

</details>

WSV reference imagery is available under [Data Licence Germany Zero 2.0](https://www.govdata.de/dl-de/zero-2-0). BBN supports part of the Inland ENC profile. Queries can report incomplete coverage for both [USACE and ELWIS](docs/chart-provider-access.md).

### OpenSeaMap community tiles

**OSEA is for evaluation only. Do not use it for navigation.** Blue dashes mark incompletely surveyed water. Treat all community water as unknown depth, even where the pattern is absent.

Official vector charts take priority. OpenSeaMap fills gaps in [Europe, Australia and Japan](docs/openseamap.md) where community tiles are available. Select an image for the full-size chart.

| Helsinki, Finland | Amsterdam, Netherlands |
| --- | --- |
| [![Light sectors and buoys west of Suomenlinna](docs/openseamap/helsinki-suomenlinna.png)](docs/openseamap/helsinki-suomenlinna.png) | [![Marks on the IJ between Amsterdam Centraal and Sixhaven](docs/openseamap/amsterdam-ij.png)](docs/openseamap/amsterdam-ij.png) |
| **Venice, Italy** | **Palma, Mallorca, Spain** |
| [![San Giorgio Maggiore and the channels of the Venice lagoon](docs/openseamap/venice-san-giorgio.png)](docs/openseamap/venice-san-giorgio.png) | [![Breakwaters, lights and marinas at the entrance to Palma harbor](docs/openseamap/palma.png)](docs/openseamap/palma.png) |

Choose a view to open with only OpenSeaMap enabled.

```sh
# Helsinki
chartplotter --online --chart-provider openseamap --size 1200x800 --view=24.935,60.134,24.995,60.154
# Amsterdam
chartplotter --online --chart-provider openseamap --size 1200x800 --view=4.893,52.374,4.920,52.385
# Venice
chartplotter --online --chart-provider openseamap --size 1200x800 --view=12.328,45.421,12.356,45.434
# Palma
chartplotter --online --chart-provider openseamap --size 1200x800 --view=2.612,39.54,2.673,39.571
```

[Cache Helsinki offline](docs/user-guide.md#cache-european-openseamap-tiles) · [Coverage and zoom bands](docs/openseamap.md) · Maps and adapted database © [OpenStreetMap contributors](https://www.openstreetmap.org/copyright), [ODbL 1.0](https://opendatacommons.org/licenses/odbl/1-0/), with [OpenSeaMap](https://www.openseamap.org/) seamarks.

### CM93 files

BBN reads CM93 version 2 cells that you already have on disk. Import the folder with the scales and the dictionary files once while online, so that BBN can also download the IHO symbols. Then view the charts like any others. Leave out `--prepare-cached` to let the viewer prepare each cell when you first look at it.

```sh
chartplotter --import-cm93 /path/to/CM93v2 --prepare-cached
chartplotter --chart-provider cm93 --view=-74.2,40.4,-73.7,40.9
```

**CM93 data has not been updated for many years. Do not use it for navigation.** Official charts go first within a usage band. BBN never downloads CM93 cells. The reader is based on the CM93 support of [OpenCPN](https://opencpn.org) by David S. Register and the OpenCPN developers. [Import, scales and limits](docs/user-guide.md#cm93-files) · [Credits](src/legacy_cm93v2/NOTICE.md)

## Prepare an area for offline use

For ready-to-use charts, [install packs](docs/packs.md) and reopen the area with `--offline` to check coverage. To prepare a custom area from provider downloads, follow the New York example below.

While online, download charts and relief within 100 nautical miles of New York. Then prepare the IHO portrayal catalogue. Replace the coordinates with **longitude, latitude, radius in nautical miles** for another area.

```sh
chartplotter --download-radius -74.0060,40.7128,100
chartplotter --prepare-catalogue
```

Prepare the cached charts and terrain, then open the harbor offline. New caches use four SQLite feature shards on all platforms. The viewer and PDF generator default to four depth shades. Explicit `--depth-shades 4` reuses the default mesh. Use `--depth-shades 2` for two shades. The depth settings below are examples in metres. Use the same chart settings for preparation and viewing. For a different location, change the final `--area` box as well.

```sh
chartplotter --offline --prepare-jobs 8 --prepare-cached \
  --safety-depth 10 --safety-contour 10 --shallow-contour 2 --deep-contour 30 --depth-shades 4
chartplotter --offline --prepare-jobs 8 --prepare-relief
chartplotter --offline --area=-74.04,40.68,-73.99,40.71 \
  --safety-depth 10 --safety-contour 10 --shallow-contour 2 --deep-contour 30 --depth-shades 4
```

If you set `--cache-dir`, use it throughout. Test the area with `--offline` before leaving the network. NOAA area selection needs the cached NOAA catalog. If you have only an individual chart, open it by ID with `chartplotter --offline --cell US5NYCBG`.

Use `--refresh` online to check for updates. On a Raspberry Pi with limited memory, try `--prefetch-nm 0 --prepare-jobs 2` to reduce background work. [Cache and update options](docs/user-guide.md#prepare-for-offline-use)

### Download a whole chart collection

Choose one or more regional OSEA collections or all active NOAA US ENCs. You can combine the flags. Each download can take several gigabytes. Repeat the command to resume, then add `--offline` to [verify the cached collection](docs/user-guide.md#download-a-whole-chart-collection).

```sh
chartplotter --download-osea-europe
chartplotter --download-osea-australia
chartplotter --download-osea-japan
chartplotter --download-noaa-usa
```

## Viewer language

The viewer follows `LC_ALL`, `LC_MESSAGES`, then `LANG`. On Windows it also
checks the system UI language when these variables are unset. Unsupported
system languages fall back to English. Override the selection at startup
with `chartplotter --language es` or `chartplotter --language=pt-BR`.

Supported languages include English (`en`), Spanish (`es`), French (`fr`),
Russian (`ru`), German (`de`), Portuguese (`pt`), Italian (`it`), Dutch (`nl`),
Norwegian Bokmål (`nb` or `no`), Swedish (`sv`), Finnish (`fi`), Japanese (`ja`),
Korean (`ko`), Polish (`pl`), Ukrainian (`uk`), Turkish (`tr`), Arabic (`ar`),
Greek (`el`), Simplified Chinese (`zh`), Persian (`fa`), Serbian Cyrillic (`sr`),
Czech (`cs`), Romanian (`ro`) and Hungarian (`hu`).

The language setting covers viewer controls and common status messages.
Chart names and source records retain their original text. Command-line
help, technical diagnostics and some detailed notices remain in English.

## Viewer controls

| Action | Touch, mouse or keyboard |
| --- | --- |
| Pan and zoom | Drag or use arrows. Pinch, scroll or press `+` / `-`. |
| Rotate and tilt | Drag with three fingers or the right mouse button. Use `Q` / `E` to rotate and `W` / `S` to tilt. |
| Reset the view | `R` returns to level north-up. `Home` restores the starting view. |
| Inspect an object | Tap or click. Repeat or press `Tab` to cycle overlapping objects. `A` shows more. `Delete` clears the selection. |
| Inspect at the center | Press `C`, pan to the crosshair, then tap **Inspect** or **Next**. |
| [Find places](docs/user-guide.md#find-places-on-the-chart) | Open **Search** or press `Ctrl+F`. Tap marinas, anchorages, fuel or another type to mark the nearest ones on the chart, or type a name. |
| [Man overboard](docs/user-guide.md#man-overboard) | Tap the red **MOB** button, or press `Ctrl+Space` or `Pause`. It marks the boat's position at that moment and leads back to it. Without a position feed, tap the chart to set the mark. |
| [Measure distance](docs/user-guide.md#measure-distance) | Tap the ruler button or press `M`, then drag the round grips. The line ignores land, depth and hazards. It is not a safe route. |
| [Plan a route](#plan-a-route) | Open **Routes** or press `Ctrl+Alt+Q`. Tap to add points and press `Enter` to finish. |
| Change layers | `Shift+L` opens Layers. Tap a row or use arrows and `Space`. Choose **Apply** or press `Esc` to cancel. |
| Adjust the display | `P` cycles day, dusk and night. `D` changes detail. `U` changes sounding units. |
| [Enlarge text and symbols](docs/user-guide.md#larger-text-and-symbols) | `Ctrl` with `+` or `-` changes the magnification. `Ctrl+0` resets it. Layers sets chart symbols and buttons separately. |
| Set safety thresholds | `F7` edits the contour. `F8` edits the depth. Enter metres and press `Enter`. |
| Check chart visibility | `F9` prints chart status and effective contours in the terminal. |
| [Status bar](docs/user-guide.md#status-bar) | `Ctrl+S` hides or shows the bottom row. Tap it or press `F10` for details. |
| [Coordinate grid](docs/navigation-overlays.md#coordinate-grid) | Latitude and longitude lines with a scale frame. `G` or `--grid off` hides them. `--grid-frame off` hides only the frame. |
| [Night shadow](docs/navigation-overlays.md#night-shadow) | Zoom all the way out to see day and night around the world. `--night-shadow off` hides it. |
| [Chart indicators](docs/navigation-overlays.md) | `Ctrl+U` toggles sounding units and `Ctrl+O` toggles scale warnings. |
| [Vessel display](docs/navigation-api.md) | With an external position feed, press `Space` to follow and `N` to change orientation. |
| [Geographic details](docs/geographical-queries.md) | `Ctrl+G` opens the panel, `Ctrl+D` expands depth and `Ctrl+L` shows the shoreline line. |
| [Local GRIB forecasts](docs/weather.md) | Press `F4` or choose **Weather** to open a file, inspect wind and waves, and play forecast times. |
| [Tides and currents](docs/tides-and-currents.md) | `Ctrl+T` and `Ctrl+C` toggle station markers. Tap a station to see its graph. [Providers](docs/hydrographic-providers.md) |
| Manage the window | `F11` toggles fullscreen. `Esc` closes the panel, the measuring tool or the viewer. It never closes the viewer while a man overboard mark is active. |

The **+** and **−** buttons zoom, and the menu button **☰** opens Layers, Chart packs, colors, safety depths and every other setting above. On a phone or another touchscreen, nothing needs a keyboard or mouse. [Phones and touchscreens](docs/user-guide.md#phones-and-touchscreens)

Turn off **NOAA online tiles** in Layers to use **D**, **F7** and **F8**. If a chart lacks the requested safety contour, BBN uses the next deeper contour it contains. If neither exists, it reports the contour as unavailable. [Depth shading, symbols and display settings](docs/user-guide.md#chart-portrayal)

### Chart piano

The piano sits above the status bar and lists charts under the **center of the view**, from the most detailed on the left to the broadest on the right. Green keys are vector charts, blue keys are raster sheets and violet keys are OSEA tiles. The underline identifies the top chart. Europe’s OSEA keys run from B5 (Harbor) to B1 (Overview) wherever those bands cover the center. Tap a key to zoom to its scale. Harbor stays active at close zoom wherever detail is available.

- Tap a key to bring a chart forward at its published scale. Swipe to see more keys.
- Hold and release or right-click for **Quilt** (include adjacent charts), **Only** (isolate one) or **Hide**.
- Tap a red-cornered key to restore a hidden chart. **Reset** returns to automatic selection. **Ctrl+B** hides or shows the piano independently of the status bar.

## Basemap and relief

The online viewer downloads and prepares the worldwide OpenStreetMap coastline from **Low** through **Full** in the background. It starts with the bundled [Natural Earth 1:50m coastline](https://www.naturalearthdata.com/about/terms-of-use/) or a cached basemap and switches as each level becomes ready. The bundled GEBCO grid provides 4 arcminute relief offline. Allow several GB of disk space. Use `--no-basemap-auto-download` to keep using cached levels without downloading more. [Basemap options and OpenCPN imports](docs/user-guide.md#basemap)

<details>
<summary>Compare BBN and OpenCPN coastlines worldwide and around Helsinki</summary>

BBN is on the left and OpenCPN is on the right. Map data © [OpenStreetMap contributors](https://www.openstreetmap.org/copyright).

Worldwide shoreline and `world-3d` relief use Low, Medium, High and Full. See [offline pack installation](docs/packs.md).

![Helsinki Medium basemap in BBN and OpenCPN](docs/osm-basemap-helsinki.jpg)

[More coastline comparisons](https://github.com/bareboat-necessities/bbn-chartplotter/tree/chart-comparisons/osm-basemap)

</details>

### Terrain examples

Press **W** until the view tilts past 60°. In **Layers**, choose **2D shaded relief**, **3D with chart fills** or **3D terrain exploration**. Use the separate **Nautical charts** switch to hide or restore chart symbols and labels.

![Hawaiʻi in shaded relief, with chart fills and in terrain exploration mode](docs/terrain-hawaii-modes.png)

The package includes a 4 arcminute worldwide grid from the [GEBCO Bathymetric Compilation Group 2026](assets/GEBCO-NOTICE.md). Try the North Atlantic without a network connection.

```sh
chartplotter --offline --basemap-only --relief-mode exploration --view=-78,0,-7,49 --tilt 65
```

| North Atlantic | Andes and the Peru–Chile Trench |
| --- | --- |
| [![North Atlantic basin between the Americas and western Africa, with the Mid-Atlantic Ridge crossing the sea floor](docs/terrain-views/atlantic.jpg)](docs/terrain-views/atlantic.jpg) | [![High Andes above the narrow coastal shelf and deep trench off Peru and Chile](docs/terrain-views/andes.jpg)](docs/terrain-views/andes.jpg) |

<details>
<summary>World relief, Puerto Rico, the Virgin Islands and Hawaiʻi</summary>

[![World relief with the Andes along western South America, the Himalayas in Asia and the Atlantic and Indian Ocean ridges](docs/terrain-views/globe.jpg)](docs/terrain-views/globe.jpg)

| Puerto Rico and the Virgin Islands | Island of Hawaiʻi |
| --- | --- |
| [![Island shelves around Puerto Rico and the Virgin Islands with a steep drop into the Caribbean](docs/terrain-views/trench.jpg)](docs/terrain-views/trench.jpg) | [![Volcanic summits and the underwater flanks of the island of Hawaiʻi, with Maui in the distance](docs/terrain-views/hawaii.jpg)](docs/terrain-views/hawaii.jpg) |

</details>

The Andes, Puerto Rico and Hawaiʻi views use [NOAA NCEI, ETOPO 2022](https://doi.org/10.25921/fd45-gt74). [Recreate the terrain views](docs/user-guide.md#world-and-island-views) · [Regional coverage](docs/world-relief-providers.md)

### Harbor and river charts

In Boston Harbor, the tilted view shows buoys above the seabed at President Roads. Automatic mode hides soundings and contours at this angle. Use `--relief-mode 3d` to keep the full chart, including the safety contour.

```sh
chartplotter --online --area=-70.995,42.327,-70.975,42.342 --rotation 300 --tilt 70
```

[![Buoys above the seabed at President Roads between Deer Island Flats and Spectacle Island](docs/terrain-views/boston-buoys.png)](docs/terrain-views/boston-buoys.png)

<details>
<summary>New York Harbor, Boston, Bar Harbor and the Hudson Valley</summary>

Open New York Harbor online to fetch charts and regional relief. Downloads continue while you pan or use a flat view. The viewer also prepares cached relief offline. Use `--no-relief` to disable both terrain display and background work.

```sh
chartplotter --online --area=-74.07,40.55,-73.99,40.62 --rotation 340 --tilt 76
```

![New York Harbor at 76 degrees in automatic mode, with lighthouses, place names and the coordinate grid over the seabed](docs/terrain-views/new-york-automatic.png)

| New York Harbor | Boston Harbor |
| --- | --- |
| ![The Narrows and Lower Bay channels](docs/terrain-views/relief/new-york-harbor.png) | ![Boston Harbor islands and shoals](docs/terrain-views/relief/boston-harbor.png) |
| **Bar Harbor** | **Hudson Highlands** |
| ![Mount Desert Island and Frenchman Bay](docs/terrain-views/relief/bar-harbor.png) | ![The Hudson between Storm King and West Point](docs/terrain-views/relief/hudson-highlands.png) |

Compare three layers at the **Port of Albany** on the Hudson River.

| Nautical chart only | Chart over terrain | Relief only |
| --- | --- | --- |
| ![Charted Hudson River at Albany](docs/terrain-views/albany-nautical.png) | ![Channel names over the Hudson River terrain](docs/terrain-views/albany-automatic.png) | ![Hudson River relief without nautical overlays](docs/terrain-views/relief/albany.png) |
| `--layer nautical` | `--layer all` | `--layer relief` |

[Camera settings for these views](docs/user-guide.md#harbor-and-river-views)

</details>

The [NOAA Coastal Relief Model](https://doi.org/10.25921/5ZN5-KN44) supplies regional terrain. Where only a coarse global grid is available, eligible NOAA ENC soundings and contours add approximate seabed detail at close zooms. Check soundings, hazards and contours on the nautical chart. [Terrain and chart datums](docs/relief-datum-boundaries.md)

## Search and export

Find marinas, anchorages, bridges and names [in the viewer](docs/user-guide.md#find-places-on-the-chart). On the command line, search prepared chart objects with `chart-query`, save a PNG of the viewer, or export a vector PDF with `chart-pdf`.

```sh
chartplotter --cell US5BOSCD --prepare-only --feature-db boston.sqlite
chart-query boston.sqlite search 'Boston Harbor'
chartplotter --cell US5BOSCD --size 1600x1000 --snapshot boston.png
chart-pdf --cell US5BOSCD --pdf-layout paper --pdf boston.pdf
```

[Object and route queries](docs/user-guide.md#search-chart-objects) · [PNG and PDF options](docs/user-guide.md#snapshots-and-pdfs) · [Download Chart 1 plots](https://github.com/bareboat-necessities/bbn-chartplotter/releases/tag/chart-pdfs) · [Benchmarks](docs/benchmarks.md)

## Embed the chart engine

The viewer uses the [BBN Chart Engine C++20 API](docs/facade/README.md). Link `CHART_API::ChartEngine` for data access or add `CHART_API::ChartEngineSDL` for an application-owned window. The [custom UI](examples/custom-ui) demonstrates chart inspection, navigation, overlays and Vulkan composition with optional UI Widgets Depot support. See [SDK installation and external builds](docs/facade/getting-started.md) for Debian and Windows.

[Headless passage planning example](docs/facade/navigation.md#request-a-passage)

## License

Copyright (c) 2026 Mikhail Grushinskiy.

BBN Chartplotter is free software. You may redistribute it and modify it under the terms of the GNU General Public License as published by the Free Software Foundation, either version 3 or, at your option, any later version (`GPL-3.0-or-later`).

This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY, including the implied warranties of MERCHANTABILITY and FITNESS FOR A PARTICULAR PURPOSE. See the [GNU General Public License](COPYING) for details.

The Debian package installs the full license at `/usr/share/doc/bbn-chartplotter/COPYING`. Third-party software and data retain their own licenses and notices.
