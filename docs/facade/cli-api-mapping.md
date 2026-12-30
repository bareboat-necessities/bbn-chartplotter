# CLI mapping

Configuration rows name EngineOptions members in the same order as the flags. The application parses the terminal spelling. The SDL runner accepts a JobRequest, which combines EngineOptions with BatchOptions. Storage::submit accepts the same batch fields with the current engine settings. An unprefixed input or one after `--` adds a path to `charts.localInputs`. `-h` aliases `--help`.

| Flags | Destination |
| --- | --- |
| `--size` `--rotation` `--tilt` `--symbol-scale` `--pick-tolerance` | display.width and height, rotation, tilt, symbolScale, pickTolerance |
| `--layer` `--relief-nautical` `--grid` `--grid-frame` `--night-shadow` `--soundings` `--sounding-units` | display.layers, nautical, graticule, graticuleFrame, nightShadow, soundings, soundingUnits |
| `--msaa` `--present` `--declutter` `--symbol-density` `--sounding-density` | display.samples, mailbox, declutter, symbolDensity, soundingDensity |
| `--chart-provider` `--cell` `--chart-cell` `--area` `--view` `--raster-scaling` | charts.providers and automaticRegionalProviders, noaaCells, remoteCells, area, view, rasterScaling |
| `--portrayal` `--palette` `--depth-shades` `--label-scale` `--date-range` | portrayal.mode, palette, depthShades, labelScale, dateRange |
| `--shallow-contour` `--safety-contour` `--deep-contour` `--safety-depth` | portrayal.shallowContour, safetyContour, deepContour, safetyDepth |
| `--shallow-pattern` `--contour-labels` `--symbols` `--boundaries` `--data-quality` `--shallow-water-dangers` | portrayal.shallowPattern, contourLabels, simplifiedSymbols, plainBoundaries, dataQuality, shallowWaterDangers |
| `--language` | Application translation and portrayal.language |
| `--setup` `--skip-setup` `--config` `--online` | Standalone viewer profile and startup policy. The engine does not launch setup. |
| `--offline` `--packs-only` `--refresh` `--download-jobs` `--prefetch-nm` `--cell-max-age` `--catalogue-max-age` | network.offline, packsOnly, refresh, downloadJobs, prefetchNm, cellAgeHours, catalogueAgeHours |
| `--cache-dir` `--packs-dir` `--feature-db` `--catalogue` `--disk-cache-mib` | storage.cacheDirectory, packDirectory, featureDatabase, catalogue, diskCacheMiB |
| `--feature-writers` `--prepare-jobs` `--prepare-memory-mib` `--managed-cpu-mib` `--gpu-memory-mib` `--gpu-cache-mib` `--chart-cache-mib` | resources.featureWriters, preparationJobs, preparationMiB, managedCpuMiB, gpuMemoryMiB, gpuCacheMiB, chartCacheMiB |
| `--profile` | diagnostics.profile |
| `--no-basemap` `--no-basemap-auto-download` `--basemap-only` | basemap.enabled, autoDownload, only |
| `--no-relief` `--relief-mode` `--relief-providers` `--relief-auto-download` `--no-relief-auto-download` | terrain.enabled, mode, providers, autoDownload on or off |
| `--relief-land` `--relief-water` `--relief-labels` `--relief-aids` | terrain.showLand, showWater, showLabels, showAids |
| `--relief-tilt-threshold` `--relief-depth-exaggeration` `--relief-land-exaggeration` `--relief-shading` | terrain.tiltThreshold, depthExaggeration, landExaggeration, shadeStrength |
| `--relief-light-azimuth` `--relief-light-elevation` `--relief-opacity` `--relief-lod-error` | terrain.lightAzimuth, lightElevation, opacity, lodErrorPixels |
| `--no-tides` `--no-currents` `--hydro-provider` `--hydro-days` `--hydro-tcd` `--hydro-region` | hydro.tides, currents, provider, days, harmonicsFile, region |
| `--help` `--json` `--touch-controls` `--touch-crosshair` `--ui-scale` `--magnify` `--button-scale` `--frames` `--overlay-demo` `--overlay-benchmark` | Application help, formatting, controls, window settings, frame limit and demos |
| `--snapshot` `--list-chart-providers` `--list-relief-providers` `--relief-provider-info` | Actions for image capture and provider discovery |
| `--prepare-tides` `--prepare-currents` `--download-tides` `--download-currents` | Storage for environmental observations and predictions |
| `--download-brazil-raster-snapshot` `--import-brazil-raster` `--import-cm93` `--apply-cm93-offsets` | Storage for local chart import |
| `--download-noaa-usa` `--download-osea-europe` `--download-osea-japan` `--download-osea-australia` `--download-radius` | Storage for provider acquisition |
| `--prepare-only` `--prepare-cached` `--prepare-cell-list` `--prepare-catalogue` `--prune-cache` | Storage for chart preparation and maintenance |
| `--prepare-relief` `--relief-radius` `--prepare-cached-relief` `--relief-resolution` `--download-relief-world` `--import-relief-world` `--download-relief-bbox` `--download-relief-radius` `--relief-cache-status` `--relief-cache-verify` `--relief-cache-prune` | Storage for terrain acquisition, preparation and maintenance |
| `--install-basemap` `--prepare-basemap` `--import-basemap` `--wrap-basemap-antimeridian` `--basemap-status` | Storage for basemap acquisition and maintenance |
| `--list-packs` `--list-installed-packs` `--list-pack-regions` `--pack-info` `--pack-status` `--check-pack-updates` | Storage for prepared pack discovery |
| `--download-pack` `--download-pack-region` `--download-packs-bbox` `--download-packs-radius` `--download-packs-noaa-usa` `--download-packs-osea-australia` `--download-packs-osea-europe` `--download-packs-osea-japan` `--with-3d` `--with-shapes` `--with-tides-currents` | Storage for pack selection and transfers |
| `--install-pack` `--install-pack-dir` `--verify-pack` `--verify-packs` `--remove-pack` `--update-pack` `--update-packs` `--prune-packs` `--dry-run` `--accept-noaa-enc` | Storage for pack installation, verification, consent and maintenance |

## Routing and GPX previews

The [routing CLI](../../src/app/cli/routing.cpp) has a separate parser in builds with chart queries. Put the routing command first. Pass values as separate arguments. See the [command examples](../routing.md#generate-a-passage) and [index operations](../routing.md#data-selection-and-preparation).

| Command | Engine operation |
| --- | --- |
| `--route-from` `--route-to` `--route-via` | Routing::calculate with RoutingRequest.start, destination and ordered via points. CLI pairs are longitude,latitude. GeoPosition takes latitude first. |
| `--validate-route` `--route-export` `--route-report` | readRouteGpx and Routing::validatePassage, writeRouteGpx, application JSON from RoutingResult |
| `--routing-mode` `--routing-data` `--routing-algorithm` `--routing-edge-budget` `--route-alternatives` | RoutingRequest.mode, dataPolicy, algorithm, edgeBudget, alternatives |
| `--prepare-routing` `--prepare-routing-radius` | Routing::prepare with west,south,east,north or Routing::prepareRadius with a center and nautical miles |
| `--prepare-routing-cached` or `--prepare-routing` without bounds | Routing::prepareCached |
| `--routing-status` `--verify-routing` | Routing::indexStatus with verification disabled or enabled |
| `--vessel-profile` `--save-vessel-profile` `--activate-vessel-profile` | Routing::profile, saveProfile, setActiveProfile |
| `--vessel-draft` `--vessel-air-draft` `--vessel-length` `--vessel-beam` `--cruising-speed` | RoutingProfile.draftMeters, airDraftMeters, lengthMeters, beamMeters, cruisingSpeedKnots |
| `--minimum-ukc` `--minimum-overhead-clearance` `--minimum-lateral-clearance` `--minimum-turning-radius` | minimumUnderKeelClearanceMeters, minimumOverheadClearanceMeters, minimumLateralClearanceMeters, minimumTurningRadiusMeters |
| `--position-uncertainty` `--chart-position-uncertainty` `--depth-uncertainty` `--height-uncertainty` | horizontalPositionUncertaintyMeters, chartPositionUncertaintyMeters, depthUncertaintyMeters, heightUncertaintyMeters |
| `--squat-allowance` `--motion-allowance` `--cross-track-limit` | squatAllowanceMeters, motionAllowanceMeters, crossTrackLimitMeters |
| `--departure-utc` `--conditions-until-utc` | RoutingRequest.departure and PassageConditions.from, until in UTC |
| `--sounding-datum` `--clearance-datum` `--minimum-water-level` `--maximum-crossing-level` | PassageConditions.soundingDatum, clearanceDatum, minimumWaterLevelMeters, maximumLevelAtCrossingsMeters. Set accountForTides for water levels. |
| `--current-east` `--current-north` | eastCurrentMetersPerSecond, northCurrentMetersPerSecond with accountForCurrents |

The standalone viewer handles `--snapshot-route` for [GPX snapshot previews](../user-guide.md#preview-a-gpx-route) separately. It revalidates the supplied points against local data using the selected routing profile.

## Action and job fields

| CLI group | Typed entry point |
| --- | --- |
| PNG, limits and demos | Rendering::snapshot or JobRequest.snapshot, frames, overlayDemo, overlayBenchmark |
| Chart source metadata | Layers::providers or BatchOptions.listChartProviders |
| Relief discovery and verification | reliefCommand with providers, providerInfo, status, verify or prune and optional reliefProviderInfo |
| Station preparation and download aliases | hydroTides, hydroCurrents, EngineOptions.hydro.region and network.offline |
| Brazil, CM93 | downloadBrazilRasterSnapshot, brazilRasterDirectory, cm93Directory, cm93Offsets |
| Provider and radius downloads | Storage::run with downloadProvider or downloadRadius and collection or radius |
| Preparation and pruning | prepareOnly, prepareCached, prepareCellList, prepareCatalogue, pruneCache |
| Geographical and global relief acquisition | prepareRelief, reliefRadiusArea, prepareCachedRelief, worldResolution, reliefCommand, worldReliefImport, reliefDownloadBbox, reliefDownloadRadius |
| Basemap | basemapInstall, prepareBasemap, basemapImport, wrapBasemapAntimeridian, basemapStatus |
| Pack listing and status | PackAction::available, installed, regions, info, check |
| Published packs | PackAction::install with ids, regions, collections, bounds, radii, matchingTerrain, shapes, tidesCurrents |
| USB, updates and maintenance | installMedia with media, verify, remove, update, prune, allInstalled, preview, acceptNoaaAgreement. Storage::verifyPacks, updatePacks and prunePacks cover the batch commands. |

The separate chart-pdf tool uses the same exporter as exportPdf. PdfRequest selects the source, panel, local archive, layout, output, scale, grid, magnetic point and supplementary tables. EngineOptions supplies the cache, catalogue, offline, refresh, palette and safety settings. The independent chart-query utility remains a terminal inspection tool. The engine supports in-process queries through Queries.

## Local forecast options

| Viewer | Engine |
| --- | --- |
| `--grib`, `--grib-info` | Weather::open and Weather::inspect |
| `--grib-field`, `--grib-opacity`, `--grib-arrows`, `--grib-isobars` | setField, setOpacity, setWindArrows, setIsobars |
| `--grib-time`, `--grib-play`, `--grib-speed`, `--grib-loop` | seek, first, last, play, setPlaybackSpeed, setLoop |
| `--grib-fit` | Actions::fitWeather |
