/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "arguments.hpp"

namespace chart::app::cli {

const std::string_view usage = R"(BBN Chartplotter

Usage
  chartplotter [options] [INPUT.000 | INPUT.zip | DIRECTORY]...
  chartplotter HEADLESS-COMMAND [options]

)"
#ifdef CHART_API_CHART_QUERIES
R"(Passage planning with indexed charts
  --route-from LON,LAT --route-to LON,LAT [--route-via LON,LAT]
  --snapshot-route FILE.gpx       Recheck a GPX with the selected vessel for an offline snapshot.
  --validate-route ROUTE.gpx       Use a vessel profile or supply dimensions in metres.
  --vessel-profile NAME | --vessel-length M --vessel-beam M --vessel-draft M --vessel-air-draft M
  --minimum-ukc M --minimum-overhead-clearance M --minimum-lateral-clearance M
  --position-uncertainty M --chart-position-uncertainty M --depth-uncertainty M --height-uncertainty M
  --squat-allowance M --motion-allowance M
  --cross-track-limit M           Accept this XTE in guidance and widen the checked corridor.
  --route-export FILE.gpx --route-report FILE.json --route-alternatives N
  --minimum-turning-radius M --cruising-speed KN --save-vessel-profile NAME
  --activate-vessel-profile       Make the named or newly saved profile active for routing.
  --routing-mode MODE --routing-data POLICY
  --routing-algorithm astar|dijkstra
  --routing-visibility-vertices N --routing-edge-budget N --routing-portal-budget N
  --departure-utc SECONDS --conditions-until-utc SECONDS
  --current-east M/S --current-north M/S
  --minimum-water-level M --sounding-datum REFERENCE
  --maximum-crossing-level M --clearance-datum REFERENCE
  --prepare-routing W,S,E,N | --prepare-routing-radius LON,LAT,NM | --prepare-routing-cached
  --routing-status | --verify-routing
                                    Put the routing command first. See docs/routing.md.

)"
#endif
R"(Prepared packs
  --packs-dir DIR                  Use this registry for commands and viewing.
  --list-packs | --list-pack-regions | --pack-info ID
  --list-installed-packs | --pack-status
  --json                           Print pack listings as JSON.
  --download-pack ID               Repeat for multiple packs, e.g. world-3d.
  --download-pack-region REGION    Example: japan
  --accept-noaa-enc                Agree to the NOAA ENC terms without the question.
                                   NOAA packs, osea-japan-3d and osea-australia-other-3d need it.
  --download-packs-noaa-usa | --download-packs-osea-europe
  --download-packs-osea-japan | --download-packs-osea-australia
  --download-packs-radius LON,LAT,NM | --download-packs-bbox W,S,E,N
  --with-3d --with-shapes --with-tides-currents --dry-run
                                   Without a pack, --with-3d completes the installed ones.
  --install-pack MANIFEST          Keep all volumes beside the manifest.
  --install-pack-dir DIR           Install all manifests from DIR.
  --check-pack-updates             List newer revisions of the installed packs.
  --update-packs | --update-pack ID
                                   Then --prune-packs deletes the replaced revisions.
  --verify-packs | --verify-pack ID | --remove-pack ID | --prune-packs

Examples
  chartplotter --cell US5NYCBG
  chartplotter --offline --view=-74.1,40.5,-73.9,40.8
  chartplotter --download-radius=-74.006,40.713,100
  chartplotter --offline --prepare-cached --prepare-jobs 8
  chartplotter --offline --prepare-relief --prepare-jobs 8

Chart selection and access
  --area WEST,SOUTH,EAST,NORTH    Select charts intersecting a box in degrees.
  --cell CELL                     Select a NOAA ENC cell. Repeat for more cells.
  --chart-cell PROVIDER:CELL      Select a cell from an enabled non-NOAA source.
  --chart-provider ID             Enable noaa, usace, elwis, brasil, peru, openseamap or cm93.
                                  Repeat to enable multiple. Replaces defaults.
                                  Defaults are NOAA, USACE, ELWIS, Brazil, Peru and OpenSeaMap.
                                  OpenSeaMap covers Europe, Australia and Japan.
                                  cm93 shows cells from --import-cm93 and joins the
                                  defaults after an import.
  --list-chart-providers          List providers and cached access status.
  --language CODE                 Viewer language (auto or ISO 639-1 code).
  --cache-dir DIR                 Store charts, terrain and settings in DIR.
                                  Default is $XDG_CACHE_HOME/chartplotter or
                                  ~/.cache/chartplotter.
  --setup                         Open setup before viewing charts.
  --skip-setup                    Skip setup and repair checks.
  --config FILE                   Select a viewer profile.
  --online                        Override the saved network mode for this run.
  --grib FILE                     Local GRIB1/2 forecast. F4 opens Weather.
  --grib-info                     Print inventory without a window.
  --grib-field NAME               wind, gusts, pressure, waves, wave-period,
                                  wave-direction, precipitation, rain-rate,
                                  temperature, sea-temperature, currents.
  --grib-time UTC                 YYYY-MM-DDTHH:MM:SSZ, first or last.
  --grib-opacity VALUE            0 to 1 (default 0.4).
  --grib-arrows on|off            Wind/current arrows (default on).
  --grib-isobars on|off           4 hPa contours (default off).
  --grib-play                     Start forecast playback.
  --grib-loop                     Repeat forecast frames.
  --grib-speed VALUE              0.5, 1, 2 or 4 frames per second.
  --grib-fit                      Fit selected field coverage.
  --offline                       Use local inputs and cached data only.
  --packs-only                    Like --offline, but packs can be installed and
                                  updated online on demand. No charts, tiles, terrain
                                  or tides are fetched in the background.
  --refresh                       Check encountered sources for newer editions.
  --cell-max-age HOURS            Check for newer charts after 0-8760 hours.
  --catalogue-max-age HOURS       Check for newer catalogues after 0-8760 hours.
                                  Both default to 0 (disabled).
  --                               Treat remaining arguments as local inputs.

Headless chart and cache commands
  --download-radius LON,LAT,NM    Cache chart packages and terrain by coverage.
                                  Downloads only. Radius must be 0 < NM <= 500.
                                  Add --no-relief to download charts only.
  --download-osea-australia       Cache all Australian OSEA packs across all bands.
  --download-osea-japan           Cache all Japanese OSEA packs across all bands.
  --download-osea-europe          Cache all European OSEA packs across all bands.
  --download-tides                Cache nearby NOAA tide predictions.
  --download-currents             Cache nearby NOAA tidal currents.
  --prepare-tides                 Prepare cached or online tide stations.
  --prepare-currents              Prepare cached or online current stations.
  --hydro-provider ID             noaa, norway, canada (IWLS evaluation only), xtide (MLLW tides).
                                  Canadian predictions are not for navigation.
  --hydro-tcd FILE                Local XTide harmonic database.
  --hydro-region W,S,E,N          Use the center of this bounding box.
  --hydro-days N                  Cache 1 to 28 days (default 3).
  --no-tides                      Disable tide preparation.
  --no-currents                   Disable current preparation.
  --download-noaa-usa             Cache active US cells from NOAA All_ENCs.zip.
                                  Use --offline to verify cached packages.
  --prepare-only                  Prepare the selected charts without a window.
                                  For KAP use --view and --size to cache the
                                  original and filtered tiles at that scale.
  --prepare-cached                Build or verify cached ENC and basemap meshes.
  --prepare-cell-list FILE        Restrict --prepare-cached to the listed ENC IDs,
                                  one per line, e.g. US5BOSCD or openseamap:b1_0_0.
                                  Use the same portrayal options as the viewer.
  --prepare-catalogue             Compile IHO rules and build palette atlases.
  --prune-cache                   Prune cache data unused across 30 active days.
  --download-brazil-raster-snapshot
                                  Install the OpenCPN Brazil BSB/KAP snapshot.
  --import-brazil-raster DIR      Install local Brazil BSB/KAP charts.
                                  Add --view and --size to prepare that view.
  --import-cm93 DIR               Install local CM93 version 2 charts, .xz cells included.
                                  Add --view to prepare that view or
                                  --prepare-cached to prepare all cells.
  --apply-cm93-offsets            Shift the imported cells by the position offsets
                                  that they state. Compare with official charts.

Basemap
  --install-basemap LEVEL         Download and prepare OSM levels through LEVEL.
                                  Choose low, medium, high, full or all.
  --import-basemap DIR            Import and prepare local OpenCPN shapefiles.
  --wrap-basemap-antimeridian     Unwrap rings across 180° on basemap import.
  --prepare-basemap               Prepare installed shapefiles offline.
  --basemap-status                List installed sources and prepared meshes.
  --basemap-only                  Open the viewer with no nautical charts.
  --no-basemap-auto-download      Use cached basemaps only. The online viewer
                                  installs through Full in the background by default.
  --no-basemap                    Use the bundled Natural Earth coastline.

Headless terrain commands
  --list-relief-providers         List terrain sources and their enabled status.
  --relief-provider-info ID       Show source coverage, datum and terms.
  --download-relief-world         Install an optional worldwide GEBCO grid.
  --import-relief-world FILE      Install a local worldwide GEBCO terrain grid.
  --relief-resolution LEVEL       Choose coarse (default), medium or full.
  --download-relief-radius LON,LAT,NM
                                  Download source rasters within a radius.
  --download-relief-bbox WEST,SOUTH,EAST,NORTH
                                  Download source rasters in a box in degrees.
  --prepare-relief                Prepare terrain for the selected area or view.
                                  With --offline and no selection, prepare all
                                  cached terrain tiles.
  --relief-radius LON,LAT,NM      Prepare terrain in a radius up to 500 NM.
  --prepare-cached-relief         Prewarm worldwide and downloaded terrain.
  --relief-cache-status           Report world grids, source and derived tiles.
  --relief-cache-verify           Verify the cache. Exit 1 on invalid entries.
  --relief-cache-prune            Trim normalized terrain to the disk quota.

Terrain settings
  --relief-mode MODE             Select auto, standard, shaded, 3d or exploration.
                                  Auto tilt and exploration show terrain under
                                  chart overlays. 3d keeps opaque ENC fills.
  --relief-providers LIST         Use comma-separated provider IDs, or none.
  --relief-auto-download          Allow background terrain downloads (default).
  --no-relief-auto-download       Keep terrain viewing and preparation offline.
  --no-relief                     Disable terrain and cap tilt at the threshold.
  --relief-tilt-threshold DEG     Enter terrain mode above DEG (default 60).
  --relief-land-exaggeration X    Set the adaptive land stretch strength (default 2).
  --relief-depth-exaggeration X   Set the adaptive seabed stretch strength (default 12).
  --relief-shading X             Set shading strength from 0 to 2 (default 1).
  --relief-light-azimuth DEG     Set bearing clockwise from north (default 315, NW).
  --relief-light-elevation DEG   Set elevation above the horizon (0–90, default 20).
  --relief-opacity X             Set terrain opacity from 0 to 1 (default 1).
  --relief-lod-error PX          Set the target terrain grid spacing (1–24 pixels).
  --relief-land on|off           Toggle land relief.
  --relief-water on|off          Toggle seabed relief.
  --relief-nautical on|off       Show or hide nautical charts in every mode.
  --relief-labels on|off         Toggle geographic labels over terrain.
  --relief-aids on|off           Toggle buoys, their mooring chains and lighthouses
                                 over terrain.

Portrayal and inspection
  --raster-scaling MODE           BSB/KAP detail (default), smooth or original.
                                  Filtering may change marks. Press O to compare
                                  or use original to disable filtering.
  --portrayal MODE                Use native (IHO rules) or noaa (NOAA imagery).
                                  Default is native vectors with basic fallback.
                                  Native settings require the IHO catalogue.
  --catalogue FILE                Use a local IHO portrayal catalogue ZIP.
  --feature-db FILE               Index chart objects in SQLite for chart-query.
  --palette day|dusk|night        Set the initial palette (default day).
  --safety-depth M                Highlight soundings at or below this depth.
  --safety-contour M              Set the safety contour threshold.
  --shallow-contour M             Set the shallow water shade boundary.
  --deep-contour M                Set the deep water shade boundary.
  --depth-shades 2|4              Choose two or four water depth shades (default 4).
  --shallow-pattern on|off        Toggle the shallow-water pattern.
  --contour-labels on|off         Toggle depth contour labels.
  --symbols traditional|simplified
                                  Choose point symbols (default traditional).
  --boundaries symbolized|plain   Choose the style for area boundaries.
  --data-quality on|off           Toggle data quality indicators.
  --shallow-water-dangers on|off
                                  Toggle isolated dangers in shallow water.
  --date-range YYYY-MM-DD,YYYY-MM-DD
                                  Display date-dependent objects in this period.
  --label-scale PERCENT           Set label scale (0-100, default 100).
  --declutter standard|overview|full
                                  Choose visibility rules (default standard).
  --symbol-density PERCENT        Set symbol density (25-200, default 100).
  --sounding-density PERCENT      Set sounding density (25-200, default 100).
  --soundings on|off              Toggle depth soundings (default on).
  --grid on|off                   Toggle latitude and longitude lines and the scale
                                  frame (default on, off with an isolated --layer).
  --grid-frame on|off             Toggle the scale frame around the chart and keep
                                  the grid lines (default on).
  --night-shadow on|off           Toggle the shadow over the night side of the world
                                  when zoomed out (default on, off with --snapshot,
                                  --frames or an isolated --layer).
  --sounding-units UNIT           Use meters, feet or fathoms for depths and tide levels.
  --layer NAME                    Isolate relief, nautical, areas, contours,
                                  symbols, soundings, coverage, coastline, basemap-water,
                                  basemap-land, basemap-inland-water or
                                  basemap-coastline. Use all to show every layer.

Viewer and diagnostics
  --view WEST,SOUTH,EAST,NORTH    Frame bounds in degrees without a margin.
  --rotation DEG                  Set clockwise rotation from north.
  --tilt DEG                      Set tilt from overhead (0-80 degrees).
  --size WIDTHxHEIGHT             Set the window size (default 1280x800).
  --frames COUNT                  Exit after presenting COUNT frames.
  --snapshot FILE.png             Save a PNG after chart preparation and exit.
  --touch-controls auto|on|off    Show the zoom and menu buttons (default auto).
                                  On, or auto with a touchscreen or phone, adds
                                  the keypad and larger rows.
  --ui-scale auto|FACTOR          Enlarge controls, symbols and raster charts (0.5-4,
                                  default auto).
  --magnify FACTOR                Enlarge text, panels and the chart for weak eyesight
                                  or a distant screen (1-4). Buttons grow half as much.
                                  The default is the last setting made in the viewer.
  --symbol-scale FACTOR           Enlarge chart symbols, soundings and names (1-4,
                                  default from --magnify).
  --button-scale FACTOR           Enlarge buttons (1-4, default from --magnify).
  --touch-crosshair               Start with the center cursor.
  --pick-tolerance PX             Pick radius (0-32 logical pixels, default 5).
  --overlay-demo                  Sail a simulated boat through traffic, on local charts.
  --overlay-benchmark             Time traffic, raster and pan updates.
  --help, -h                      Show this help and exit.

Performance and memory
  --prepare-jobs COUNT            Set headless workers (1-64). Viewer requests
                                  leave one logical CPU free when possible.
  --download-jobs COUNT           Parallel downloads (1-8, default 4).
  --prefetch-nm NM                Nearby download radius (0-500, default 200).
  --profile                       Report timing, worker usage and memory.
  --msaa 1|2|4                    Limit multisampling (automatic by default).
  --present fifo|mailbox          Choose Vulkan presentation (default fifo).
  --gpu-cache-mib MIB             GPU geometry cache target (default 128).
  --chart-cache-mib MIB           Decoded chart budget (default automatic).
  --feature-writers N             Limit feature writes (1-8, one per shard by default, four new shards).
  --prepare-memory-mib MIB        Limit preparation memory (default automatic).
  --managed-cpu-mib MIB           Total managed CPU memory (default automatic).
  --gpu-memory-mib MIB            Limit managed GPU memory (default automatic).
  --disk-cache-mib MIB            Disposable cache quota, including routing (32 to 8192, default 2048).

Viewer controls
  Pan with drag or arrow keys. Zoom with scroll, pinch, + or -.
  Rotate with Q/E and tilt with W/S, right drag or three-finger drag.
  R resets orientation. Home restores the starting view. F11 toggles fullscreen.
  Click or tap to inspect. Tab cycles picks, A loads more, Delete clears.
  Ctrl+F finds marinas, anchorages and other objects nearby, or a name.
  C toggles the center cursor. Enter inspects at the cursor.
  G shows or hides the latitude and longitude grid and its scale frame.
  Ctrl+Space, Pause or the MOB button marks where a person went overboard and
  leads back there. It needs a position feed, or a tap on the chart.
  M or the ruler button measures the shortest distance. Drag the round grips.
  The line ignores land, depth and hazards. It is not a safe route.
  F7/F8 edit safety contour/depth. P cycles palettes, D decluttering, U units.
  Ctrl++ and Ctrl+- change the magnification, Ctrl+0 resets it.
  Ctrl+S toggles the bottom status bar. Tap it or press F10 for details.
  Ctrl+B shows or hides the chart piano. Tap a key to choose a chart.
  Hold or right-click for Quilt, Only and Hide/Show. Reset restores automatic selection.
  Shift+L opens the Layers panel. Toggle individual chart providers,
  NOAA online tiles, chart features, relief and basemap, then choose Apply.
  O toggles the original KAP image when raster filtering is enabled.
  Touchscreens show + and - buttons and a menu with these commands.
  F9 reports chart visibility and cache usage. Esc closes the panel, ruler or viewer.

Without inputs, the viewer reopens the last view. The first start shows the
latest installed pack, or US5NYCBG without packs.
OSM basemap and OpenSeaMap © OpenStreetMap contributors, ODbL.
OpenSeaMap is evaluation data only. Water depth is unknown.
  https://www.openstreetmap.org/copyright
)";

} // namespace chart::app::cli
