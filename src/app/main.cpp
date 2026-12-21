#include "hydro/hydro.hpp"
/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "ui/language.hpp"
#include "app/background_loader.hpp"
#include "app/viewer.hpp"
#include "charts/basemap_mesh.hpp"
#include "charts/basemap_sources.hpp"
#include "charts/cache.hpp"
#include "cache/preparation_profile.hpp"
#include "charts/cached_preparation.hpp"
#include "charts/cache_pruning.hpp"
#include "charts/charts.hpp"
#ifdef BBN_HAS_FEATURE_DATABASE
#include "charts/feature_store.hpp"
#endif
#include "core/navigation.hpp"
#include "enc/catalogue.hpp"
#include "downloader/osea_catalog.hpp"
#include "noaa/noaa_raster.hpp"
#include "portrayal/portrayal_dates.hpp"
#include "raster/brazil_chart_import.hpp"
#include "raster/brazil_chart_inputs.hpp"
#include "relief/relief_cache.hpp"
#include "relief/relief_loader.hpp"
#include "relief/world_relief.hpp"
#include "render/renderer.hpp"
#include "scheduler/worker_pool.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/terrain_canvas.hpp"
#include "terrain/terrain_store.hpp"
#include "ui/viewer_layers.hpp"
#include "platform/files.hpp"
#ifdef _WIN32
#include <SDL.h>
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <ctime>
#include <mutex>
#include <thread>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <syncstream>
#include <utility>
#include <vector>

namespace {

using namespace chart::app;
using chart::Navigation;
using chart::Point;

std::optional<std::size_t> processResidentKiB() {
    std::ifstream status("/proc/self/status");
    for (std::string line; std::getline(status, line);) {
        if (!line.starts_with("VmRSS:")) continue;
        std::istringstream quantity(line.substr(6));
        std::size_t kib{};
        if (quantity >> kib) return kib;
    }
    return {};
}

std::size_t sharedPhysicalBudget() {
#if defined(__aarch64__) || defined(__arm__)
    const auto pages = ::sysconf(_SC_PHYS_PAGES);
    const auto size = ::sysconf(_SC_PAGESIZE);
    if (pages > 0 && size > 0) {
        return static_cast<std::size_t>(std::min<std::uint64_t>(
            static_cast<std::uint64_t>(pages) * size / 2, std::numeric_limits<std::size_t>::max()));
    }
#endif
    return 0;
}

} // namespace

void chart::app::reportResources(const chart::ResourceManager& resources, const chart::WorkerPool& preparation) {
    const auto managed = resources.snapshot();
    const auto queued = preparation.snapshot();
    std::clog << "Managed estimates, current/peak KiB CPU " << managed.cpuBytes / 1024 << '/'
              << managed.peakCpuBytes / 1024 << ", preparation " << managed.temporaryBytes / 1024 << '/'
              << managed.peakTemporaryBytes / 1024 << ", Vulkan " << managed.gpuBytes / 1024 << '/'
              << managed.peakGpuBytes / 1024;
    if (managed.budget.sharedBytes) std::clog << " | shared limit " << managed.budget.sharedBytes / 1024 << " KiB";
    if (const auto rss = processResidentKiB()) std::clog << " | process RSS " << *rss << " KiB";
    std::clog << " | cache " << managed.observedDiskBytes / 1024 << '/' << managed.peakObservedDiskBytes / 1024
              << " KiB disk current/peak\n";
    std::clog << "Reservations " << managed.pending << " pending, " << managed.rejected << " rejected, "
              << managed.cancelled << " cancelled | eviction " << managed.evictions << " completed, "
              << managed.evictionRequests << " requests\n";
    std::clog << "Preparation " << queued.running << " running, " << queued.waitingForCapacity
              << " waiting for capacity, " << queued.concurrency << '/' << queued.upperConcurrency
              << " worker limit | queued";
    for (const auto count : queued.queued) std::clog << ' ' << count;
    std::clog << " (highest priority first) | window results " << managed.queuedResults << '/'
              << managed.peakQueuedResults << " current/peak\n";
    const std::chrono::duration<double> jobSeconds = queued.finishedJobTime;
    std::clog << "Preparation utilization | " << queued.peakRunning << '/' << queued.upperConcurrency
              << " peak/total workers, " << queued.upperConcurrency - queued.running << " idle now"
              << " | " << queued.finished << '/' << queued.finished + queued.running << " finished/started jobs"
              << " | " << jobSeconds.count() << " s summed elapsed in finished jobs"
              << " | " << managed.peakPending << " peak pending reservations\n";
    for (std::size_t i = 0; i < chart::resourceKindCount; ++i) {
        if (managed.peakBytes[i] == 0) continue;
        std::clog << "  " << chart::resourceKindNames[i] << ' ' << managed.bytes[i] / 1024 << '/'
                  << managed.peakBytes[i] / 1024 << " KiB\n";
    }
}

namespace {

constexpr std::string_view usage = R"(BBN Chartplotter

Usage
  chartplotter [options] [INPUT.000 | INPUT.zip | DIRECTORY]...
  chartplotter HEADLESS-COMMAND [options]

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
  --chart-provider ID             Enable noaa, usace, elwis, brasil, peru or openseamap.
                                  Repeat to enable multiple. Replaces defaults.
                                  Defaults are NOAA, USACE, ELWIS, Brazil, Peru and OpenSeaMap.
                                  OpenSeaMap covers Europe, Australia and Japan.
  --list-chart-providers          List providers and cached access status.
  --language CODE                 Viewer language (auto or ISO 639-1 code).
  --cache-dir DIR                 Store charts, terrain and settings in DIR.
                                  Default is $XDG_CACHE_HOME/chartplotter or
                                  ~/.cache/chartplotter.
  --offline                       Use local inputs and cached data only.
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
  --hydro-provider ID             noaa, norway, canada (inventory), xtide (MLLW tides).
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
                                  Use the same portrayal options as the viewer.
  --prepare-catalogue             Compile IHO rules and build palette atlases.
  --prune-cache                   Prune cache data unused across 30 active days.
  --download-brazil-raster-snapshot
                                  Install the OpenCPN Brazil BSB/KAP snapshot.
  --import-brazil-raster DIR      Install local Brazil BSB/KAP charts.
                                  Add --view and --size to prepare that view.

Basemap
  --install-basemap LEVEL         Download and prepare OSM levels through LEVEL.
                                  Choose crude, low, medium, high, full or all.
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
  --depth-shades 2|4              Choose two or four water depth shades.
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
  --sounding-units UNIT           Use meters, feet or fathoms for vector depths.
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
  --touch-crosshair               Enable the center cursor and touch controls.
  --pick-tolerance PX             Pick radius (0-32 logical pixels, default 5).
  --overlay-demo                  Show simulated traffic, route and range rings.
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
  --feature-writers N             Limit concurrent feature writes per store (1-8, default per shard).
  --prepare-memory-mib MIB        Limit preparation memory (default automatic).
  --managed-cpu-mib MIB           Total managed CPU memory (default automatic).
  --gpu-memory-mib MIB            Limit managed GPU memory (default automatic).
  --disk-cache-mib MIB            Disposable cache quota (default 2048).

Viewer controls
  Pan with drag or arrow keys. Zoom with scroll, pinch, + or -.
  Rotate with Q/E and tilt with W/S, right drag or three-finger drag.
  R resets orientation. Home restores the starting view. F11 toggles fullscreen.
  Click or tap to inspect. Tab cycles picks, A loads more, Delete clears.
  C toggles the center cursor. Enter inspects at the cursor.
  F7/F8 edit safety contour/depth. P cycles palettes, D decluttering, U units.
  Ctrl+S toggles the bottom status bar. Tap it or press F10 for details.
  Ctrl+B shows or hides the chart piano. Tap a key to choose a chart.
  Hold or right-click for Quilt, Only and Hide/Show. Reset restores automatic selection.
  Shift+L opens the Layers panel. Toggle individual chart providers,
  NOAA online tiles, chart features, relief and basemap, then choose Apply.
  O toggles the original KAP image when raster filtering is enabled.
  F9 reports chart visibility and cache usage. Esc closes the panel or viewer.

Without inputs, the viewer reopens the last view or starts at US5NYCBG.
OSM basemap and OpenSeaMap © OpenStreetMap contributors, ODbL.
OpenSeaMap is evaluation data only. Water depth is unknown.
  https://www.openstreetmap.org/copyright
)";

int integer(std::string_view input, std::string_view option, int minimum, int maximum) {
    int result{};
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size() ||
        result < minimum || result > maximum) {
        throw std::invalid_argument("Invalid value for " + std::string(option) +
                                    ". Expected an integer from " + std::to_string(minimum) +
                                    " to " + std::to_string(maximum));
    }
    return result;
}

double angle(std::string_view input, std::string_view option) {
    double result{};
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size() || !std::isfinite(result)) {
        throw std::invalid_argument(std::string(option) + " requires a finite angle in degrees");
    }
    return result;
}

float terrainSetting(std::string_view input, std::string_view option, float minimum, float maximum) {
    float result{};
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size() ||
        !std::isfinite(result) || result < minimum || result > maximum) {
        throw std::invalid_argument("Invalid value for " + std::string(option) + ". Expected a number from " +
                                    std::to_string(minimum) + " to " + std::to_string(maximum));
    }
    return result;
}

RadiusSelection radiusSelection(std::string_view input, std::string_view flag) {
    std::array<double, 3> components{};
    for (std::size_t index = 0; index < components.size(); ++index) {
        const auto comma = input.find(',');
        if ((comma == std::string_view::npos) != (index == components.size() - 1)) {
            throw std::invalid_argument(std::string(flag) + " requires longitude,latitude,nautical-miles");
        }
        components[index] = angle(input.substr(0, comma), flag);
        if (comma != std::string_view::npos) input.remove_prefix(comma + 1);
    }
    const auto [longitude, latitude, nauticalMiles] = components;
    if (std::abs(longitude) > 180 || std::abs(latitude) > 85 || nauticalMiles <= 0 || nauticalMiles > 500) {
        throw std::invalid_argument(std::string(flag) + " requires a map center and a radius greater than 0 and at most 500 NM");
    }
    constexpr double radians = std::numbers::pi / 180;
    constexpr double earthRadiusMetres = 6'371'008.8;
    const double radius = nauticalMiles * 1852 / earthRadiusMetres;
    const double latitudeSpan = radius / radians;
    const double south = std::max(-90.0, latitude - latitudeSpan);
    const double north = std::min(90.0, latitude + latitudeSpan);
    if (south == -90 || north == 90) return {{longitude, latitude}, {-180, south, 180, north}, nauticalMiles};
    const double longitudeSpan = std::asin(std::sin(radius) / std::cos(latitude * radians)) / radians;
    return {{longitude, latitude}, {std::remainder(longitude - longitudeSpan, 360.0), south,
            std::remainder(longitude + longitudeSpan, 360.0), north}, nauticalMiles};
}

bool selection(std::string_view input, std::string_view option, std::string_view enabled = "on",
               std::string_view disabled = "off") {
    if (input == enabled) {
        return true;
    }
    if (input == disabled) {
        return false;
    }
    throw std::invalid_argument(std::string(option) + " requires " + std::string(enabled) + " or " +
                                std::string(disabled));
}

chart::PortrayalDateRange dateRange(std::string_view input) {
    if (input.size() == 21 && input[10] == ',') {
        const auto first = chart::parse_portrayal_date(input.substr(0, 10));
        const auto last = chart::parse_portrayal_date(input.substr(11, 10));
        if (first && last && *first <= *last) {
            return {*first, *last};
        }
    }
    throw std::invalid_argument("--date-range requires YYYY-MM-DD,YYYY-MM-DD in chronological order");
}

chart::ChartPalette palette(std::string_view name) {
    if (name == "day") return chart::ChartPalette::day;
    if (name == "dusk") return chart::ChartPalette::dusk;
    if (name == "night") return chart::ChartPalette::night;
    throw std::invalid_argument("--palette requires day, dusk or night");
}

chart::SoundingUnit soundingUnit(std::string_view name) {
    if (name == "meters" || name == "metres") return chart::SoundingUnit::metres;
    if (name == "feet") return chart::SoundingUnit::feet;
    if (name == "fathoms") return chart::SoundingUnit::fathoms;
    throw std::invalid_argument("--sounding-units requires meters, feet or fathoms");
}

chart::DeclutterMode declutterMode(std::string_view name) {
    if (name == "standard") return chart::DeclutterMode::standard;
    if (name == "overview") return chart::DeclutterMode::overview;
    if (name == "full") return chart::DeclutterMode::full;
    throw std::invalid_argument("--declutter requires standard, overview or full");
}

unsigned inspectionMask(std::string_view name) {
    if (name == "all") return chart::allChartLayers;
    if (name == "nautical") return chart::nauticalChartLayers;
    if (const auto layer = std::ranges::find(builtInLayers, name, &BuiltInLayer::option);
        layer != builtInLayers.end()) return chart::layerBit(layer->layer);
    throw std::invalid_argument("Unrecognized --layer value: " + std::string(name));
}

constexpr std::array basemapResolutions{chart::BasemapResolution::crude, chart::BasemapResolution::low,
    chart::BasemapResolution::medium, chart::BasemapResolution::high, chart::BasemapResolution::full};

chart::BasemapResolution basemapInstallLevel(std::string_view value) {
    if (const auto level = chart::parseBasemapResolution(value)) return *level;
    throw std::invalid_argument("--install-basemap requires crude, low, medium, high, full or all");
}

Options parse(int argc, char** argv) {
    Options options;
    const auto chooseReliefCommand = [&](ReliefCommand command) {
        if (options.reliefCommand) throw std::invalid_argument("Run one relief maintenance command at a time");
        options.reliefCommand = command;
    };
    bool positional = false;
    bool nativeOptions = false;
    bool explicitProviders = false;
    bool explicitCatalogueAge = false;
    bool explicitReliefProviders = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view input = argv[i];
        const auto separator = !positional && input.starts_with("--") ? input.find('=') : std::string_view::npos;
        const auto argument = input.substr(0, separator);
        bool usedInlineValue = false;
        auto next = [&]() -> std::string_view {
            if (separator != std::string_view::npos) {
                usedInlineValue = true;
                const auto value = input.substr(separator + 1);
                if (value.empty()) {
                    throw std::invalid_argument("Missing value for " + std::string(argument));
                }
                return value;
            }
            const std::string_view value = i + 1 < argc ? argv[i + 1] : "";
            if (value.empty() || value.starts_with("--") || value == "-h") {
                throw std::invalid_argument("Missing value for " + std::string(argument));
            }
            ++i;
            return value;
        };
        auto nativeValue = [&] {
            nativeOptions = true;
            return next();
        };

        if (positional || !argument.starts_with('-')) {
            options.sources.localInputs.emplace_back(argument);
        } else if (argument == "--") {
            positional = true;
        } else if (argument == "--help" || argument == "-h") {
            options.help = true;
        } else if (argument == "--language") {
            chart::ui::selectLanguage(next());
        } else if (argument == "--cache-dir") {
            options.sources.cacheDirectory = next();
        } else if (argument == "--chart-provider") {
            const auto id = next();
            const auto provider = chart::chartProviderById(id);
            if (!provider) {
                throw std::invalid_argument("Unavailable chart provider " + std::string(id) + "; see --list-chart-providers");
            }
            if (!std::exchange(explicitProviders, true)) options.sources.enableNoaa = false;
            if (*provider == chart::ChartProvider::noaa) {
                options.sources.enableNoaa = true;
            } else if (std::ranges::find(options.sources.providers, *provider) == options.sources.providers.end()) {
                options.sources.providers.push_back(*provider);
            }
        } else if (argument == "--list-chart-providers") {
            options.listChartProviders = true;
        } else if (argument == "--cell") {
            options.sources.noaaCells.emplace_back(next());
        } else if (argument == "--chart-cell") {
            options.sources.remoteCells.emplace_back(next());
        } else if (argument == "--area") {
            options.sources.area = chart::parseNoaaArea(next());
        } else if (argument == "--view") {
            options.view = chart::parseNoaaArea(next(), argument);
        } else if (argument == "--rotation") {
            options.rotation = std::remainder(angle(next(), argument), 360.0);
        } else if (argument == "--tilt") {
            const auto tilt = angle(next(), argument);
            if (tilt < 0 || tilt > chart::maximumViewTilt) {
                throw std::invalid_argument("--tilt requires an angle from 0 to 80 degrees");
            }
            options.tilt = tilt;
        } else if (argument == "--no-relief") {
            options.reliefEnabled = false;
        } else if (argument == "--relief-mode") {
            const auto mode = std::ranges::find(terrainModes, next(), &TerrainPresentationOption::option);
            if (mode == terrainModes.end()) {
                throw std::invalid_argument("--relief-mode requires auto, standard, shaded, 3d or exploration");
            }
            options.reliefStyle.mode = mode->mode;
        } else if (argument == "--relief-tilt-threshold") {
            const auto threshold = angle(next(), argument);
            if (threshold < 0 || threshold >= chart::maximumViewTilt) {
                throw std::invalid_argument("--relief-tilt-threshold requires an angle in [0, 80) degrees");
            }
            options.reliefStyle.tiltThreshold = threshold;
        } else if (argument == "--relief-land-exaggeration" || argument == "--relief-depth-exaggeration") {
            (argument == "--relief-land-exaggeration" ? options.reliefStyle.landExaggeration :
                options.reliefStyle.depthExaggeration) = terrainSetting(next(), argument, 0.1F, 50.0F);
        } else if (argument == "--relief-shading") {
            options.reliefStyle.shadeStrength = terrainSetting(next(), argument, 0, 2);
        } else if (argument == "--relief-light-azimuth") {
            const auto degrees = std::fmod(angle(next(), argument), 360.0);
            options.reliefStyle.lightAzimuth = static_cast<float>(degrees < 0 ? degrees + 360.0 : degrees);
        } else if (argument == "--relief-light-elevation") {
            options.reliefStyle.lightElevation = terrainSetting(next(), argument, 0, 90);
        } else if (argument == "--relief-opacity") {
            options.reliefStyle.opacity = terrainSetting(next(), argument, 0, 1);
        } else if (argument == "--relief-lod-error") {
            options.reliefStyle.lodErrorPixels = terrainSetting(next(), argument, 1, 24);
        } else if (argument == "--relief-land" || argument == "--relief-water" ||
                   argument == "--relief-nautical" || argument == "--relief-labels" ||
                   argument == "--relief-aids") {
            const auto value = next();
            if (value != "on" && value != "off") {
                throw std::invalid_argument(std::string(argument) + " requires on or off");
            }
            if (argument == "--relief-nautical") {
                options.display.nautical = value == "on";
            } else {
                const auto option = std::ranges::find(terrainLayers, argument, &TerrainLayerOption::option);
                options.reliefStyle.*(option->enabled) = value == "on";
            }
        } else if (argument == "--raster-scaling") {
            const auto value = next();
            auto& scaling = options.sources.meshRequest.rasterScaling;
            if (value == "original") scaling = chart::RasterScaling::original;
            else if (value == "smooth") scaling = chart::RasterScaling::smooth;
            else if (value == "detail") scaling = chart::RasterScaling::detail;
            else throw std::invalid_argument("--raster-scaling requires original, smooth or detail");
        } else if (argument == "--portrayal") {
            const auto value = next();
            if (value == "noaa") {
                options.portrayal = Portrayal::noaa;
            } else if (value == "native") {
                options.portrayal = Portrayal::native;
            } else {
                throw std::invalid_argument("--portrayal requires noaa or native");
            }
        } else if (argument == "--catalogue") {
            options.sources.catalogue = nativeValue();
        } else if (argument == "--feature-db") {
            options.sources.featureDatabase = next();
        } else if (argument == "--pick-tolerance") {
            options.pickTolerance = integer(next(), argument, 0, 32);
        } else if (argument == "--palette") {
            options.sources.portrayal.palette = palette(nativeValue());
        } else if (argument == "--safety-depth") {
            options.sources.portrayal.safety_depth = depth(nativeValue(), argument);
        } else if (argument == "--safety-contour") {
            options.sources.portrayal.safety_contour = depth(nativeValue(), argument);
        } else if (argument == "--shallow-contour") {
            options.sources.portrayal.shallow_contour = depth(nativeValue(), argument);
        } else if (argument == "--deep-contour") {
            options.sources.portrayal.deep_contour = depth(nativeValue(), argument);
        } else if (argument == "--depth-shades") {
            options.sources.portrayal.two_shades = selection(nativeValue(), argument, "2", "4");
        } else if (argument == "--shallow-pattern") {
            options.sources.portrayal.shallow_pattern = selection(nativeValue(), argument);
        } else if (argument == "--contour-labels") {
            options.sources.portrayal.show_contour_labels = selection(nativeValue(), argument);
        } else if (argument == "--symbols") {
            options.sources.portrayal.simplified_symbols = selection(nativeValue(), argument, "simplified", "traditional");
        } else if (argument == "--boundaries") {
            options.sources.portrayal.plain_boundaries = selection(nativeValue(), argument, "plain", "symbolized");
        } else if (argument == "--data-quality") {
            options.sources.portrayal.data_quality = selection(nativeValue(), argument);
        } else if (argument == "--shallow-water-dangers") {
            options.sources.portrayal.shallow_water_dangers = selection(nativeValue(), argument);
        } else if (argument == "--date-range") {
            options.sources.portrayal.date_range = dateRange(nativeValue());
        } else if (argument == "--label-scale") {
            options.sources.portrayal.labelScale = integer(nativeValue(), argument, 0, 100);
        } else if (argument == "--declutter") {
            options.display.visibility.mode = declutterMode(next());
        } else if (argument == "--symbol-density") {
            options.display.visibility.symbolDensity = integer(next(), argument, 25, 200) / 100.0F;
        } else if (argument == "--sounding-density") {
            options.display.visibility.soundingDensity = integer(next(), argument, 25, 200) / 100.0F;
        } else if (argument == "--soundings") {
            options.showSoundings = selection(nativeValue(), argument);
        } else if (argument == "--sounding-units") {
            options.display.soundingUnit = soundingUnit(nativeValue());
        } else if (argument == "--layer") {
            const auto layer = next();
            options.display.layers = inspectionMask(layer);
            if (layer != "relief" && layer != "nautical" && layer != "all") nativeOptions = true;
        } else if (argument == "--msaa") {
            const auto samples = integer(next(), argument, 1, 4);
            if (samples == 3) throw std::invalid_argument("--msaa requires 1, 2 or 4");
            options.rendering.samples = samples;
        } else if (argument == "--gpu-cache-mib") {
            options.rendering.cacheMiB = integer(next(), argument, 8, 2048);
        } else if (argument == "--chart-cache-mib") {
            options.chartCacheMiB = integer(next(), argument, 8, 2048);
        } else if (argument == "--feature-writers") {
            options.sources.featureWriters = integer(next(), argument, 1, 8);
        } else if (argument == "--prepare-memory-mib") {
            options.preparationMiB = integer(next(), argument, 8, 1024);
        } else if (argument == "--managed-cpu-mib") {
            options.managedCpuMiB = integer(next(), argument, 32, 3072);
        } else if (argument == "--gpu-memory-mib") {
            options.gpuMemoryMiB = integer(next(), argument, 24, 3072);
        } else if (argument == "--disk-cache-mib") {
            options.diskCacheMiB = integer(next(), argument, 32, 2048);
        } else if (argument == "--present") {
            const auto mode = next();
            if (mode == "mailbox") {
                options.rendering.mailbox = true;
            } else if (mode == "fifo") {
                options.rendering.mailbox = false;
            } else {
                throw std::invalid_argument("--present requires fifo or mailbox");
            }
        } else if (argument == "--profile") {
            options.rendering.profile = true;
        } else if (argument == "--download-jobs") {
            options.sources.downloadJobs = integer(next(), argument, 1, 8);
        } else if (argument == "--prepare-jobs") {
            options.preparationJobs = integer(next(), argument, 1, std::numeric_limits<int>::max());
        } else if (argument == "--prefetch-nm") {
            options.sources.prefetchNm = integer(next(), argument, 0, 500);
        } else if (argument == "--refresh") {
            options.sources.refresh = true;
            options.sources.cellRefresh.manualSince = chart::refreshNow();
            options.sources.catalogueRefresh.manualSince = options.sources.cellRefresh.manualSince;
        } else if (argument == "--cell-max-age") {
            options.sources.cellRefresh.maxAge = std::chrono::hours(integer(next(), argument, 0, 8760));
        } else if (argument == "--catalogue-max-age") {
            explicitCatalogueAge = true;
            options.sources.catalogueRefresh.maxAge = std::chrono::hours(integer(next(), argument, 0, 8760));
        } else if (argument == "--download-tides" || argument == "--prepare-tides") {
            options.hydroTides = true;
        } else if (argument == "--download-currents" || argument == "--prepare-currents") {
            options.hydroCurrents = true;
        } else if (argument == "--no-tides") {
            options.noTides = true;
        } else if (argument == "--no-currents") {
            options.noCurrents = true;
        } else if (argument == "--hydro-days") {
            options.hydroDays = integer(next(), argument, 1, 28);
        } else if (argument == "--hydro-provider") {
            options.hydroProvider = next();
            if (options.hydroProvider != "noaa" && options.hydroProvider != "canada" && options.hydroProvider != "xtide" &&
                options.hydroProvider != "norway")
                throw std::invalid_argument("Unknown --hydro-provider");
        } else if (argument == "--hydro-tcd") {
            options.harmonicsFile = next();
        } else if (argument == "--hydro-region") {
            options.hydroRegion = chart::parseNoaaArea(next(), argument);
        } else if (argument == "--offline") {
            options.sources.offline = true;
        } else if (argument == "--prepare-only") {
            options.prepareOnly = true;
        } else if (argument == "--prepare-cached") {
            options.prepareCached = true;
        } else if (argument == "--install-basemap") {
            if (options.basemapInstall) throw std::invalid_argument("--install-basemap takes one resolution");
            options.basemapInstall = basemapInstallLevel(next());
        } else if (argument == "--import-basemap") {
            if (!options.basemapImport.empty()) throw std::invalid_argument("--import-basemap takes one directory");
            options.basemapImport = next();
        } else if (argument == "--wrap-basemap-antimeridian") {
            options.wrapBasemapAntimeridian = true;
        } else if (argument == "--prepare-basemap") {
            options.prepareBasemap = true;
        } else if (argument == "--basemap-status") {
            options.basemapStatus = true;
        } else if (argument == "--basemap-only") {
            options.basemapOnly = true;
        } else if (argument == "--no-basemap-auto-download") {
            options.basemapAutoDownload = false;
        } else if (argument == "--no-basemap") {
            options.basemapEnabled = false;
        } else if (argument == "--prepare-cached-relief") {
            options.prepareCachedRelief = true;
        } else if (argument == "--list-relief-providers") {
            chooseReliefCommand(ReliefCommand::providers);
        } else if (argument == "--relief-provider-info") {
            chooseReliefCommand(ReliefCommand::providerInfo);
            const auto provider = next();
            options.reliefProviderInfo = chart::findReliefProvider(provider);
            if (!options.reliefProviderInfo) throw std::invalid_argument("Unknown relief provider " + std::string(provider));
        } else if (argument == "--relief-providers") {
            options.reliefProviders = chart::parseReliefProviders(next());
            explicitReliefProviders = true;
        } else if (argument == "--relief-auto-download") {
            options.reliefAutoDownload = true;
        } else if (argument == "--no-relief-auto-download") {
            options.reliefAutoDownload = false;
        } else if (argument == "--download-relief-world") {
            chooseReliefCommand(ReliefCommand::world);
        } else if (argument == "--import-relief-world") {
            chooseReliefCommand(ReliefCommand::importWorld);
            options.worldReliefImport = next();
            if (options.worldReliefImport.empty()) throw std::invalid_argument("--import-relief-world requires a file");
        } else if (argument == "--relief-resolution") {
            options.worldResolution = chart::parseWorldReliefResolution(next());
        } else if (argument == "--download-relief-radius") {
            chooseReliefCommand(ReliefCommand::radius);
            options.reliefDownloadRadius = radiusSelection(next(), argument);
        } else if (argument == "--download-relief-bbox") {
            chooseReliefCommand(ReliefCommand::bbox);
            const auto area = chart::parseNoaaArea(next(), argument);
            options.reliefDownloadBbox = chart::Bounds{area.west, area.south, area.east, area.north};
        } else if (argument == "--relief-cache-status") {
            chooseReliefCommand(ReliefCommand::status);
        } else if (argument == "--relief-cache-verify") {
            chooseReliefCommand(ReliefCommand::verify);
        } else if (argument == "--relief-cache-prune") {
            chooseReliefCommand(ReliefCommand::prune);
        } else if (argument == "--download-osea-europe" || argument == "--download-osea-australia" ||
                   argument == "--download-osea-japan" || argument == "--download-noaa-usa") {
            const auto provider = argument == "--download-noaa-usa" ? chart::ChartProvider::noaa
                                                                    : chart::ChartProvider::openseamap;
            const auto region = argument == "--download-osea-australia" ? chart::OseaRegion::australia :
                                argument == "--download-osea-japan" ? chart::OseaRegion::japan : chart::OseaRegion::europe;
            const auto request = std::pair{provider, region};
            if (std::ranges::find(options.downloadProviders, request) == options.downloadProviders.end())
                options.downloadProviders.push_back(request);
        } else if (argument == "--download-radius") {
            if (options.downloadRadius) throw std::invalid_argument("--download-radius takes one location and radius");
            options.downloadRadius = radiusSelection(next(), argument);
        } else if (argument == "--prepare-relief") {
            options.prepareOnly = true;
            options.prepareRelief = true;
        } else if (argument == "--relief-radius") {
            options.reliefRadiusArea = radiusSelection(next(), argument).bounds;
            options.prepareOnly = true;
            options.prepareRelief = true;
        } else if (argument == "--prepare-catalogue") {
            options.prepareCatalogue = true;
        } else if (argument == "--download-brazil-raster-snapshot") {
            options.downloadBrazilRasterSnapshot = true;
        } else if (argument == "--import-brazil-raster") {
            if (!options.brazilRasterDirectory.empty()) {
                throw std::invalid_argument("--import-brazil-raster takes one folder");
            }
            options.brazilRasterDirectory = next();
        } else if (argument == "--prune-cache") {
            options.pruneCache = true;
        } else if (argument == "--touch-crosshair") {
            options.touchCrosshair = true;
        } else if (argument == "--overlay-demo") {
            options.overlayDemo = true;
        } else if (argument == "--overlay-benchmark") {
            options.overlayDemo = true;
            options.overlayBenchmark = true;
            options.rendering.profile = true;
        } else if (argument == "--frames") {
            options.frames = integer(next(), argument, 1, 100000);
        } else if (argument == "--snapshot") {
            options.snapshot = next();
            if (options.snapshot.empty()) {
                throw std::invalid_argument("--snapshot requires an output path");
            }
        } else if (argument == "--size") {
            const auto value = next();
            const auto separator = value.find('x');
            if (separator == std::string_view::npos) {
                throw std::invalid_argument("Window size must be WIDTHxHEIGHT");
            }
            options.width = integer(value.substr(0, separator), argument, 160, 16384);
            options.height = integer(value.substr(separator + 1), argument, 160, 16384);
            options.explicitSize = true;
        } else {
            throw std::invalid_argument("Unknown option " + std::string(argument) + ". See --help.");
        }
        if (separator != std::string_view::npos && !usedInlineValue) {
            throw std::invalid_argument(std::string(argument) + " does not take a value");
        }
    }

    if (options.help) return options;
    if (options.hydroTides || options.hydroCurrents) {
        if (options.hydroCurrents && options.hydroProvider != "noaa") throw std::invalid_argument("Currents require NOAA");
        if (!options.hydroRegion) throw std::invalid_argument("Specify --hydro-region W,S,E,N");
        if ((options.hydroTides && options.noTides) || (options.hydroCurrents && options.noCurrents))
            throw std::invalid_argument("Conflicting hydrographic options");
        if (options.sources.cacheDirectory.empty()) options.sources.cacheDirectory = chart::defaultCacheDirectory();
        return options;
    }

    if (options.reliefRadiusArea) {
        if (options.view || options.sources.area) {
            throw std::invalid_argument("Choose one of --relief-radius, --view, and --area for relief preparation");
        }
        if (!hasSources(options.sources)) options.sources.area = options.reliefRadiusArea;
        options.view = options.reliefRadiusArea;
    }
    if (options.prepareRelief && options.sources.offline && !hasSources(options.sources) && !options.view) {
        options.prepareCachedRelief = true;
        options.prepareRelief = false;
        options.prepareOnly = false;
    }
    if (options.prepareCachedRelief && !explicitReliefProviders) {
        options.reliefProviders = chart::allCachedReliefProviders;
    }
    if (options.wrapBasemapAntimeridian && options.basemapImport.empty()) {
        throw std::invalid_argument("--wrap-basemap-antimeridian requires --import-basemap");
    }
    const auto basemapCommands = static_cast<int>(options.basemapInstall.has_value()) +
        static_cast<int>(!options.basemapImport.empty()) + static_cast<int>(options.prepareBasemap) +
        static_cast<int>(options.basemapStatus);
    if (!options.downloadProviders.empty()) {
        if (options.downloadRadius || explicitProviders || options.reliefCommand || basemapCommands ||
            options.basemapOnly || options.explicitSize || options.tilt || options.rotation) {
            throw std::invalid_argument("Whole-catalogue downloads select their own providers without a radius or view");
        }
        // Check for new packs and cells even if the viewer already cached
        // an earlier release. Unchanged packages can still be reused.
        if (!options.sources.offline && !explicitCatalogueAge && !options.sources.refresh) {
            options.sources.catalogueRefresh.manualSince = chart::refreshNow();
        }
    }
    if (options.worldResolution && options.reliefCommand != ReliefCommand::world &&
        options.reliefCommand != ReliefCommand::importWorld) {
        throw std::invalid_argument("--relief-resolution requires a world relief install or import");
    }
    if (options.reliefCommand && (hasSources(options.sources) || options.view || options.downloadRadius ||
        options.prepareCached || options.prepareCachedRelief || options.prepareOnly || options.prepareCatalogue ||
        options.pruneCache || options.listChartProviders || options.overlayDemo || options.basemapOnly ||
        options.downloadBrazilRasterSnapshot || !options.brazilRasterDirectory.empty() || basemapCommands ||
        options.explicitSize || options.rotation || options.tilt || options.frames || !options.snapshot.empty() ||
        options.portrayal == Portrayal::noaa || (options.sources.refresh && options.reliefCommand != ReliefCommand::world))) {
        throw std::invalid_argument("Relief maintenance commands run without chart inputs or view selections");
    }
    if (basemapCommands > 1 ||
        (basemapCommands && (hasSources(options.sources) || options.view || options.downloadRadius ||
         options.prepareCached || options.prepareCachedRelief || options.prepareOnly || options.prepareCatalogue ||
         options.pruneCache || options.listChartProviders || options.overlayDemo || options.basemapOnly ||
         options.downloadBrazilRasterSnapshot || !options.brazilRasterDirectory.empty() ||
         options.explicitSize || options.rotation || options.tilt || options.frames || !options.snapshot.empty() ||
         options.portrayal == Portrayal::noaa || (options.sources.refresh && !options.basemapInstall)))) {
        throw std::invalid_argument("Run one basemap maintenance command at a time, without chart or view selections");
    }
    if (options.basemapOnly && (hasSources(options.sources) || explicitProviders ||
        options.portrayal == Portrayal::noaa || options.downloadRadius || options.prepareOnly ||
        options.prepareCached || options.prepareCachedRelief || options.prepareCatalogue ||
        options.pruneCache || options.listChartProviders || options.overlayDemo ||
        options.downloadBrazilRasterSnapshot || !options.brazilRasterDirectory.empty())) {
        throw std::invalid_argument("--basemap-only is a viewer mode without nautical chart selections");
    }
    if (!options.sources.enableNoaa && !options.sources.noaaCells.empty()) {
        throw std::invalid_argument("--cell requires the NOAA provider");
    }
    if (!options.downloadProviders.empty()) {
        options.sources.enableNoaa = false;
        for (const auto& [provider, region] : options.downloadProviders) {
            if (provider == chart::ChartProvider::noaa) options.sources.enableNoaa = true;
            else if (std::ranges::find(options.sources.providers, provider) == options.sources.providers.end())
                options.sources.providers.push_back(provider);
        }
    } else if (!explicitProviders && options.downloadRadius) {
        options.sources.automaticRegionalProviders = true;
        std::ranges::copy_if(chart::activeChartProviders, std::back_inserter(options.sources.providers),
            [](auto provider) { return provider != chart::ChartProvider::noaa; });
    } else if (!explicitProviders && (options.prepareCached || options.prepareCachedRelief)) {
        std::ranges::copy_if(chart::activeChartProviders, std::back_inserter(options.sources.providers),
            [](auto provider) { return provider != chart::ChartProvider::noaa && !chart::isRasterProvider(provider); });
    } else if (!explicitProviders && options.sources.localInputs.empty() && options.portrayal != Portrayal::noaa) {
        options.sources.automaticRegionalProviders = true;
        options.sources.providers.assign(chart::automaticChartProviders.begin(), chart::automaticChartProviders.end());
    }
    for (const std::string_view id : options.sources.remoteCells) {
        const auto colon = id.find(':');
        const auto provider = chart::chartProviderById(id.substr(0, colon));
        if (colon == std::string_view::npos || colon + 1 == id.size() || !provider ||
            std::ranges::find(options.sources.providers, *provider) == options.sources.providers.end()) {
            throw std::invalid_argument("--chart-cell requires an enabled non-NOAA provider and a cell ID");
        }
    }
    if (!options.sources.providers.empty() && options.portrayal == Portrayal::noaa) {
        throw std::invalid_argument("Additional chart providers require native portrayal");
    }
    if (options.sources.refresh && options.sources.offline) {
        throw std::invalid_argument("Choose one of --refresh and --offline");
    }
    if ((options.downloadRadius || !options.downloadProviders.empty()) &&
        (hasSources(options.sources) || options.view || options.prepareOnly ||
        options.prepareCached || options.prepareCachedRelief || options.prepareCatalogue || options.pruneCache || options.listChartProviders ||
        options.downloadBrazilRasterSnapshot || !options.brazilRasterDirectory.empty() || options.overlayDemo ||
        options.portrayal == Portrayal::noaa || options.frames || !options.snapshot.empty())) {
        throw std::invalid_argument("Chart downloads are headless commands without chart inputs, view selections, or preparation");
    }
    if (options.prepareCachedRelief && (hasSources(options.sources) || options.view || options.prepareOnly ||
        options.prepareCached || options.sources.refresh || options.prepareCatalogue || options.pruneCache ||
        options.listChartProviders || options.downloadBrazilRasterSnapshot || !options.brazilRasterDirectory.empty() ||
        options.overlayDemo || options.portrayal == Portrayal::noaa || !options.reliefEnabled || options.tilt ||
        options.rotation || options.explicitSize || options.frames || !options.snapshot.empty())) {
        throw std::invalid_argument("--prepare-cached-relief is a headless offline command for cached relief without chart or view selections");
    }
    if (options.prepareCached && (hasSources(options.sources) || options.view || options.prepareOnly ||
        options.portrayal == Portrayal::noaa || options.sources.refresh || options.prepareCatalogue ||
        options.pruneCache || options.listChartProviders || options.overlayDemo || options.frames ||
        !options.snapshot.empty() || options.downloadBrazilRasterSnapshot || !options.brazilRasterDirectory.empty())) {
        throw std::invalid_argument("--prepare-cached is a headless native ENC command for the cache without chart or view selections");
    }
    if (options.downloadBrazilRasterSnapshot && (options.sources.offline || !options.brazilRasterDirectory.empty())) {
        throw std::invalid_argument("--download-brazil-raster-snapshot requires online access and its own command");
    }
    if ((options.downloadBrazilRasterSnapshot || !options.brazilRasterDirectory.empty()) &&
        (hasSources(options.sources) || options.prepareCatalogue || options.prepareOnly ||
         options.pruneCache || options.listChartProviders || options.sources.refresh ||
         options.overlayDemo || options.frames || !options.snapshot.empty())) {
        throw std::invalid_argument("Brazil raster installation is a separate headless command");
    }
    if (options.listChartProviders && (options.prepareCatalogue || options.prepareOnly || options.pruneCache ||
                                       options.overlayDemo)) {
        throw std::invalid_argument("--list-chart-providers is a separate command");
    }
    if (options.prepareCatalogue &&
        (hasSources(options.sources) || options.prepareOnly || !options.snapshot.empty() || options.sources.refresh)) {
        throw std::invalid_argument("--prepare-catalogue cannot be combined with chart inputs, --refresh, "
                                    "--prepare-only or --snapshot");
    }
    if (options.pruneCache && (options.prepareCatalogue || hasSources(options.sources) || options.prepareOnly ||
                               !options.snapshot.empty() || options.sources.refresh)) {
        throw std::invalid_argument("--prune-cache cannot be combined with chart inputs, --refresh, "
                                    "--prepare-catalogue, --prepare-only or --snapshot");
    }
    if (options.prepareOnly && !options.snapshot.empty()) {
        throw std::invalid_argument("--snapshot cannot be used with --prepare-only");
    }
    if (options.overlayDemo && (hasSources(options.sources) || options.prepareOnly || options.prepareCatalogue ||
                                options.pruneCache || options.sources.refresh || options.portrayal == Portrayal::noaa)) {
        throw std::invalid_argument("--overlay-demo uses the bundled coastline and simulated targets");
    }
    if (!options.reliefEnabled && options.prepareRelief) {
        throw std::invalid_argument("--no-relief cannot be combined with --prepare-relief or --relief-radius");
    }
    if (options.display.layers == chart::layerBit(chart::ChartLayer::relief)) {
        if (!options.reliefEnabled || options.reliefStyle.mode == chart::ReliefPresentation::standard) {
            throw std::invalid_argument("--layer relief requires relief to be enabled");
        }
        if (options.reliefStyle.mode == chart::ReliefPresentation::automatic) {
            options.reliefStyle.mode = chart::ReliefPresentation::exploration;
        }
    }
    if (options.reliefStyle.mode == chart::ReliefPresentation::standard) {
        options.display.layers &= ~chart::layerBit(chart::ChartLayer::relief);
    }
    if (!options.reliefEnabled && options.reliefStyle.mode != chart::ReliefPresentation::automatic) {
        throw std::invalid_argument("Choose one of --no-relief and --relief-mode");
    }
    if (!options.reliefEnabled && options.tilt) {
        *options.tilt = std::min(*options.tilt, options.reliefStyle.tiltThreshold);
    }
    if (options.prepareRelief && options.tilt && *options.tilt <= options.reliefStyle.tiltThreshold) {
        throw std::invalid_argument("--prepare-relief requires a tilt above the relief threshold");
    }
    if (options.prepareRelief && !options.tilt) {
        options.tilt = std::clamp(options.reliefStyle.tiltThreshold + 10.0, 70.0, chart::maximumViewTilt);
    }
    if (!options.tilt && (options.reliefStyle.mode == chart::ReliefPresentation::nautical3d ||
                          options.reliefStyle.mode == chart::ReliefPresentation::exploration)) {
        options.tilt = 65.0;
    }
    if (nativeOptions) {
        if (options.portrayal == Portrayal::noaa) {
            throw std::invalid_argument("Native portrayal settings require --portrayal native");
        }
        options.portrayal = Portrayal::native;
    }
    if (!options.showSoundings && !options.display.inspecting()) {
        options.display.layers &= ~chart::layerBit(chart::ChartLayer::soundings);
    }
    options.sources.allowBasicPortrayal = options.portrayal != Portrayal::native;
    options.sources.profilePreparation = options.rendering.profile;
    if (options.sources.cacheDirectory.empty()) {
        options.sources.cacheDirectory = chart::defaultCacheDirectory();
    }
    return options;
}

void prepare(const Options& options, chart::WorkerPool& preparation) {
    ChartStats stats;
    std::vector<chart::Bounds> bounds;
    const bool steep = options.reliefEnabled && options.tilt.value_or(0) > options.reliefStyle.tiltThreshold;
    auto sources = options.sources;
    sources.meshRequest.metadataOnly = true;
    // The relief pass uses chart bounds for the initial view. Only 2D cache
    // preparation needs to confirm every prepared portrayal frame here.
    sources.meshRequest.verifyFrames = !steep;
    const auto& requestedView = options.view ? options.view : options.sources.area;
    const Point size{static_cast<double>(options.width), static_cast<double>(options.height)};
    const auto fittedView = [&](chart::Bounds initial) {
        Navigation camera;
        camera.setReliefStyle(options.reliefStyle);
        camera.setReliefEnabled(options.reliefEnabled);
        camera.fit(initial, size, options.view ? 1.0 : 0.88,
                   options.rotation.value_or(0), options.tilt.value_or(0));
        return camera.view();
    };
    if (!options.prepareRelief && std::ranges::any_of(sources.providers, chart::isRasterProvider)) {
        sources.meshRequest.rasterPass = chart::RasterPass::prepare;
        if (requestedView) {
            // As in selectStartupCharts, fit first with the viewer's actual
            // relief style, then remove the terrain margin from the chart plane.
            auto plane = fittedView(initialBounds(requestedView));
            plane.relief.mode = chart::ReliefPresentation::standard;
            const auto viewport = chart::noaaViewport(plane, size);
            sources.meshRequest.viewport = viewport.meshViewport;
            // Prepare the same automatic sheets as the viewer at this size.
            // Preserve a separate explicit --area as the source restriction.
            if (std::ranges::any_of(chart::chartProvidersForView(sources.providers, viewport), chart::isRasterProvider)) {
                sources.areaView = viewport;
                if (!hasSources(sources)) sources.area = viewport.area;
            }
        }
    }
    sources.optionalAreaCoverage = options.prepareRelief && sources.offline && (options.view || sources.area)
        && sources.noaaCells.empty() && sources.remoteCells.empty() && sources.localInputs.empty();
    if (!hasSources(sources)) {
        if (options.view && (sources.optionalAreaCoverage || !sources.providers.empty())) sources.area = options.view;
        else if (sources.enableNoaa) sources.noaaCells.push_back(defaultCell(sources, false));
        else throw std::invalid_argument("--prepare-only requires --area, --view or local charts");
    }
    chart::streamCharts(sources, [&](chart::Chart entry) {
        stats.add(entry);
        bounds.push_back(entry.bounds);
    }, [&](const chart::LoadProgress& progress) {
        if (options.rendering.profile) std::clog << "Chart preparation " << progress.completed << '/'
            << progress.total << " | " << progress.label << std::endl;
    }, {}, &preparation);
    if (!sources.optionalAreaCoverage && stats.cells == 0 && stats.rasterCharts == 0) {
        throw std::runtime_error("No charts were loaded");
    }
    stats.print();
    if (options.portrayal == Portrayal::noaa || steep) {
        const auto view = fittedView(requestedView ? initialBounds(requestedView) : chart::combinedBounds(bounds));
        if (steep) {
            const auto started = std::chrono::steady_clock::now();
            const bool worldwide = std::ranges::any_of(options.reliefProviders, [](bool enabled) { return enabled; });
            chart::ReliefLoader relief(preparation, options.sources.cacheDirectory,
                                      options.sources.offline || !options.reliefAutoDownload, true, 0,
                                      {}, chart::ReliefRasterSource{
                                          .providers = options.reliefProviders, .prewarmHeightfields = worldwide},
                                      options.sources.resources);
            relief.requestViewport(view, size, chart::Activity::idle, true);
            relief.wait();
            const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
            if (auto update = relief.take(); update && update->normalized) {
                std::cout << "Prepared " << update->normalized << " relief tile(s) | normalized heightfields "
                          << update->normalized << '\n';
            } else {
                const auto tiles = worldwide ? chart::prepareWorldTerrain(preparation, options.sources.cacheDirectory,
                                                                          options.sources.resources, view, size) : 0;
                if (tiles != 0) {
                    std::cout << "World draft relief available for " << tiles << " tile(s) in the preparation area\n";
                } else if (options.prepareRelief) {
                    throw std::runtime_error("Relief unavailable for the preparation area");
                } else {
                    std::cerr << "Relief unavailable for the initial view\n";
                }
            }
            if (options.rendering.profile) {
                std::clog << "Relief preparation: " << elapsed.count() << " s\n";
            }
        } else {
            // Cache the padded image that a window of this size requests.
            const auto visible = rasterViewport(view, size, options.width, options.height);
            const auto [extent, width, height] = chart::padNoaaRaster(visible.bounds, visible.width, visible.height);
            if (!chart::loadNoaaRaster(extent, width, height, options.sources.cacheDirectory, options.sources.offline,
                                      options.sources.refresh)) {
                throw std::runtime_error("Official NOAA portrayal is unavailable for the initial view");
            }
            std::cout << "Prepared official NOAA ENC Viewer portrayal\n";
        }
    }
}

void downloadCharts(const Options& options) {
    const auto report = [](std::string_view group, std::size_t completed, std::size_t total,
                           std::string_view label) {
        std::osyncstream line(std::clog);
        line << group;
        if (total) line << " [" << completed << '/' << total << ']';
        line << ' ' << label << std::endl;
    };
    bool failed = false;
    const auto download = [&](std::string_view group, const auto& action) {
        try {
            action();
        } catch (const std::exception& error) {
            std::cerr << group << " cache operation failed. " << error.what() << '\n';
            failed = true;
        }
    };
    for (const auto& [provider, region] : options.downloadProviders) {
        const std::string title(provider == chart::ChartProvider::noaa ? "NOAA USA" : chart::oseaProvider(region).title);
        std::clog << (options.sources.offline ? "Checking " : "Caching ") << title << std::endl;
        download(title, [&] {
            chart::downloadProviderCharts(options.sources, provider, [&](chart::LoadProgress progress) {
                report(title, progress.completed, progress.total, progress.label);
            }, {}, region);
        });
    }
    if (options.downloadRadius) {
        const auto& area = *options.downloadRadius;
        std::clog << (options.sources.offline ? "Checking cached sources within " : "Caching sources within ")
                  << area.nauticalMiles << " NM of " << area.center.x << ", " << area.center.y << std::endl;
        download("Chart", [&] {
            chart::downloadChartsForRadius(options.sources, area.center, area.bounds, area.nauticalMiles,
                [&](chart::LoadProgress progress) { report("Charts", progress.completed, progress.total, progress.label); });
        });
        if (options.reliefEnabled) {
            download("Relief", [&] {
                chart::downloadReliefRasters(area.center, area.nauticalMiles, options.sources.cacheDirectory,
                    options.sources.offline, options.sources.resources.get(),
                    [&](std::size_t completed, std::size_t total, std::string_view label) {
                        report("Relief", completed, total, label);
                    }, {}, {}, {}, options.reliefProviders);
            });
        }
    }
    if (failed) throw std::runtime_error("Some sources could not be cached");
    std::cout << (options.sources.offline ? "Cached sources checked\n" : "Cache downloads complete\n");
}

int runReliefCommand(const Options& options) {
    constexpr std::size_t mebibyte = 1024 * 1024;
    const auto& cache = options.sources.cacheDirectory;
    const auto resolution = options.worldResolution.value_or(chart::WorldReliefResolution::coarse);
    const auto progress = [](std::size_t complete, std::size_t total, std::string_view message) {
        std::osyncstream out(std::clog);
        out << '[' << complete << '/' << total << "] " << message << '\n';
    };
    switch (*options.reliefCommand) {
        case ReliefCommand::providers:
        case ReliefCommand::providerInfo:
            for (const auto& provider : chart::reliefProviders()) {
                if (options.reliefProviderInfo && *options.reliefProviderInfo != provider.id) continue;
                const auto enabled = options.reliefProviders[static_cast<std::size_t>(provider.id)];
                std::cout << provider.key << " | " << provider.name << " | " << provider.version
                          << " | " << (enabled ? "enabled" : "disabled") << '\n';
                if (options.reliefProviderInfo) {
                    std::cout << "  Coverage " << provider.coverage << "\n  Nominal spacing "
                              << provider.nativeMeters << " m\n  Vertical reference " << provider.datum
                              << "\n  Terms " << provider.license << "\n  Source " << provider.source << '\n';
                }
            }
            return 0;
        case ReliefCommand::world: {
            std::optional<chart::WorldReliefResolution> lastLevel;
            std::chrono::steady_clock::time_point lastReport;
            const auto report = [&](chart::WorldReliefResolution level, std::uint64_t bytes, std::uint64_t total) {
                const auto now = std::chrono::steady_clock::now();
                if (lastLevel == level && now - lastReport < std::chrono::seconds(2) && (!total || bytes < total)) {
                    return;
                }
                lastLevel = level;
                lastReport = now;
                std::ostringstream line;
                line << "World relief " << chart::worldReliefResolutionName(level) << " | " << std::fixed
                     << std::setprecision(1) << static_cast<double>(bytes) / mebibyte;
                if (total) line << '/' << static_cast<double>(total) / mebibyte;
                std::clog << line.str() << " MiB" << std::endl;
            };
            chart::installWorldRelief(cache, resolution, options.sources.offline, options.sources.refresh, report);
            std::cout << "World relief available through " << chart::worldReliefResolutionName(resolution)
                      << " resolution\n";
            return 0;
        }
        case ReliefCommand::importWorld:
            chart::importWorldRelief(cache, resolution, options.worldReliefImport);
            std::cout << "Imported " << chart::worldReliefResolutionName(resolution) << " world relief\n";
            return 0;
        case ReliefCommand::radius:
            chart::downloadReliefRasters(options.reliefDownloadRadius->center, options.reliefDownloadRadius->nauticalMiles,
                                       cache, options.sources.offline, options.sources.resources.get(),
                                       progress, {}, {}, {}, options.reliefProviders);
            return 0;
        case ReliefCommand::bbox:
            chart::downloadReliefRasters(*options.reliefDownloadBbox, cache, options.sources.offline,
                                       options.sources.resources.get(), progress, {}, {}, {}, options.reliefProviders);
            return 0;
        case ReliefCommand::status:
        case ReliefCommand::verify: {
            const bool verify = options.reliefCommand == ReliefCommand::verify;
            const auto world = chart::worldReliefStatus(cache, verify);
            const auto bundled = chart::packagedWorldReliefStatus(verify);
            const auto normalized = chart::normalizedTerrainStatus(cache, verify);
            const auto local = chart::reliefCacheStatus(cache, verify);
            auto errors = local.invalid + normalized.invalid;
            if (bundled) {
                std::cout << "World relief | packaged coarse | " << bundled->bytes << " B | ";
                if (bundled->valid) {
                    std::cout << bundled->columns << 'x' << bundled->rows << " | offline worldwide\n";
                } else {
                    std::cout << "invalid\n";
                    ++errors;
                }
            } else if (world.empty()) {
                std::cout << "World relief | no installed grid\n";
            }
            for (const auto& level : world) {
                std::cout << "World relief | " << chart::worldReliefResolutionName(level.resolution) << " | "
                          << level.bytes << " B | ";
                if (level.partial) {
                    std::cout << "partial download\n";
                } else if (level.staged) {
                    if (level.valid) {
                        std::cout << "complete download awaiting installation\n";
                    } else {
                        std::cout << "invalid staged download | rerun --download-relief-world --relief-resolution full"
                                     " to retry verification, or add --refresh to replace it\n";
                        ++errors;
                    }
                } else if (level.valid) {
                    std::cout << level.columns << 'x' << level.rows << " | " << level.arcSeconds
                              << " arc-seconds | worldwide\n";
                } else {
                    std::cout << "invalid\n";
                    ++errors;
                }
            }
            for (const auto& provider : chart::reliefProviders()) {
                std::cout << provider.key << " | " << local.sourceTiles[static_cast<std::size_t>(provider.id)]
                          << " cached raster tiles | " << provider.coverage << '\n';
            }
            std::cout << local.sourceBytes << " B source cache\n"
                      << "Normalized terrain | " << normalized.rows << " tiles | " << normalized.bytes << " B\n";
            if (verify) std::cout << errors << " invalid relief entries\n";
            return errors == 0 ? 0 : 1;
        }
        case ReliefCommand::prune: {
            const auto result = chart::pruneNormalizedTerrain(cache, options.diskCacheMiB * mebibyte);
            std::cout << "Pruned " << result.rows << " normalized terrain tiles (" << result.bytes << " B reclaimed)\n";
            return 0;
        }
    }
    return 1;
}

void printBasemapStatus(const std::filesystem::path& cache) {
    const auto sources = chart::installedBasemapSources(cache);
    const chart::BasemapMeshStore meshes(cache);
    std::uintmax_t preparedBytes{};
    for (const auto level : basemapResolutions) {
        const auto source = std::ranges::find(sources, level, &chart::BasemapSource::resolution);
        std::cout << chart::basemapResolutionName(level) << " | source ";
        if (source == sources.end()) std::cout << "missing";
        else {
            std::cout << source->version << " (" << source->sourceBytes << " B";
            if (source->archiveBytes) std::cout << ", archive " << source->archiveBytes << " B";
            std::cout << ')';
        }
        std::cout << " | prepared ";
        if (meshes.available(level)) {
            const auto stats = meshes.statistics(level);
            preparedBytes += stats.preparedBytes;
            std::cout << meshes.version(level) << " (" << stats.preparedBytes << " B, " << stats.pages
                      << " land pages, " << stats.frames << " frames)";
            if (source != sources.end() && source->fingerprint != meshes.sourceFingerprint(level)) {
                std::cout << " | update awaiting preparation";
            }
        } else {
            std::cout << "missing";
        }
        std::cout << '\n';
    }
    const auto storage = chart::basemapSourceStorage(cache);
    std::cout << "Basemap storage | sources " << storage.sourceBytes << " B | prepared " << preparedBytes
              << " B | temporary " << storage.temporaryBytes + chart::preparedBasemapTemporaryBytes(cache) << " B\n";
}

void reportBasemapSourceProgress(const chart::BasemapSourceProgress& progress) {
    using Phase = chart::BasemapSourcePhase;
    std::osyncstream line(std::clog);
    if (progress.phase == Phase::catalogue) {
        line << "Checking the OpenCPN basemap catalogue" << std::endl;
        return;
    }
    line << "Basemap " << chart::basemapResolutionName(progress.resolution) << " | ";
    switch (progress.phase) {
        case Phase::catalogue: break;
        case Phase::downloading: line << "downloading archive"; break;
        case Phase::extracting: line << "extracting archive"; break;
        case Phase::validating: line << "validating shapefiles"; break;
        case Phase::publishing: line << "installing validated source"; break;
        case Phase::installed: line << "source installed"; break;
    }
    if (progress.bytes || progress.totalBytes) {
        constexpr double mib = 1024.0 * 1024.0;
        line << " | " << std::fixed << std::setprecision(1) << progress.bytes / mib;
        if (progress.totalBytes) line << '/' << progress.totalBytes / mib;
        line << " MiB";
    }
    if (progress.elapsed > std::chrono::steady_clock::duration::zero()) {
        line << " | " << std::fixed << std::setprecision(1)
             << std::chrono::duration<double>(progress.elapsed).count() << " s";
    }
    line << std::endl;
    if (const auto& profile = progress.archiveProfile) {
        const auto seconds = [](std::chrono::steady_clock::duration duration) {
            return std::chrono::duration<double>(duration).count();
        };
        line << "Basemap extraction profile | " << chart::basemapResolutionName(progress.resolution)
             << std::defaultfloat << std::setprecision(6)
             << " | archive " << progress.bytes << " B | extracted " << profile->outputBytes
             << " B | read " << seconds(profile->readTime) << " s | XZ decode " << seconds(profile->decodeTime)
             << " s | SHA-256 " << seconds(profile->hashTime) << " s | write " << seconds(profile->writeTime)
             << " s | sync " << seconds(profile->syncTime) << " s | read-ahead "
             << (profile->readAhead ? "on" : "off") << " | XZ decoders " << profile->decoders << std::endl;
    }
}

void prepareBasemapSources(const Options& options, chart::WorkerPool& preparation,
                           std::span<const chart::BasemapSource> sources) {
    const auto elapsed = [](std::chrono::nanoseconds time) {
        return std::chrono::duration<double>(time).count();
    };
    for (std::size_t i = 0; i < sources.size(); ++i) {
        const auto& source = sources[i];
        const auto level = chart::basemapResolutionName(source.resolution);
        const auto stats = chart::prepareBasemap(options.sources.cacheDirectory, source, preparation,
            *options.sources.resources, {}, [&](const chart::BasemapPreparationProgress& progress) {
                using Stage = chart::BasemapPreparationProgress::Stage;
                std::osyncstream line(std::clog);
                line << "Basemap [" << i + 1 << '/' << sources.size() << "] " << level << " | ";
                switch (progress.stage) {
                    case Stage::reading:
                        line << "preparing meshes";
                        if (progress.featuresRead || progress.totalFeatures) {
                            line << " | " << progress.featuresRead;
                            if (progress.totalFeatures) line << '/' << progress.totalFeatures;
                            line << " source features read";
                        }
                        break;
                    case Stage::finishing: line << "finishing queued meshes"; break;
                    case Stage::publishing: line << "syncing and publishing mesh database"; break;
                }
                line << std::endl;
            });
        std::cout << "Basemap preparation | resolution " << level << " | "
                  << (stats.reused ? "reused" : "built") << " | version " << source.version
                  << " | " << stats.pages << " land pages | " << stats.frames << " frames | "
                  << stats.preparedBytes << " B prepared | " << elapsed(stats.elapsed) << " s" << std::endl;
        if (options.rendering.profile && !stats.reused) {
            std::clog << "Basemap preparation profile | " << level << " | archive " << source.archiveBytes
                      << " B | source " << source.sourceBytes << " B | " << stats.vertices << " vertices | "
                      << stats.vertices / 3 << " triangles | peak working " << stats.peakWorkingBytes
                      << " B | source read " << elapsed(stats.sourceRead) << " s | clipping "
                      << elapsed(stats.clipping) << " s | triangulation " << elapsed(stats.triangulation)
                      << " s | compression " << elapsed(stats.compression) << " s | disk write "
                      << elapsed(stats.diskWrite) << " s\n";
        }
    }
}

// Publication callbacks can arrive hundreds of cells at a time. Sample
// independently so a blocked group still reports workers and outstanding I/O.
void sampleCachedEnc(std::stop_token stop, const chart::WorkerPool& pool) {
    using namespace chart::prep;
    std::mutex mutex;
    std::condition_variable_any wake;
    std::unique_lock lockGuard(mutex);
    const auto start = std::chrono::steady_clock::now();
#ifndef _WIN32
    const auto cpu = std::clock();
#endif
#ifdef __linux__
    const auto before = Session::written();
#endif
    while (!stop.stop_requested()) {
        wake.wait_for(lockGuard, stop, std::chrono::seconds(15), [] { return false; });
        if (stop.stop_requested()) break;
        const auto jobs = pool.snapshot();
        const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
        std::osyncstream line(std::clog);
        line << "ENC live | " << static_cast<unsigned>(elapsed.count()) << " s | workers "
             << jobs.running << '/' << jobs.upperConcurrency << " | writers " << active.load();
#ifndef _WIN32
        const auto now = std::clock();
        if (cpu != std::clock_t(-1) && now >= cpu)
            line << " | average CPU cores " << double(now - cpu) / CLOCKS_PER_SEC / elapsed.count();
#endif
#ifdef __linux__
        const auto bytes = Session::written();
        if (bytes >= before) line << " | written MiB " << (bytes - before) / (1 << 20);
#endif
        line << " | completed/running/summed-ms";
        for (auto* c : {&extract, &decode, &mesh, &fileSync, &directorySync, &groupSync, &commit,
                        &activate, &memory, &chart::prep::lock, &writerWait}) {
            line << " | " << c->name << ' ' << c->calls.load() << '/' << c->running.load()
                 << '/' << c->ns.load() / 1000000;
        }
        line << std::endl;
    }
}

void prepareCachedEnc(const Options& options, chart::WorkerPool& preparation) {
    chart::prep::Session profileSession(options.rendering.profile);
    const auto started = std::chrono::steady_clock::now();
#ifndef _WIN32
    const auto cpuStart = std::clock();
#endif
    auto sources = options.sources;
    std::clog << "Scanning cached ENC sources" << std::endl;
    auto cached = chart::discoverCachedEncSources(sources.cacheDirectory, sources.enableNoaa, sources.providers,
                                                 {}, {}, sources.resources.get());
    sources.providerCatalogue = std::move(cached.providerCatalogue);
    sources.allowBasicPortrayal = false;
    sources.meshRequest.verifyFrames = true;
    for (const auto& error : cached.errors) std::cerr << error << '\n';

    struct Archive {
        std::string id;
        std::uintmax_t bytes;
        const chart::OseaSlice* slice{};
    };
    std::vector<Archive> archiveSizes;
    archiveSizes.reserve(cached.archives.size());
    for (const auto& [id, archive] : cached.archives) {
        std::error_code error;
        // OSEA slices have known sizes and offsets within immutable packs.
        if (sources.providerCatalogue) {
            const auto row = sources.providerCatalogue->find(id);
            if (row != sources.providerCatalogue->end() && row->second.osea) {
                archiveSizes.push_back({id, row->second.osea->length, row->second.osea.get()});
                continue;
            }
        }
        const auto bytes = std::filesystem::file_size(archive, error);
        archiveSizes.push_back({id, error ? 0 : bytes});
    }
    // Read neighbouring OSEA slices together for sequential pack I/O and
    // locality in the feature R-tree. Start large packs and outliers early.
    std::ranges::stable_sort(archiveSizes, [](const Archive& a, const Archive& b) {
        if (std::max(a.bytes, b.bytes) >= (1U << 20)) return a.bytes > b.bytes;
        const auto rank = [](const Archive& entry) {
            return entry.slice ? entry.slice->pack->bytes : entry.bytes;
        };
        if (rank(a) != rank(b)) return rank(a) > rank(b);
        if (!a.slice || !b.slice) return a.slice && !b.slice;
        if (a.slice->pack->id != b.slice->pack->id) return a.slice->pack->id < b.slice->pack->id;
        return a.slice->offset < b.slice->offset;
    });
    std::vector<std::string> cells;
    cells.reserve(archiveSizes.size());
    for (auto& archive : archiveSizes) cells.push_back(std::move(archive.id));
#ifdef BBN_HAS_FEATURE_DATABASE
    // With only retired generations left, warmCached never opens a writer.
    // Check the schema and binding without opening a writer.
    if (cells.empty() && cached.errors.empty()) {
        const auto database = sources.featureDatabase.empty() ? sources.cacheDirectory / "features.sqlite"
                                                               : sources.featureDatabase;
        const auto inventory = sources.cacheDirectory / "chart-inventory.sqlite";
        if (std::filesystem::is_regular_file(database) && std::filesystem::is_regular_file(inventory)) {
            const chart::FeatureStore index(database, chart::FeatureStore::Mode::readOnly,
                {.resources = sources.resources, .inventory = inventory});
        }
    }
#endif
    if (!cells.empty()) {
        std::clog << "Checking " << cells.size() << " cached ENC cell(s) with up to "
                  << preparation.size() << " workers\n";
    }

    chart::ChartLoader loader(preparation, chart::ChartLoader::Purpose::preparation);
    std::size_t completed = 0;
    std::size_t ready = 0;
    std::vector<std::string> deferred;
    const auto progress = [&](const std::string& cell, std::string_view status, std::string_view detail = {}) {
        std::osyncstream line(std::clog);
        line << '[' << ++completed << '/' << cells.size() << "] " << cell << ' ' << status;
        if (!detail.empty()) line << " (" << detail << ')';
        line << std::endl;
    };
    const auto report = [&](const std::string& cell, std::exception_ptr error, bool retry) {
        if (!error) {
            ++ready;
            progress(cell, "ready");
            return;
        }
        try {
            std::rethrow_exception(error);
        } catch (const chart::ResourcePressure& failure) {
            if (retry) {
                deferred.push_back(cell);
                std::osyncstream(std::clog) << cell << " queued for a retry after parallel preparation ("
                                            << failure.what() << ')' << std::endl;
            } else {
                progress(cell, "failed", failure.what());
            }
        } catch (const std::exception& failure) {
            progress(cell, "failed", failure.what());
        }
    };
    std::jthread sampler;
    if (options.rendering.profile && !cells.empty())
        sampler = std::jthread(sampleCachedEnc, std::cref(preparation));
    const auto parallelStart = std::chrono::steady_clock::now();
    loader.warmCached(sources, {}, cells, [&](const auto& cell, auto error) { report(cell, error, true); },
                      {}, chart::Priority::visibleChart);
    const auto retryStart = std::chrono::steady_clock::now();
    // Retry memory-limited cells individually after the parallel jobs have finished.
    for (const auto& cell : deferred) {
        loader.warmCached(sources, {}, std::span(&cell, 1),
            [&](const auto& id, auto error) { report(id, error, false); }, {}, chart::Priority::visibleChart);
    }
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
    if (options.rendering.profile) {
        const std::chrono::duration<double> scan = parallelStart - started;
        const std::chrono::duration<double> parallel = retryStart - parallelStart;
        std::clog << "Cached ENC profile | scan " << scan.count() << " s | parallel " << parallel.count()
                  << " s | " << deferred.size() << " serial retries in " << (elapsed - scan - parallel).count() << " s";
#ifndef _WIN32
        // Windows clock() measures wall time. POSIX reports CPU time across threads.
        const auto cpuEnd = std::clock();
        if (cpuStart != std::clock_t(-1) && cpuEnd >= cpuStart && elapsed.count() > 0) {
            std::clog << " | average CPU cores " << (double(cpuEnd) - cpuStart) / CLOCKS_PER_SEC / elapsed.count();
        }
#endif
        std::clog << '\n';
    }
    std::cout << "Cached ENC meshes ready: " << ready << '/' << cells.size() << " (" << elapsed.count() << " s)\n";
    if (ready != cells.size() || !cached.errors.empty()) {
        throw std::runtime_error("Some cached ENC sources could not be prepared");
    }
}

void prepareCachedRelief(const Options& options, chart::WorkerPool& preparation) {
    const auto started = std::chrono::steady_clock::now();
    std::clog << "Scanning cached elevation rasters" << std::endl;
    const auto& sources = options.sources;
    const bool worldwide = std::ranges::any_of(options.reliefProviders, [](bool enabled) { return enabled; });
    const auto outcome = chart::prepareCachedRelief(preparation, sources.cacheDirectory, sources.resources,
        [&](std::size_t completed, std::size_t count, std::string_view label) {
            std::osyncstream line(std::clog);
            line << '[' << completed << '/' << count << "] relief " << label << std::endl;
        }, {}, options.reliefProviders);
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
    std::cout << "Cached regional terrain ready: " << outcome.ready << '/'
              << outcome.total << " (" << elapsed.count() << " s)\n";
    std::cout << "Regional terrain preparation | built " << outcome.built << " | reused " << outcome.reused
              << " | skipped " << outcome.skipped << " | failed " << outcome.failed << '\n';
    if (outcome.skipped != 0) {
        std::cout << "Regional tiles left on worldwide terrain: " << outcome.skipped << '\n';
    }
    if (worldwide) {
        const chart::View world{.center = {}, .metersPerPixel = chart::worldWidth / 640.0};
        const auto tiles = chart::prepareWorldTerrain(preparation, sources.cacheDirectory,
                                                     sources.resources, world, {640, 400});
        if (tiles) {
            std::cout << "World relief grids are installed and ready for on-demand rendering | "
                      << tiles << " normalized terrain tiles ready\n";
        }
    }
    if (outcome.ready + outcome.skipped != outcome.total) {
        throw std::runtime_error("Some cached relief tiles could not be prepared");
    }
}

void reportPruned(const chart::CachePruneResult& pruned) {
    std::ostringstream message;
    message << "Pruned " << pruned.entries << " unused cache entr" << (pruned.entries == 1 ? "y" : "ies") << " ("
            << std::fixed << std::setprecision(1) << static_cast<double>(pruned.bytes) / (1024.0 * 1024.0)
            << " MiB)\n";
    std::clog << message.str();
}

void pruneDaily(const std::filesystem::path& cacheDirectory) {
    try {
        if (const auto pruned = chart::pruneCacheOncePerDay(cacheDirectory); pruned && pruned->entries > 0) {
            reportPruned(*pruned);
        }
    } catch (const std::exception& error) {
        std::clog << "Cache pruning skipped: " << error.what() << '\n';
    }
}

} // namespace

int main(int argc, char** argv) {
    try {
        chart::platform::initializeRuntime();
#ifdef _WIN32
        SDL_SetMainReady();
#endif
        chart::ui::selectLanguage();
        auto options = parse(argc, argv);
        if (options.help) {
            std::cout << usage;
            return 0;
        }
        if (options.hydroTides || options.hydroCurrents) {
            using namespace chart::hydro;
            const auto area = *options.hydroRegion;
            const double width = area.east - area.west;
            const chart::GeoPoint center{std::remainder(area.west + (width < 0 ? width + 360 : width) / 2, 360.),
                (area.south + area.north) / 2};
            int result{};
            if (options.hydroProvider == "canada") {
                if (!options.sources.offline)
                    std::cout << "CHS inventory " << prepareCanada(options.sources.cacheDirectory) << '\n';
                Request r{Product::tide,center};
                r.provider = Provider::canada;
                auto records = StationIndex(options.sources.cacheDirectory).nearby(r);
                for (const auto& s : records) std::cout << s.id << " " << s.name << " " << s.distance << " m\n";
                return records.empty() ? 1 : 0;
            }
            if (options.hydroProvider == "xtide") {
                Request r{Product::tide,center,options.hydroDays,true};
                if (options.harmonicsFile.empty()) throw std::invalid_argument("Provide --hydro-tcd FILE");
                auto count = prepareHarmonics(options.sources.cacheDirectory,options.harmonicsFile,r);
                std::cout << "Local harmonic tide series " << count << '\n';
                return count ? 0 : 1;
            }
            for (auto product : {Product::tide, Product::current}) {
                if (!(product == Product::tide ? options.hydroTides : options.hydroCurrents)) continue;
                Request request{product,center,options.hydroDays,options.sources.offline};
                if (options.hydroProvider == "norway") {
                    request.provider = Provider::norway;
                    std::cout << "Norwegian Mapping Authority, Hydrographic Service (CC BY 4.0), chart datum\n";
                }
                auto report = chart::hydro::prepare(options.sources.cacheDirectory,request);
                std::cout << (product == Product::tide ? "Tides" : "Currents") << " catalogue " << report.catalogue
                          << ", cached " << report.stations.size() << ", downloaded " << report.downloaded << std::endl;
                if (report.stations.empty()) result = 1;
            }
            return result;
        }
        if (options.listChartProviders) {
            for (const auto provider : chart::activeChartProviders) {
                const auto& descriptor = chart::chartProvider(provider);
                const bool enabled = provider == chart::ChartProvider::noaa ? options.sources.enableNoaa :
                    std::ranges::find(options.sources.providers, provider) != options.sources.providers.end();
                std::cout << descriptor.id << "  " << descriptor.title << "  " << descriptor.product
                          << "  " << (enabled ? (options.sources.automaticRegionalProviders &&
                              provider != chart::ChartProvider::noaa ? "automatic" : "enabled") : "disabled")
                          << "  " << descriptor.terms << '\n';
                if (provider == chart::ChartProvider::openseamap) {
                    for (auto region : chart::oseaRegions) {
                        const auto status = chart::readRefreshStatus(
                            chart::oseaCataloguePath(options.sources.cacheDirectory, region));
                        std::cout << "  " << chart::oseaProvider(region).title;
                        if (status.lastSuccess != chart::RefreshTime{}) std::cout << " last checked " << status.lastSuccess;
                        if (!status.failure.empty()) std::cout << " check failed " << status.failure;
                        std::cout << '\n';
                    }
                    continue;
                }
                const auto catalogue = provider == chart::ChartProvider::noaa
                    ? options.sources.cacheDirectory / "noaa" / "catalog-v1.txt"
                    : chart::providerCataloguePath(options.sources.cacheDirectory, provider);
                const auto status = chart::readRefreshStatus(catalogue);
                if (status.lastSuccess != chart::RefreshTime{}) std::cout << "  Last successful check " << status.lastSuccess << '\n';
                if (!status.failure.empty()) std::cout << "  Last check failed " << status.failure << '\n';
            }
            std::cout << "euris  Inland ENC  production API credentials required, adapter unavailable\n"
                         "linz  ENC via S-63  requires authorized OEM support and permits\n"
                         "kartverket  PRIMAR ENC licensed, open depth adapter unavailable\n";
            return 0;
        }
        if (options.prepareCatalogue) {
            const auto started = std::chrono::steady_clock::now();
            const auto built = chart::prepareCatalogue(options.sources.cacheDirectory, options.sources.catalogue,
                                                       options.sources.offline);
            const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
            std::cout << "Portrayal catalogue prepared in " << (options.sources.cacheDirectory / "portrayal").string()
                      << " (" << built << " atlas(es) built, " << elapsed.count() << " s)\n";
            return 0;
        }
        if (options.pruneCache) {
            reportPruned(chart::pruneCache(options.sources.cacheDirectory));
            return 0;
        }
        if (options.basemapStatus) {
            printBasemapStatus(options.sources.cacheDirectory);
            return 0;
        }
        constexpr std::size_t mebibyte = 1024 * 1024;
        const auto decoded = chart::decodedChartBudget(options.chartCacheMiB);
        // OpenCPN's XZ archives need a 64 MiB dictionary plus decoder memory.
        // Peru RAR and OSEA each reserve up to 128 MiB. Allow one decoder
        // plus its metadata when using automatic budgets on small boards.
        const bool largeDecoder = !options.managedCpuMiB && !options.basemapOnly &&
            std::ranges::any_of(options.sources.providers, [](auto provider) {
                return provider == chart::ChartProvider::peru || provider == chart::ChartProvider::openseamap;
            });
        // Optional jobs can use only 75% of the temporary budget. Leave
        // enough for one background XZ decoder even in --basemap-only.
        const bool autoBasemap = !options.managedCpuMiB && options.autoInstallBasemap();
        const auto minimumTemporary = (options.basemapInstall ? 80 : largeDecoder ? 144 : autoBasemap ? 96 : 32) * mebibyte;
        // Allow two dictionaries and one buffered 192 MiB stream on larger
        // hosts. Keep explicit limits and the smaller default on low RAM.
        const bool parallelArchives = options.basemapInstall &&
            *options.basemapInstall >= chart::BasemapResolution::high &&
            options.preparationJobs.value_or(0) != 1 && !options.managedCpuMiB;
        auto automaticTemporary = parallelArchives
            ? std::clamp(decoded, minimumTemporary, 352 * mebibyte)
            : std::clamp(decoded / 2, minimumTemporary, 192 * mebibyte);
        if (options.prepareCached && !options.preparationMiB && !options.managedCpuMiB) {
            automaticTemporary = chart::cachedPreparationBudget(automaticTemporary,
                options.preparationJobs.value_or(chart::defaultWorkerCount() + 1), chart::platform::physicalMemory());
        }
        const auto temporary = options.preparationMiB ? options.preparationMiB * mebibyte : automaticTemporary;
        const auto cpu = options.managedCpuMiB ? options.managedCpuMiB * mebibyte :
            decoded + temporary + 64 * mebibyte;
        if (cpu <= temporary) {
            throw std::invalid_argument("Managed CPU memory must allow room for decoded charts as well as preparation");
        }
        const auto gpu = (options.gpuMemoryMiB ? options.gpuMemoryMiB : options.rendering.cacheMiB + 256) * mebibyte;
        options.sources.resources = std::make_shared<chart::ResourceManager>(chart::ResourceBudgets{
            cpu, temporary, gpu, options.diskCacheMiB * mebibyte, sharedPhysicalBudget()
        });
        if (options.reliefCommand) return runReliefCommand(options);
        if (options.downloadRadius || !options.downloadProviders.empty()) {
            downloadCharts(options);
            return 0;
        }
        if (options.downloadBrazilRasterSnapshot || !options.brazilRasterDirectory.empty()) {
            if (options.downloadBrazilRasterSnapshot) {
                std::cout << "OpenCPN Brazil raster snapshot " << chart::brazilRasterSnapshotDate << std::endl;
            }
            const auto installed = options.downloadBrazilRasterSnapshot
                ? chart::importBrazilRasterSnapshot(options.sources.cacheDirectory, std::cout,
                                                   options.sources.resources.get())
                : chart::importBrazilRasterCharts(chart::discoverBrazilRasterSheets(options.brazilRasterDirectory),
                                                 options.sources.cacheDirectory, std::cout,
                                                 options.sources.resources.get());
            std::cout << "Brazil raster sheets | installed " << installed.imported
                      << " | retained " << installed.retained << " | rejected " << installed.rejected << '\n';
            if (!installed.imported && !installed.retained) return 1;
            if (!options.view) return 0;
            // Prepare only the requested camera from the installed sheets.
            // An import must never start another provider or transfer.
            options.prepareOnly = true;
            options.sources.offline = true;
            options.sources.enableNoaa = false;
            options.sources.automaticRegionalProviders = false;
            options.sources.providers = {chart::ChartProvider::brasil};
            options.sources.providerCatalogue = chart::openInstalledBrazilRasterCatalogue(options.sources.cacheDirectory);
            const auto& area = *options.view;
            chart::Bounds view{area.west, area.south, area.east, area.north};
            if (view.east < view.west) view.east += 360;
            for (const auto& [id, cell] : *options.sources.providerCatalogue) {
                if (std::ranges::any_of(cell.coverage, [&](auto footprint) {
                    return chart::providerCoverageIntersects(footprint, view);
                })) options.sources.remoteCells.push_back(id);
            }
            if (options.sources.remoteCells.empty()) {
                throw std::runtime_error("No installed Brazil raster sheets overlap the requested view");
            }
        }
        options.rendering.resources = options.sources.resources;
        if (options.overlayDemo) {
            showOverlayDemo(options);
            return 0;
        }
        const bool basemapMaintenance = options.basemapInstall || !options.basemapImport.empty() || options.prepareBasemap;
        const bool headlessPreparation = options.prepareCached || options.prepareCachedRelief ||
                                         options.prepareOnly || basemapMaintenance;
        if (!basemapMaintenance && !options.prepareCached && !options.prepareCachedRelief) {
            pruneDaily(options.sources.cacheDirectory);
        }
        const auto workerPolicy = headlessPreparation ? chart::WorkerPool::CountPolicy::headless
                                                      : chart::WorkerPool::CountPolicy::automaticLimit;
        const auto defaultWorkers = headlessPreparation ? 0U : chart::defaultWorkerCount();
        chart::WorkerPool preparation(options.preparationJobs.value_or(defaultWorkers),
                                      options.sources.resources, workerPolicy);
        if (options.rendering.profile) {
            std::clog << "Preparation workers: " << preparation.size() << '\n';
            if (options.prepareCached) {
                std::clog << "Cached preparation budget: " << temporary / mebibyte << " MiB temporary, "
                          << cpu / mebibyte << " MiB managed CPU memory\n";
            }
            if (options.preparationJobs) {
                std::clog << "Preparation worker request | " << *options.preparationJobs << " explicit";
                if (*options.preparationJobs > preparation.size()) std::clog << " | limited by viewer CPU budget";
                std::clog << '\n';
            } else {
                std::clog << "Preparation worker request | automatic\n";
            }
        }
        if (options.prepareCached) {
            std::exception_ptr basemapFailure;
            try {
                const auto sources = chart::installedBasemapSources(options.sources.cacheDirectory);
                prepareBasemapSources(options, preparation, sources);
            } catch (...) {
                basemapFailure = std::current_exception();
            }
            prepareCachedEnc(options, preparation);
            if (basemapFailure) std::rethrow_exception(basemapFailure);
        } else if (basemapMaintenance) {
            const auto& cache = options.sources.cacheDirectory;
            std::vector<chart::BasemapSource> sources;
            if (options.basemapInstall) {
                sources = chart::installBasemapSources(cache, *options.basemapInstall, options.sources.offline,
                    options.sources.refresh, {}, options.sources.resources.get(), reportBasemapSourceProgress,
                    {.downloadJobs = options.sources.downloadJobs, .profile = options.rendering.profile,
                     .decodeJobs = preparation.size()});
                std::erase_if(sources, [&](const auto& source) { return source.resolution > *options.basemapInstall; });
            } else if (!options.basemapImport.empty()) {
                sources = chart::importBasemapSources(cache, options.basemapImport, {},
                    options.sources.resources.get(), options.wrapBasemapAntimeridian);
            } else {
                sources = chart::installedBasemapSources(cache);
            }
            prepareBasemapSources(options, preparation, sources);
            if (sources.empty()) std::cout << "No basemap sources installed\n";
        } else if (options.prepareCachedRelief) {
            prepareCachedRelief(options, preparation);
        } else if (options.prepareOnly) {
            prepare(options, preparation);
            const auto disk = chart::trimChartCacheToBudget(options.sources.cacheDirectory,
                                                            options.sources.resources->snapshot().budget.diskBytes);
            options.sources.resources->observeDiskCache(disk.retainedBytes);
            options.sources.resources->recordEvictions(disk.removed.entries);
            if (disk.overBudget) std::clog << "Disposable chart cache remains above its disk quota\n";
        } else {
            show(options, preparation);
        }
        if (options.rendering.profile) reportResources(*options.sources.resources, preparation);
    } catch (const std::exception& error) {
        std::cerr << "chartplotter: " << error.what() << '\n';
        return 1;
    }
}
