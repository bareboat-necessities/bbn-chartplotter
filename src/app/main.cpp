/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/background_loader.hpp"
#include "app/cached_coverage_overlay.hpp"
#include "app/layer_menu.hpp"
#include "downloader/peru_raster_catalog.hpp"
#include "charts/chart_plan.hpp"
#include "app/noaa_view_loader.hpp"
#include "app/palette_loader.hpp"
#include "app/selection_inspector.hpp"
#include "app/touch_crosshair.hpp"
#include "charts/basemap_mesh.hpp"
#include "charts/basemap_runtime.hpp"
#include "charts/basemap_sources.hpp"
#include "charts/cache.hpp"
#include "charts/cache_pruning.hpp"
#include "charts/charts.hpp"
#include "charts/inventory_store.hpp"
#include "core/navigation.hpp"
#include "enc/catalogue.hpp"
#include "noaa/noaa_cell.hpp"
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
#include "terrain/terrain_trace.hpp"
#include "util/png_snapshot.hpp"

#include <SDL.h>
#include <SDL_vulkan.h>
#include <gdal.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <list>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <syncstream>
#include <utility>

namespace {

using chart::Navigation;
using chart::Point;

enum class Portrayal { noaa, native };

enum class ReliefCommand { providers, providerInfo, world, importWorld, radius, bbox, status, verify, prune };

struct RadiusSelection {
    Point center; // Longitude and latitude in degrees.
    chart::ChartArea bounds;
    double nauticalMiles;
};

struct Options {
    chart::ChartSources sources;
    chart::RendererOptions rendering;
    chart::ChartDisplay display;
    std::optional<Portrayal> portrayal;
    std::optional<chart::NoaaArea> view;
    std::optional<chart::NoaaArea> reliefRadiusArea;
    std::optional<RadiusSelection> downloadRadius;
    std::optional<ReliefCommand> reliefCommand;
    std::optional<chart::WorldReliefResolution> worldResolution;
    std::optional<chart::ReliefProvider> reliefProviderInfo;
    std::optional<RadiusSelection> reliefDownloadRadius;
    std::optional<chart::Bounds> reliefDownloadBbox;
    std::filesystem::path worldReliefImport;
    chart::ReliefProviderSelection reliefProviders{chart::defaultReliefProviders()};
    std::optional<double> rotation;
    std::optional<double> tilt;
    std::filesystem::path snapshot;
    std::filesystem::path brazilRasterDirectory;
    std::filesystem::path basemapImport;
    std::optional<chart::BasemapResolution> basemapInstall;
    int width{1280};
    int height{800};
    int frames{};
    int pickTolerance{5};
    std::optional<unsigned> preparationJobs;
    unsigned chartCacheMiB{};
    unsigned preparationMiB{};
    unsigned gpuMemoryMiB{};
    unsigned managedCpuMiB{};
    unsigned diskCacheMiB{2048};
    chart::ReliefStyle reliefStyle;
    bool prepareOnly{};
    bool prepareCached{};
    bool prepareCachedRelief{};
    bool prepareBasemap{};
    bool basemapStatus{};
    bool basemapOnly{};
    bool wrapBasemapAntimeridian{};
    bool basemapEnabled{true};
    bool prepareRelief{};
    bool reliefEnabled{true};
    bool reliefAutoDownload{true};
    bool prepareCatalogue{};
    bool downloadBrazilRasterSnapshot{};
    bool listChartProviders{};
    bool pruneCache{};
    bool touchCrosshair{};
    bool overlayDemo{};
    bool overlayBenchmark{};
    bool help{};
    bool explicitSize{};
    bool showSoundings{true};
};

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

void reportResources(const chart::ResourceManager& resources, const chart::WorkerPool& preparation) {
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

struct BuiltInLayer {
    chart::ChartLayer layer;
    std::string_view option;
    std::string_view label;

    [[nodiscard]] constexpr std::uint64_t id() const { return static_cast<std::uint64_t>(layer); }
};

constexpr std::array builtInLayers{
    BuiltInLayer{chart::ChartLayer::relief, "relief", "3D relief"},
    BuiltInLayer{chart::ChartLayer::areas, "areas", "Chart areas"},
    BuiltInLayer{chart::ChartLayer::contours, "contours", "Contours"},
    BuiltInLayer{chart::ChartLayer::symbols, "symbols", "Chart symbols"},
    BuiltInLayer{chart::ChartLayer::soundings, "soundings", "Depth soundings"},
    BuiltInLayer{chart::ChartLayer::coverage, "coverage", "Chart coverage"},
    BuiltInLayer{chart::ChartLayer::coastline, "coastline", "Bundled coastline"},
    BuiltInLayer{chart::ChartLayer::basemapWater, "basemap-water", "Basemap water"},
    BuiltInLayer{chart::ChartLayer::basemapLand, "basemap-land", "Basemap land"},
    BuiltInLayer{chart::ChartLayer::basemapInlandWater, "basemap-inland-water", "Inland water"},
    BuiltInLayer{chart::ChartLayer::basemapCoastline, "basemap-coastline", "Basemap coastline"},
};

struct TerrainPresentationOption {
    chart::ReliefPresentation mode;
    std::string_view option;
    std::string_view label;
};

constexpr std::array terrainModes{
    TerrainPresentationOption{chart::ReliefPresentation::automatic, "auto", "Terrain follows tilt"},
    TerrainPresentationOption{chart::ReliefPresentation::standard, "standard", "Standard nautical chart"},
    TerrainPresentationOption{chart::ReliefPresentation::shaded, "shaded", "2D shaded relief"},
    TerrainPresentationOption{chart::ReliefPresentation::nautical3d, "3d", "3D with chart fills"},
    TerrainPresentationOption{chart::ReliefPresentation::exploration, "exploration", "3D terrain exploration"},
};

struct TerrainLayerOption {
    bool chart::ReliefStyle::*enabled;
    std::string_view option;
    std::string_view label;
};

constexpr std::array terrainLayers{
    TerrainLayerOption{&chart::ReliefStyle::showLand, "--relief-land", "Land relief"},
    TerrainLayerOption{&chart::ReliefStyle::showWater, "--relief-water", "Seabed relief"},
    TerrainLayerOption{&chart::ReliefStyle::showLabels, "--relief-labels", "Geographic labels"},
};

constexpr std::uint64_t terrainModeStart = std::uint64_t{1} << 48;
constexpr std::uint64_t nauticalLayerId = terrainModeStart - 1;
constexpr std::uint64_t terrainLayerStart = terrainModeStart + terrainModes.size();
constexpr std::uint64_t terrainSettingStart = terrainLayerStart + terrainLayers.size();

struct TerrainSettingOption {
    float chart::ReliefStyle::*value;
    std::string_view label;
    float minimum;
    float maximum;
    float step;
    unsigned precision;
    std::string_view unit;
};

constexpr std::array terrainSettings{
    TerrainSettingOption{&chart::ReliefStyle::landExaggeration, "Land exaggeration", 0.1F, 50, 0.5F, 1, "×"},
    TerrainSettingOption{&chart::ReliefStyle::depthExaggeration, "Seabed exaggeration", 0.1F, 50, 1, 1, "×"},
    TerrainSettingOption{&chart::ReliefStyle::shadeStrength, "Shading strength", 0, 2, 0.1F, 1, ""},
    TerrainSettingOption{&chart::ReliefStyle::lightAzimuth, "Light azimuth", 0, 360, 15, 0, "°"},
    TerrainSettingOption{&chart::ReliefStyle::lightElevation, "Light elevation", 0, 90, 5, 0, "°"},
    TerrainSettingOption{&chart::ReliefStyle::opacity, "Terrain opacity", 0, 1, 0.1F, 1, ""},
    TerrainSettingOption{&chart::ReliefStyle::lodErrorPixels, "Terrain grid spacing", 1, 24, 1, 0, " px"},
};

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
  --chart-provider ID             Enable noaa, usace, elwis, brasil or peru.
                                  Repeat to enable multiple. Replaces defaults.
                                  Default providers are NOAA, ELWIS, Brazil, Peru.
  --list-chart-providers          List providers and cached access status.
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
  --prepare-only                  Prepare the selected charts without a window.
  --prepare-cached                Build or verify cached ENC and basemap meshes.
                                  Use the same portrayal options as the viewer.
  --prepare-catalogue             Compile IHO rules and build palette atlases.
  --prune-cache                   Prune cache data unused across 30 active days.
  --download-brazil-raster-snapshot
                                  Install the OpenCPN Brazil BSB/KAP snapshot.
  --import-brazil-raster DIR      Install local Brazil BSB/KAP charts.

Basemap
  --install-basemap LEVEL         Download and prepare OSM levels through LEVEL.
                                  Choose crude, low, medium, high, full or all.
  --import-basemap DIR            Import and prepare local OpenCPN shapefiles.
  --wrap-basemap-antimeridian     Unwrap rings across 180° on basemap import.
  --prepare-basemap               Prepare installed shapefiles offline.
  --basemap-status                List installed sources and prepared meshes.
  --basemap-only                  Open the viewer with no nautical charts.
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
  --relief-light-azimuth DEG     Set light bearing clockwise from north.
  --relief-light-elevation DEG   Set light elevation above the horizon (0–90).
  --relief-opacity X             Set terrain opacity from 0 to 1 (default 1).
  --relief-lod-error PX          Set the target terrain grid spacing (1–24 pixels).
  --relief-land on|off           Toggle land relief.
  --relief-water on|off          Toggle seabed relief.
  --relief-nautical on|off       Show or hide nautical charts in every mode.
  --relief-labels on|off         Toggle geographic labels over terrain.

Portrayal and inspection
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
  Shift+L opens the Layers panel. Select layers and choose Apply.
  F9 reports chart visibility and cache usage. Esc closes the panel or viewer.

Without inputs, the viewer reopens the last view or starts at US5NYCBG.
OSM basemap © OpenStreetMap contributors, ODbL.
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

double depth(std::string_view input, std::string_view option) {
    double result{};
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size() ||
        !std::isfinite(result) || result < 0 || result > 100000000.0) {
        throw std::invalid_argument(std::string(option) + " requires a depth between 0 and 100000000 metres");
    }
    return result == 0.0 ? 0.0 : result;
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

std::string_view soundingUnitLabel(chart::SoundingUnit unit) {
    switch (unit) {
    case chart::SoundingUnit::metres: return "m";
    case chart::SoundingUnit::feet: return "ft";
    case chart::SoundingUnit::fathoms: return "fathoms";
    case chart::SoundingUnit::any: return {};
    }
    return {};
}

chart::DeclutterMode declutterMode(std::string_view name) {
    if (name == "standard") return chart::DeclutterMode::standard;
    if (name == "overview") return chart::DeclutterMode::overview;
    if (name == "full") return chart::DeclutterMode::full;
    throw std::invalid_argument("--declutter requires standard, overview or full");
}

std::string_view declutterLabel(chart::DeclutterMode mode) {
    switch (mode) {
    case chart::DeclutterMode::standard: return "Standard";
    case chart::DeclutterMode::overview: return "Overview (generalized)";
    case chart::DeclutterMode::full: return "Full (inspection)";
    }
    return {};
}

unsigned inspectionMask(std::string_view name) {
    if (name == "all") return chart::allChartLayers;
    if (name == "nautical") return chart::nauticalChartLayers;
    if (const auto layer = std::ranges::find(builtInLayers, name, &BuiltInLayer::option);
        layer != builtInLayers.end()) return chart::layerBit(layer->layer);
    throw std::invalid_argument("Unrecognized --layer value: " + std::string(name));
}

bool hasSources(const chart::ChartSources& sources) {
    return sources.area || !sources.noaaCells.empty() || !sources.remoteCells.empty() || !sources.localInputs.empty();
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
                   argument == "--relief-nautical" || argument == "--relief-labels") {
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
            options.sources.catalogueRefresh.maxAge = std::chrono::hours(integer(next(), argument, 0, 8760));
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
    if (!explicitProviders && options.downloadRadius) {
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
    if (options.downloadRadius && (hasSources(options.sources) || options.view || options.prepareOnly ||
        options.prepareCached || options.prepareCachedRelief || options.prepareCatalogue || options.pruneCache || options.listChartProviders ||
        options.downloadBrazilRasterSnapshot || !options.brazilRasterDirectory.empty() || options.overlayDemo ||
        options.portrayal == Portrayal::noaa || options.frames || !options.snapshot.empty())) {
        throw std::invalid_argument("--download-radius is a separate headless command without chart inputs, view selections, or preparation");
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
        (hasSources(options.sources) || options.view || options.prepareCatalogue || options.prepareOnly ||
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
    if (options.sources.cacheDirectory.empty()) {
        options.sources.cacheDirectory = chart::defaultCacheDirectory();
    }
    return options;
}

bool cachedNoaaArchive(const std::filesystem::path& cacheDirectory, const std::string& cell) {
    std::error_code error;
    return std::filesystem::is_regular_file(cacheDirectory / "noaa" / (cell + ".zip"), error);
}

bool hasInstalledRegionalCharts(const chart::ChartSources& sources) {
    const auto database = sources.cacheDirectory / "chart-inventory.sqlite";
    std::error_code error;
    if (!std::filesystem::is_regular_file(database, error)) return false;
    try {
        const auto installed = chart::InventoryStore(database).installedGenerations();
        return std::ranges::any_of(installed, [&](const auto& cell) {
            return std::ranges::find(sources.providers, cell.provider) != sources.providers.end() &&
                !cell.manifest.is_absolute() && std::filesystem::is_regular_file(sources.cacheDirectory / cell.manifest, error);
        });
    } catch (const std::exception& failure) {
        std::clog << "Regional chart inventory: " << failure.what() << '\n';
        return false;
    }
}

std::string defaultCell(const chart::ChartSources& sources, bool recoverOffline) {
    const std::string initial = "US5NYCBG";
    if (!recoverOffline || !sources.offline || cachedNoaaArchive(sources.cacheDirectory, initial)) return initial;

    namespace fs = std::filesystem;
    std::error_code error;
    std::optional<std::pair<fs::file_time_type, std::string>> newest;
    for (fs::directory_iterator file(sources.cacheDirectory / "noaa", error), end; !error && file != end;
         file.increment(error)) {
        std::error_code infoError;
        if (file->path().extension() != ".zip" || !file->is_regular_file(infoError)) continue;
        const auto cell = file->path().stem().string();
        try {
            if (chart::normalizeNoaaCell(cell) != cell) continue;
        } catch (const std::runtime_error&) {
            continue;
        }
        const auto time = file->last_write_time(infoError);
        const auto candidate = std::pair{time, cell};
        if (!infoError && (!newest || candidate > *newest)) newest = candidate;
    }
    return newest ? newest->second : initial;
}

struct Sdl {
    Sdl() {
        SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
        SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
        if (SDL_Init(SDL_INIT_VIDEO) != 0) {
            throw std::runtime_error(SDL_GetError());
        }
    }
    ~Sdl() { SDL_Quit(); }
};

std::string_view paletteLabel(chart::ChartPalette palette) {
    switch (palette) {
    case chart::ChartPalette::day: return "Day";
    case chart::ChartPalette::dusk: return "Dusk";
    case chart::ChartPalette::night: return "Night";
    }
    return "Unknown";
}

chart::ChartPalette nextPalette(chart::ChartPalette palette) {
    switch (palette) {
    case chart::ChartPalette::day: return chart::ChartPalette::dusk;
    case chart::ChartPalette::dusk: return chart::ChartPalette::night;
    case chart::ChartPalette::night: break;
    }
    return chart::ChartPalette::day;
}

Point windowSize(SDL_Window* window) {
    int width{};
    int height{};
    SDL_GetWindowSize(window, &width, &height);
    return {static_cast<double>(width), static_cast<double>(height)};
}

double metresPerDrawablePixel(SDL_Window* window, chart::View view, Point logical) {
    int width{}, height{};
    SDL_Vulkan_GetDrawableSize(window, &width, &height);
    if (width <= 0 || height <= 0 || logical.x <= 0 || logical.y <= 0) return view.metersPerPixel;
    return view.metersPerPixel * std::min(logical.x / width, logical.y / height);
}

chart::ChartViewport chartViewport(SDL_Window* window, chart::View view, Point logical) {
    auto result = chart::noaaViewport(view, logical);
    if (result.meshViewport) result.meshViewport->metresPerPixel = metresPerDrawablePixel(window, view, logical);
    return result;
}

struct Finger {
    SDL_TouchID device;
    SDL_FingerID id;
    Point position;
};

Point midpoint(Point a, Point b) {
    return {(a.x + b.x) * 0.5, (a.y + b.y) * 0.5};
}

double distance(Point a, Point b) {
    return std::hypot(a.x - b.x, a.y - b.y);
}

class Interaction {
public:
    Interaction(SDL_Window* window, chart::Bounds home, bool exactView, bool fixedSnapshot,
                std::optional<chart::View> savedHome, double initialRotation, double initialTilt,
                bool reliefEnabled, chart::ReliefStyle reliefStyle)
        : window_(window), home_(home), savedHome_(savedHome), initialRotation_(initialRotation),
          initialTilt_(initialTilt), exactView_(exactView), fixedSnapshot_(fixedSnapshot) {
        navigation_.setReliefStyle(reliefStyle);
        navigation_.setReliefEnabled(reliefEnabled);
        if (savedHome_) savedHome_->relief = reliefStyle;
        fitHome(windowSize(window_));
    }

    enum class Action { none, redraw, resize, navigate, palette, pick, nextPick,
                        clearPick, associations, quit };

    void setHome(chart::Bounds home, bool fit) {
        home_ = home;
        if (fit) {
            fitHome(windowSize(window_));
        }
    }

    Action handle(const SDL_Event& event) {
        if (event.type == SDL_QUIT) {
            return Action::quit;
        }
        if (event.type == SDL_WINDOWEVENT) {
            return windowEvent(event.window.event);
        }
        if (event.type == SDL_KEYDOWN) {
            return key(event.key.keysym.sym, event.key.repeat != 0);
        }
        if (event.type == SDL_MOUSEBUTTONDOWN && event.button.which != SDL_TOUCH_MOUSEID && !dragButton_ &&
            (event.button.button == SDL_BUTTON_LEFT || event.button.button == SDL_BUTTON_RIGHT) &&
            fingers_.empty()) {
            dragButton_ = event.button.button;
            if (dragButton_ == SDL_BUTTON_LEFT) {
                mouseDown_ = Point{static_cast<double>(event.button.x), static_cast<double>(event.button.y)};
            }
            return Action::none;
        }
        if (event.type == SDL_MOUSEBUTTONUP && event.button.which != SDL_TOUCH_MOUSEID &&
            event.button.button == dragButton_) {
            dragButton_ = 0;
            const Point position{static_cast<double>(event.button.x), static_cast<double>(event.button.y)};
            const auto down = std::exchange(mouseDown_, std::nullopt);
            if (down && distance(*down, position) <= tapSlop) {
                pickPosition_ = position;
                return Action::pick;
            }
            return Action::none;
        }
        if (event.type == SDL_MOUSEMOTION && event.motion.which != SDL_TOUCH_MOUSEID &&
            dragButton_ && (event.motion.state & SDL_BUTTON(dragButton_))) {
            Point motion{static_cast<double>(event.motion.xrel), static_cast<double>(event.motion.yrel)};
            if (mouseDown_) {
                const Point position{static_cast<double>(event.motion.x), static_cast<double>(event.motion.y)};
                if (distance(*mouseDown_, position) <= tapSlop) return Action::none;
                motion = {position.x - mouseDown_->x, position.y - mouseDown_->y};
                mouseDown_.reset();
            }
            if (dragButton_ == SDL_BUTTON_RIGHT) {
                orientDrag(motion);
            } else {
                navigation_.pan(motion);
            }
            return Action::navigate;
        }
        if (event.type == SDL_MOUSEWHEEL && event.wheel.which != SDL_TOUCH_MOUSEID && fingers_.empty()) {
            int x{};
            int y{};
#if SDL_VERSION_ATLEAST(2, 26, 0)
            x = event.wheel.mouseX;
            y = event.wheel.mouseY;
#else
            SDL_GetMouseState(&x, &y);
#endif
            const double sign = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0 : 1.0;
            const double steps = sign * event.wheel.preciseY;
            if (steps != 0.0) {
                navigation_.zoom(std::exp2(-steps * 0.25), {static_cast<double>(x), static_cast<double>(y)});
                return Action::navigate;
            }
        }
        if (event.type == SDL_FINGERDOWN || event.type == SDL_FINGERUP || event.type == SDL_FINGERMOTION) {
            return touch(event.tfinger);
        }
        return Action::none;
    }

    chart::View view() const { return navigation_.view(); }
    void setReliefStyle(chart::ReliefStyle style) {
        if (savedHome_) savedHome_->relief = style;
        navigation_.setReliefStyle(style);
    }
    Point pickPosition() const { return pickPosition_; }
    void cancelGesture() {
        dragButton_ = 0;
        mouseDown_.reset();
        touchDown_.reset();
        fingers_.clear();
    }

private:
    static constexpr double tapSlop = 5;

    void fitHome(Point viewport) {
        if (savedHome_) {
            navigation_.restore(*savedHome_, viewport);
        } else {
            navigation_.fit(home_, viewport, exactView_ ? 1.0 : 0.88, initialRotation_, initialTilt_);
        }
    }

    void orientDrag(Point motion) {
        const auto viewport = navigation_.viewport();
        navigation_.orient(180.0 * motion.x / viewport.x, -90.0 * motion.y / viewport.y,
                           {viewport.x * 0.5, viewport.y * 0.5});
    }

    Action windowEvent(Uint8 event) {
        switch (event) {
        case SDL_WINDOWEVENT_CLOSE:
            return Action::quit;
        case SDL_WINDOWEVENT_FOCUS_LOST:
            dragButton_ = 0;
            mouseDown_.reset();
            touchDown_.reset();
            fingers_.clear();
            return Action::none;
        case SDL_WINDOWEVENT_SIZE_CHANGED:
        case SDL_WINDOWEVENT_DISPLAY_CHANGED:
        case SDL_WINDOWEVENT_RESTORED:
        case SDL_WINDOWEVENT_MAXIMIZED:
            if (fixedSnapshot_) {
                fitHome(windowSize(window_));
            } else {
                navigation_.setViewport(windowSize(window_));
            }
            return Action::resize;
        case SDL_WINDOWEVENT_EXPOSED:
            return Action::redraw;
        default:
            return Action::none;
        }
    }

    Action key(SDL_Keycode pressed, bool repeat) {
        const auto viewport = navigation_.viewport();
        const Point center{viewport.x * 0.5, viewport.y * 0.5};
        const double step = std::min(viewport.x, viewport.y) * 0.12;
        switch (pressed) {
        case SDLK_ESCAPE:
            return repeat ? Action::none : Action::quit;
        case SDLK_F11:
            if (repeat) {
                return Action::none;
            }
            if (SDL_SetWindowFullscreen(window_,
                    SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN_DESKTOP ? 0 :
                    SDL_WINDOW_FULLSCREEN_DESKTOP) != 0) {
                std::cerr << "Fullscreen unavailable: " << SDL_GetError() << '\n';
                return Action::none;
            }
            navigation_.setViewport(windowSize(window_));
            return Action::resize;
        case SDLK_HOME:
            fitHome(viewport);
            break;
        case SDLK_MINUS:
        case SDLK_KP_MINUS:
            navigation_.zoom(std::sqrt(2.0), center);
            break;
        case SDLK_EQUALS:
        case SDLK_PLUS:
        case SDLK_KP_PLUS:
            navigation_.zoom(std::numbers::sqrt2 / 2.0, center);
            break;
        case SDLK_LEFT:
            navigation_.pan({step, 0.0});
            break;
        case SDLK_RIGHT:
            navigation_.pan({-step, 0.0});
            break;
        case SDLK_UP:
            navigation_.pan({0.0, step});
            break;
        case SDLK_DOWN:
            navigation_.pan({0.0, -step});
            break;
        case SDLK_q:
            navigation_.orient(-15, 0, center);
            break;
        case SDLK_e:
            navigation_.orient(15, 0, center);
            break;
        case SDLK_w:
            navigation_.orient(0, 5, center);
            break;
        case SDLK_s:
            navigation_.orient(0, -5, center);
            break;
        case SDLK_r: {
            const auto view = navigation_.view();
            navigation_.orient(-view.rotation, -view.tilt, center);
            break;
        }
        case SDLK_p:
            return repeat ? Action::none : Action::palette;
        case SDLK_TAB:
            return repeat ? Action::none : Action::nextPick;
        case SDLK_DELETE:
            return repeat ? Action::none : Action::clearPick;
        case SDLK_a:
            return repeat ? Action::none : Action::associations;
        default:
            return Action::none;
        }
        return Action::navigate;
    }

    Action touch(const SDL_TouchFingerEvent& event) {
        if (event.touchId == SDL_MOUSE_TOUCHID || !std::isfinite(event.x) || !std::isfinite(event.y) ||
            (!fingers_.empty() && fingers_.front().device != event.touchId)) {
            return Action::none;
        }
        const auto current = std::ranges::find_if(fingers_, [&](const Finger& finger) {
            return finger.device == event.touchId && finger.id == event.fingerId;
        });
        const auto viewport = navigation_.viewport();
        const Point position{event.x, event.y};
        auto pixels = [&](Point normalized) {
            return Point{normalized.x * viewport.x, normalized.y * viewport.y};
        };
        if (event.type == SDL_FINGERDOWN) {
            dragButton_ = 0;
            mouseDown_.reset();
            if (current == fingers_.end()) {
                if (fingers_.empty()) touchDown_ = position;
                else touchDown_.reset();
                fingers_.push_back({event.touchId, event.fingerId, position});
            }
            return Action::none;
        }
        if (current == fingers_.end()) {
            return Action::none;
        }
        if (event.type == SDL_FINGERUP) {
            fingers_.erase(current);
            const auto down = std::exchange(touchDown_, std::nullopt);
            if (down && fingers_.empty() && distance(pixels(*down), pixels(position)) <= tapSlop) {
                pickPosition_ = pixels(position);
                return Action::pick;
            }
            return Action::none;
        }
        if (fingers_.size() == 1) {
            const auto previous = touchDown_.value_or(current->position);
            current->position = position;
            if (touchDown_ && distance(pixels(previous), pixels(position)) <= tapSlop) return Action::none;
            touchDown_.reset();
            navigation_.pan(pixels({position.x - previous.x, position.y - previous.y}));
            return Action::navigate;
        }

        if (fingers_.size() >= 3) {
            const auto previous = current->position;
            current->position = position;
            if (current >= fingers_.begin() + 3) return Action::none;
            // SDL reports one finger per event. This is the change in the
            // centroid of the first three fingers, even during staggered motion.
            orientDrag(pixels({(position.x - previous.x) / 3.0, (position.y - previous.y) / 3.0}));
            return Action::navigate;
        }

        const auto first = pixels(fingers_[0].position);
        const auto second = pixels(fingers_[1].position);
        current->position = position;
        const auto movedFirst = pixels(fingers_[0].position);
        const auto movedSecond = pixels(fingers_[1].position);
        const double before = distance(first, second);
        const double after = distance(movedFirst, movedSecond);
        constexpr double pinchThreshold = 8.0;
        const double factor = before > pinchThreshold && after > pinchThreshold ? before / after : 1.0;
        navigation_.transform(factor, midpoint(first, second), midpoint(movedFirst, movedSecond));
        return Action::navigate;
    }

    SDL_Window* window_;
    chart::Bounds home_;
    std::optional<chart::View> savedHome_;
    double initialRotation_, initialTilt_;
    Navigation navigation_;
    bool exactView_{};
    bool fixedSnapshot_{};
    Uint8 dragButton_{};
    std::optional<Point> mouseDown_;
    std::optional<Point> touchDown_;
    Point pickPosition_;
    std::vector<Finger> fingers_;
};

struct ChartStats {
    std::size_t cells{};
    std::size_t rasterCharts{};
    std::size_t batches{};
    std::size_t triangles{};

    void add(const chart::Chart& entry) {
        if (entry.rasterPage) {
            ++rasterCharts;
            return;
        }
        ++cells;
        if (entry.geometryCounts) {
            batches += entry.geometryCounts->tiles;
            triangles += entry.geometryCounts->triangles;
            return;
        }
        batches += entry.tiles.size();
        for (const auto& tile : entry.tiles) {
            triangles += tile.vertices.size() / 3;
        }
    }

    void print() const {
        if (cells || !rasterCharts) {
            std::cout << "Ready with " << cells << " ENC cell(s), " << batches
                      << " render batches and " << triangles << " triangles" << std::endl;
        }
        if (rasterCharts) std::cout << "Ready with " << rasterCharts << " raster chart(s)" << std::endl;
    }
};

chart::Bounds initialBounds(const std::optional<chart::NoaaArea>& area) {
    if (area) {
        const auto lower = chart::mercator(area->west, area->south);
        auto upper = chart::mercator(area->east, area->north);
        if (upper.x < lower.x) {
            upper.x += chart::worldWidth;
        }
        return {lower.x, lower.y, upper.x, upper.y};
    }
    constexpr double halfWorld = chart::worldWidth * 0.5;
    return {-halfWorld, -halfWorld, halfWorld, halfWorld};
}

struct RasterViewport {
    chart::Bounds bounds;
    std::uint32_t width;
    std::uint32_t height;
};

RasterViewport rasterViewport(chart::View view, Point logical, int drawableWidth, int drawableHeight) {
    const auto bounds = chart::viewportBounds(view, logical);
    double imageWidth = drawableWidth;
    double imageHeight = drawableHeight;
    if (view.rotation != 0 || view.tilt != 0) {
        imageWidth *= (bounds.east - bounds.west) / (logical.x * view.metersPerPixel);
        imageHeight *= (bounds.north - bounds.south) / (logical.y * view.metersPerPixel);
    }
    const double scale = std::min({
        1.0, static_cast<double>(chart::maxNoaaRasterEdge) / std::max(imageWidth, imageHeight),
        std::sqrt(static_cast<double>(chart::maxNoaaRasterPixels) / (imageWidth * imageHeight))
    });
    return {bounds, static_cast<std::uint32_t>(std::max(1.0, std::floor(imageWidth * scale))),
            static_cast<std::uint32_t>(std::max(1.0, std::floor(imageHeight * scale)))};
}

void runOverlayBenchmark(chart::Renderer& renderer, const Options& options, chart::View view) {
    using namespace chart;
    constexpr OverlayId ownshipId = 1, firstTarget = 100, rasterId = 2000;
    constexpr int trackPoints = 100000, targetCount = 1000;
    constexpr unsigned imageSize = 256;
    const OverlayStyle trackStyle{color(88, 42, 138), 0, 2, 14, 0.85};
    const OverlayStyle aisStyle{color(142, 49, 16), color(230, 128, 45), 1, 12};
    const OverlayStyle ownshipStyle{color(7, 63, 135), color(21, 134, 230), 2, 22};
    const OverlayPolicy ownshipPolicy{.zOrder = 3, .priority = 100, .safetyCritical = true};
    const GeoPoint harbor{-122.425, 37.822};
    const std::array rasterCorners{GeoPoint{-122.542, 37.85}, GeoPoint{-122.484, 37.85},
                                   GeoPoint{-122.542, 37.80}, GeoPoint{-122.484, 37.80}};
    const auto raster = [&](int frame) {
        auto image = std::make_shared<OverlayImage>();
        image->width = image->height = imageSize;
        image->rgba.resize(imageSize * imageSize * 4);
        for (unsigned y = 0; y < imageSize; ++y) {
            for (unsigned x = 0; x < imageSize; ++x) {
                const auto index = 4 * (y * imageSize + x);
                image->rgba[index] = (x + frame) % imageSize;
                image->rgba[index + 1] = 95;
                image->rgba[index + 2] = y;
                image->rgba[index + 3] = 108;
            }
        }
        return DynamicOverlay{rasterId, OverlayRaster{std::move(image), rasterCorners}, {}, {.zOrder = -1}};
    };
    const auto target = [&](int index, int motion) {
        const GeoPoint position{-122.54 + 0.006 * (index % 40) + motion * 0.000001,
                                37.765 + 0.0035 * (index / 40)};
        return DynamicOverlay{firstTarget + static_cast<OverlayId>(index),
                              OverlaySymbol{position, static_cast<double>((index * 71 + motion) % 360)},
                              aisStyle, {.zOrder = 1}};
    };
    OverlayBatch setup;
    setup.upsert.reserve(targetCount + 16);
    setup.upsert.push_back({ownshipId, OverlaySymbol{harbor, 85}, ownshipStyle, ownshipPolicy});
    OverlayPolyline track;
    track.points.reserve(trackPoints);
    for (int i = 0; i < trackPoints; ++i) {
        track.points.push_back({-122.56 + 0.25 * i / trackPoints,
                                37.75 + 0.017 * std::sin(i * 0.003)});
    }
    setup.upsert.push_back({2, std::move(track), trackStyle, {}});
    for (int i = 0; i < 8; ++i) {
        const auto latitude = 37.79 + i * 0.006;
        setup.upsert.push_back({10 + static_cast<OverlayId>(i),
                                OverlayPolyline{{{-122.54, latitude}, {-122.48, latitude + 0.014},
                                                 {-122.41, latitude + 0.008}, {-122.35, latitude + 0.014}}},
                                trackStyle, {}});
    }
    setup.upsert.push_back({18, OverlayCircle{harbor, 1852}, trackStyle, {}});
    setup.upsert.push_back({19, OverlayPoint{harbor}, trackStyle, {}});
    setup.upsert.push_back({20, OverlayText{harbor, "SIMULATED TRAFFIC", {8, -13}}, trackStyle, {}});
    for (int i = 0; i < targetCount; ++i) setup.upsert.push_back(target(i, 0));
    setup.upsert.push_back(raster(0));
    renderer.applyOverlayBatch(std::move(setup));

    const auto present = [&](View camera) {
        for (;;) {
            SDL_Event event{};
            while (SDL_PollEvent(&event)) {
                if (event.type == SDL_QUIT || (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_ESCAPE)) return false;
            }
            if (renderer.draw(camera)) return true;
            SDL_Delay(10);
        }
    };
    const auto frames = options.frames ? options.frames : 60;
    constexpr std::array phases{"ownship", "one_ais_target", "raster", "pan"};
    std::cout << "Overlay benchmark targets=" << targetCount << " track_points=" << trackPoints
              << " raster_edge=" << imageSize << " frames_per_phase=" << frames << '\n';
    for (std::size_t phase = 0; phase < phases.size(); ++phase) {
        // Populate both fence-owned buffers before deriving per-phase deltas.
        for (int warm = 0; warm < 3; ++warm) if (!present(view)) return;
        const auto before = renderer.geometryActivity();
        const auto started = std::chrono::steady_clock::now();
        std::size_t limited{};
        auto camera = view;
        for (int frame = 1; frame <= frames; ++frame) {
            if (phase == 0) {
                const auto position = geodesicDirect(harbor, 85, 2.0 * frame);
                renderer.applyOverlayBatch({{{ownshipId, OverlaySymbol{position, 85 + frame * 0.125},
                                             ownshipStyle, ownshipPolicy}}, {}});
            } else if (phase == 1) {
                renderer.applyOverlayBatch({{target(540, frame)}, {}});
            } else if (phase == 2) {
                renderer.applyOverlayBatch({{raster(frame)}, {}});
            } else {
                camera.center.x = view.center.x + frame * view.metersPerPixel * 0.04;
            }
            if (!present(camera)) return;
            limited = std::max(limited, renderer.visibilityReport().resourceLimitedOverlays);
        }
        const auto end = renderer.geometryActivity();
        const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        std::cout << "Overlay phase=" << phases[phase] << " frame_ms=" << elapsed / frames
                  << " apply_ms=" << (end.overlayUpdateMilliseconds - before.overlayUpdateMilliseconds) / frames
                  << " project_ms=" << (end.overlayProjectionMilliseconds - before.overlayProjectionMilliseconds) / frames
                  << " meshes_rebuilt=" << end.overlayRebuiltMeshes - before.overlayRebuiltMeshes
                  << " vertices_rebuilt=" << end.overlayRebuiltVertices - before.overlayRebuiltVertices
                  << " vertex_bytes_uploaded=" << end.overlayVertexUploadBytes - before.overlayVertexUploadBytes
                  << " image_bytes_uploaded=" << end.overlayImageUploadBytes - before.overlayImageUploadBytes
                  << " draws_per_frame=" << static_cast<double>(end.overlayDrawCalls - before.overlayDrawCalls) / frames
                  << " chart_uploads=" << end.chartUploads - before.chartUploads
                  << " relief_uploads=" << end.reliefUploads - before.reliefUploads
                  << " resource_limited=" << limited << '\n';
    }
    const auto memory = options.rendering.resources->snapshot();
    std::cout << "Overlay benchmark peak_managed_cpu_bytes=" << memory.peakCpuBytes
              << " peak_managed_gpu_bytes=" << memory.peakGpuBytes << '\n';
    if (!options.snapshot.empty()) {
        renderer.requestSnapshot();
        if (!present(view)) return;
        const auto snapshot = renderer.takeSnapshot();
        if (!snapshot) throw std::runtime_error("Vulkan did not return the overlay benchmark snapshot");
        writePngSnapshot(options.snapshot, *snapshot);
    }
}

void showOverlayDemo(const Options& options) {
    using namespace chart;
    const Sdl sdl;
    using Window = std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)>;
    Window window(SDL_CreateWindow("BBN Chartplotter | Simulated overlay demo",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, options.width, options.height,
        SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI), SDL_DestroyWindow);
    if (!window) throw std::runtime_error(SDL_GetError());
    Renderer renderer(window.get(), options.rendering);
    SelectionInspector inspector(options.pickTolerance, options.rendering.resources);
    TouchCrosshair crosshair(options.touchCrosshair);
    const NoaaArea bay{-122.61, 37.72, -122.25, 37.89};
    Interaction interaction(window.get(), initialBounds(options.view.value_or(bay)), options.view.has_value(),
                            !options.snapshot.empty(), {}, options.rotation.value_or(0), options.tilt.value_or(0),
                            options.reliefEnabled, options.reliefStyle);

    if (options.overlayBenchmark) {
        runOverlayBenchmark(renderer, options, interaction.view());
        return;
    }

    const GeoPoint harbor{-122.425, 37.822};
    const std::array waypoints{GeoPoint{-122.526, 37.816}, harbor, GeoPoint{-122.355, 37.843}};
    const OverlayStyle route{color(90, 37, 153), color(90, 37, 153), 2, 9, 0.92};
    const OverlayStyle ring{color(0, 94, 110), 0, 1.25, 12, 0.75};
    OverlayBatch setup;
    setup.upsert = {
        {1, OverlayPolyline{{waypoints.begin(), waypoints.end()}}, route, {}},
        {2, OverlaySymbol{waypoints[0], 0, OverlayGlyph::diamond}, route, {}},
        {3, OverlaySymbol{waypoints[1], 0, OverlayGlyph::diamond}, route, {}},
        {4, OverlaySymbol{waypoints[2], 0, OverlayGlyph::diamond}, route, {}},
        {5, OverlayText{waypoints[0], "WP 1", {8, -13}}, route, {}},
        {6, OverlayText{waypoints[2], "WP 3", {8, -13}}, route, {}},
        {7, OverlayAnnotation{{90, 24}, "SIMULATED TRAFFIC"}, {color(35, 49, 57)},
             {.pickable = false, .zOrder = 4, .collision = OverlayCollision::reserve}}
    };
    renderer.applyOverlayBatch(std::move(setup));

    const auto started = std::chrono::steady_clock::now();
    const bool batchMode = options.frames != 0 || !options.snapshot.empty();
    const int targetFrames = std::max(1, options.frames);
    int presented = 0;
    while (true) {
        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            crosshair.setViewport(windowSize(window.get()));
            if (crosshair.handle(event, renderer, inspector)) {
                interaction.cancelGesture();
                continue;
            }
            const auto action = interaction.handle(event);
            if (action == Interaction::Action::navigate || action == Interaction::Action::resize) {
                crosshair.invalidate(renderer, inspector, true);
            }
            if (action == Interaction::Action::quit) return;
            if (action == Interaction::Action::resize) renderer.resize();
            if (action == Interaction::Action::clearPick) inspector.clear(renderer);
            if (!crosshair.enabled()) {
                if (action == Interaction::Action::pick) inspector.select(renderer, interaction.pickPosition());
                if (action == Interaction::Action::nextPick) inspector.next(renderer);
            }
        }
        if (SDL_GetWindowFlags(window.get()) & SDL_WINDOW_MINIMIZED) {
            SDL_Delay(32);
            continue;
        }
        const double elapsed = batchMode ? presented * 0.5 :
            std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        const double heading = std::fmod(85 + 12 * elapsed, 360);
        const auto ownship = geodesicDirect(harbor, heading, 1300);
        const auto targetA = geodesicDirect(harbor, std::fmod(190 + 9 * elapsed, 360), 3000);
        const auto targetB = geodesicDirect(harbor, std::fmod(310 - 6 * elapsed, 360), 4250);
        const OverlayStyle ownshipStyle{color(7, 63, 135), color(21, 134, 230), 2, 22};
        const OverlayStyle traffic{color(142, 49, 16), color(230, 128, 45), 2, 16};
        const OverlayPolicy ownshipPolicy{.zOrder = 3, .priority = 100, .safetyCritical = true};
        const OverlayPolicy targetPolicy{.zOrder = 2, .priority = 30, .collision = OverlayCollision::avoid};
        const OverlayPolicy targetLabelPolicy{.zOrder = 2, .priority = 20, .collision = OverlayCollision::avoid};
        OverlayBatch movement;
        movement.upsert = {
            {10, OverlayCircle{ownship, 1852}, ring, {.pickable = false}},
            {11, OverlayCircle{ownship, 3704}, ring, {.pickable = false}},
            {12, OverlayPolyline{{ownship, geodesicDirect(ownship, heading, 900)}}, ownshipStyle, ownshipPolicy},
            {13, OverlaySymbol{ownship, heading}, ownshipStyle, ownshipPolicy},
            {14, OverlaySymbol{targetA, 280 + 9 * elapsed}, traffic, targetPolicy},
            {15, OverlaySymbol{targetB, 220 - 6 * elapsed}, traffic, targetPolicy},
            {16, OverlayText{targetA, "AIS 1", {14, -21}}, traffic, targetLabelPolicy},
            {17, OverlayText{targetB, "AIS 2", {14, -21}}, traffic, targetLabelPolicy}
        };
        renderer.applyOverlayBatch(std::move(movement));
        crosshair.setViewport(windowSize(window.get()));
        crosshair.invalidate(renderer, inspector, false);
        crosshair.draw(renderer, inspector);
        const bool capture = batchMode && presented + 1 == targetFrames && !options.snapshot.empty();
        if (capture) renderer.requestSnapshot();
        const bool drawn = renderer.draw(interaction.view());
        if (drawn) crosshair.presented(renderer, inspector);
        if (drawn && batchMode && ++presented == targetFrames) {
            if (capture) {
                const auto snapshot = renderer.takeSnapshot();
                if (!snapshot) throw std::runtime_error("Vulkan did not return the overlay snapshot");
                writePngSnapshot(options.snapshot, *snapshot);
            }
            std::cout << "Presented " << presented << " overlay demo frame(s)\n";
            return;
        }
        if (!batchMode) SDL_Delay(32);
    }
}

void show(const Options& options, chart::WorkerPool& preparation) {
    const Sdl sdl;
    int width = options.width;
    int height = options.height;
    SDL_Rect usable{};
    if (!options.explicitSize && SDL_GetDisplayUsableBounds(0, &usable) == 0) {
        width = std::min(width, std::max(160, usable.w - 32));
        height = std::min(height, std::max(160, usable.h - 48));
    }
    using Window = std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)>;
    Window window(SDL_CreateWindow("BBN Chartplotter", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                      width, height, SDL_WINDOW_VULKAN | SDL_WINDOW_ALLOW_HIGHDPI |
                      SDL_WINDOW_RESIZABLE), SDL_DestroyWindow);
    if (!window) {
        throw std::runtime_error(SDL_GetError());
    }
    SDL_SetWindowMinimumSize(window.get(), 160, 160);
    const bool batchMode = options.frames != 0 || !options.snapshot.empty();
    std::filesystem::path frameCaptureDirectory;
    if (const auto* output = std::getenv("BBN_TERRAIN_FRAME_CAPTURE"); output && *output) {
        frameCaptureDirectory = output;
        std::filesystem::create_directories(frameCaptureDirectory);
        if (!std::filesystem::is_empty(frameCaptureDirectory)) {
            throw std::invalid_argument("BBN_TERRAIN_FRAME_CAPTURE requires an empty output directory");
        }
    }
    const bool coastlineSnapshot = batchMode && options.display.layers == chart::layerBit(chart::ChartLayer::coastline);
    const bool nativeSession = !batchMode && !options.basemapOnly && options.sources.localInputs.empty() &&
                               options.portrayal != Portrayal::noaa;
    const bool resume = nativeSession && !hasSources(options.sources) && !options.view;
    auto startupSources = options.sources;
    if (options.basemapOnly) {
        startupSources.enableNoaa = false;
        startupSources.providers.clear();
    }
    const bool brazilEnabled = std::ranges::find(startupSources.providers, chart::ChartProvider::brasil) !=
        startupSources.providers.end();
    if (brazilEnabled) {
        try {
            const auto imported = chart::openInstalledBrazilRasterCatalogue(startupSources.cacheDirectory);
            if (!imported->empty()) startupSources.providerCatalogue = imported;
        } catch (const std::exception& error) {
            std::clog << "Brazil raster inventory: " << error.what() << '\n';
        }
    }
    std::error_code catalogError;
    const bool cachedCatalog = startupSources.providerCatalogue ||
        (brazilEnabled && chart::hasCachedBrazilRasterSnapshot(startupSources.cacheDirectory)) ||
        (options.sources.enableNoaa && std::filesystem::is_regular_file(
        options.sources.cacheDirectory / "noaa" / "catalog-v1.txt", catalogError)) ||
        std::ranges::any_of(options.sources.providers, [&](const auto provider) {
            return std::filesystem::is_regular_file(chart::providerCataloguePath(options.sources.cacheDirectory, provider),
                                                    catalogError);
        }) || (startupSources.offline && (hasInstalledRegionalCharts(startupSources) ||
            (std::ranges::find(startupSources.providers, chart::ChartProvider::peru) != startupSources.providers.end() &&
             !chart::cachedPeruRasterPackages(startupSources.cacheDirectory).empty())));
    auto saved = resume ? chart::readNoaaSession(options.sources.cacheDirectory) : std::nullopt;
    if (saved) {
        for (const auto& cell : saved->cells) {
            if (options.sources.enableNoaa && cachedNoaaArchive(options.sources.cacheDirectory, cell)) startupSources.noaaCells.push_back(cell);
        }
        if (options.sources.offline && !cachedCatalog && startupSources.noaaCells.empty()) saved.reset();
    }
    const auto& requestedView = options.view ? options.view : options.sources.area;
    // A camera position alone may have no installed nautical coverage.
    const bool optionalNauticalCoverage =
        (options.basemapEnabled && options.view && !hasSources(options.sources) && options.portrayal != Portrayal::noaa) ||
        (!options.display.showsNautical() && options.display.shows(chart::ChartLayer::relief) && requestedView &&
         options.sources.localInputs.empty() && options.sources.noaaCells.empty() && options.sources.remoteCells.empty());
    startupSources.optionalAreaCoverage = optionalNauticalCoverage;
    // A batch view given up front stays put, so its elevation can download
    // while the charts load.
    auto savedHome = saved ? std::optional{saved->view} : std::nullopt;
    if (savedHome) {
        savedHome->rotation = options.rotation.value_or(savedHome->rotation);
        savedHome->tilt = options.tilt.value_or(savedHome->tilt);
    }
    Interaction interaction(window.get(), initialBounds(requestedView), options.view.has_value(),
                            options.view.has_value() && !options.snapshot.empty(), savedHome,
                            options.rotation.value_or(0), options.tilt.value_or(0), options.reliefEnabled,
                            options.reliefStyle);
    // Resident decoded charts. The activation plan decides which are drawn,
    // and relief keeps every ENC source it has seen.
    std::list<std::shared_ptr<const chart::Chart>> charts;
    chart::ChartActivation activation;
    activation.activatePortrayal(options.sources.portrayalRevision);
    std::vector<chart::Bounds> bounds;
    chart::Renderer renderer(window.get(), options.rendering);
    const bool basemapEnabled = options.basemapEnabled && !coastlineSnapshot;
    std::function<void()> wakeBasemap;
    if (basemapEnabled) {
        const auto eventType = SDL_RegisterEvents(1);
        if (eventType != static_cast<Uint32>(-1)) {
            wakeBasemap = [eventType] {
                SDL_Event event{};
                event.type = eventType;
                SDL_PushEvent(&event);
            };
        }
    }
    chart::BasemapRuntime basemap(preparation, options.sources.cacheDirectory, options.sources.resources,
                                 basemapEnabled, std::move(wakeBasemap));
    renderer.setBasemapPalette(options.sources.portrayal.palette);
    const auto inspectEvent = SDL_RegisterEvents(1);
    if (inspectEvent == static_cast<Uint32>(-1)) throw std::runtime_error("Could not register ENC inspection events");
    chart::SelectionInspector inspector(options.pickTolerance, options.rendering.resources, &preparation,
        [inspectEvent] {
            SDL_Event event{};
            event.type = inspectEvent;
            SDL_PushEvent(&event);
        }, options.rendering.profile);
    chart::TouchCrosshair crosshair(options.touchCrosshair);
    chart::LayerMenu layerMenu;
    auto display = options.display;
    auto reliefStyle = options.reliefStyle;
    const auto refreshLayerMenu = [&] {
        std::vector<chart::LayerMenuEntry> entries;
        entries.reserve(1 + builtInLayers.size() + terrainModes.size() + terrainLayers.size() + terrainSettings.size());
        entries.push_back({nauticalLayerId, "Nautical charts", display.showsNautical(), true});
        for (const auto& entry : builtInLayers) {
            if (entry.layer == chart::ChartLayer::relief && !options.reliefEnabled) continue;
            const chart::ChartDisplay withoutLayer{.layers = chart::allChartLayers & ~chart::layerBit(entry.layer)};
            entries.push_back({entry.id(), std::string(entry.label), (display.layers & chart::layerBit(entry.layer)) != 0,
                               withoutLayer.inspecting()});
        }
        if (options.reliefEnabled) {
            for (std::size_t i = 0; i < terrainModes.size(); ++i) {
                const auto& mode = terrainModes[i];
                entries.push_back({terrainModeStart + i, std::string(mode.label),
                                   reliefStyle.mode == mode.mode, false, terrainModeStart});
            }
            for (std::size_t i = 0; i < terrainLayers.size(); ++i) {
                const auto& layer = terrainLayers[i];
                entries.push_back({terrainLayerStart + i, std::string(layer.label), reliefStyle.*(layer.enabled)});
            }
            for (std::size_t i = 0; i < terrainSettings.size(); ++i) {
                const auto& setting = terrainSettings[i];
                entries.push_back({.id = terrainSettingStart + i, .label = std::string(setting.label),
                    .number = chart::LayerMenuNumber{reliefStyle.*(setting.value), setting.minimum, setting.maximum,
                                                    setting.step, setting.precision, std::string(setting.unit)}});
            }
        }
        layerMenu.setEntries(entries);
    };
    refreshLayerMenu();
    renderer.setChartDisplay(display);
    const auto reportBasemap = [&] {
        const auto report = renderer.visibilityReport();
        std::clog << basemap.profileReport() << " | GPU bytes " << report.basemapGpuBytes
                  << " | presented pages " << report.visibleBasemapPages
                  << " | GPU-limited pages " << report.resourceLimitedBasemapPages << '\n';
    };
    std::cout << "Vulkan device " << renderer.deviceName() << std::endl;
    const bool followViewport = !batchMode && !options.basemapOnly && (!options.sources.localInputs.empty() ||
        !options.sources.offline || cachedCatalog || !options.sources.noaaCells.empty() ||
        !options.sources.remoteCells.empty());
    const auto camera = chart::presentationView(interaction.view(), display);
    const auto logicalSize = windowSize(window.get());
    // A fitted rectangle can end halfway down a tilted frame. Select cells
    // across the visible chart plane, including the tilt, without adding the
    // terrain displacement margin used by interactive prefetch.
    auto chartPlane = camera;
    chartPlane.relief.mode = chart::ReliefPresentation::standard;
    const auto startupView = requestedView || saved
        ? std::optional{chartViewport(window.get(), saved ? camera : chartPlane, logicalSize)} : std::nullopt;
    const bool localTerrain = chart::usesRelief(camera) && !chart::usesWorldOverview(camera, logicalSize);
    if (saved && (cachedCatalog || startupSources.noaaCells.empty())) {
        startupSources.area = startupView->area;
    }
    if (coastlineSnapshot) {
        startupSources.area.reset();
        startupSources.noaaCells.clear();
        startupSources.remoteCells.clear();
        startupSources.localInputs.clear();
    } else if (!hasSources(startupSources) && !options.basemapOnly) {
        const bool canUseCatalogue = !startupSources.offline || cachedCatalog;
        if (requestedView && canUseCatalogue &&
            ((localTerrain && startupSources.enableNoaa && cachedCatalog) ||
             !chart::chartProvidersForView(startupSources.providers, *startupView).empty())) {
            startupSources.area = localTerrain ? startupView->area : *requestedView;
        } else if (startupSources.enableNoaa && (!requestedView || options.portrayal == Portrayal::noaa ||
                                                 (batchMode && !optionalNauticalCoverage))) {
            auto cell = defaultCell(startupSources, resume);
            if (canUseCatalogue || cachedNoaaArchive(startupSources.cacheDirectory, cell)) {
                startupSources.noaaCells.push_back(std::move(cell));
            }
        }
    }
    if (startupView) {
        // Keep an explicit --area with a separate --view as a source limit.
        const bool fittedTilt = startupSources.area && !options.view && camera.tilt > 0 && startupView->maxUsageBand > 1;
        if (fittedTilt) {
            startupSources.area = startupView->area;
        }
        if (startupSources.area) startupSources.areaView = *startupView;
        if (followViewport || fittedTilt || std::ranges::any_of(startupSources.providers, chart::isRasterProvider)) {
            startupSources.meshRequest.viewport = startupView->meshViewport;
        }
    }
    const bool expectInitialCharts = hasSources(startupSources) && !optionalNauticalCoverage;
    chart::BackgroundLoader loader(preparation, std::move(startupSources), followViewport,
                                  !options.sources.noaaCells.empty() || !options.sources.remoteCells.empty(),
                                  options.chartCacheMiB, !batchMode && !options.basemapOnly);
    const auto coverageEvent = SDL_RegisterEvents(1);
    if (coverageEvent == static_cast<Uint32>(-1)) {
        throw std::runtime_error("Could not register cached chart coverage events");
    }
    chart::CachedCoverageOverlay cacheCoverage(options.sources.cacheDirectory, options.sources.resources, coverageEvent);
    const auto reliefWake = [] {
        const auto type = SDL_RegisterEvents(1);
        if (type == static_cast<Uint32>(-1)) throw std::runtime_error("Could not register elevation data events");
        return [type] {
            SDL_Event event{};
            event.type = type;
            SDL_PushEvent(&event);
        };
    };
    std::optional<chart::TerrainCanvas> terrain;
    if (options.reliefEnabled) {
        terrain.emplace(preparation, chart::TerrainCanvasOptions{
            .cacheDirectory = options.sources.cacheDirectory,
            .resources = options.sources.resources,
            .wake = reliefWake(),
            .providers = options.reliefProviders,
            .prefetchNm = options.sources.prefetchNm,
            .offline = options.sources.offline || !options.reliefAutoDownload,
            .viewportOnly = batchMode,
        });
    }
    std::optional<chart::NoaaViewLoader> noaa;
    if (options.portrayal == Portrayal::noaa) {
        const auto event = SDL_RegisterEvents(1);
        if (event == static_cast<Uint32>(-1)) {
            throw std::runtime_error("Could not register NOAA portrayal events");
        }
        noaa.emplace(options.sources.cacheDirectory, options.sources.offline, options.sources.refresh, event);
    }

    bool running = true;
    bool dirty = true;
    bool moved = false;
    bool finished = false;
    bool initialReady = false;
    bool rasterPending = false;
    bool official = false;
    bool reportedRasterError = false;
    bool reliefReady = true;
    std::size_t reliefLimited{};
    auto nextReliefMemoryReport = std::chrono::steady_clock::time_point::min();
    bool normalizedRegionalResident = false;
    bool draftAvailable = false;
    bool draftSettled = true;
    bool terrainTransitionPending = false;
    bool firstDraftFrameLogged = false;
    bool firstDetailFrameLogged = false;
    bool firstRegionalContributionLogged = false;
    bool firstSettledFrameLogged = false;
    std::optional<std::chrono::steady_clock::time_point> reliefEntered;
    // Without desired charts every resident chart is drawn, so the initial plan is current.
    bool planStale = false;
    std::optional<std::uint64_t> reportedGeneration;
    bool activeChartsChanged = false;
    chart::LoadProgress progress;
    chart::ChartMemoryStatus chartMemory;
    bool diskCacheOverBudget = false;
    std::size_t gpuLimitedTiles{};
    std::size_t gpuLimitedRelief{};
    std::map<std::string, std::string, std::less<>> coverageLimits;
    std::string error;
    const int targetFrames = std::max(1, options.frames);
    int presented = 0;
    std::string title;
    auto lastSaved = saved;
    bool reportedSaveError = false;
    bool discoveredInventory = false;
    const auto rememberView = [&](bool closing = false) {
        if (!nativeSession) return;
        const auto view = interaction.view();
        const auto viewport = chart::viewportBounds(view, windowSize(window.get()));
        chart::NoaaSession session{view, {}};
        bool hasProviderCoverage = false;
        // The charts drawn for this view, not fallbacks or other resident charts.
        for (const auto& [chart, role] : activation.plan().charts) {
            if (role == chart::ChartRole::fallback) continue;
            const auto& entry = *chart;
            const auto& bounds = entry.bounds;
            const double shift = std::round((view.center.x - bounds.center().x) / chart::worldWidth) * chart::worldWidth;
            if (viewport.intersects({bounds.west + shift, bounds.south, bounds.east + shift, bounds.north})) {
                if (entry.id().find(':') != std::string::npos) {
                    hasProviderCoverage = true;
                    continue;
                }
                session.cells.push_back(entry.name);
                if (session.cells.size() == chart::maxNoaaSessionCells) break;
            }
        }
        if (session.cells.empty() && !hasProviderCoverage) {
            if (!closing || !lastSaved) return;
            // Replacement charts may still be preparing when the window closes.
            // Save the current camera with the last confirmed restart hints.
            session.cells = lastSaved->cells;
        }
        std::ranges::sort(session.cells);
        if (lastSaved && view.center.x == lastSaved->view.center.x && view.center.y == lastSaved->view.center.y &&
            view.metersPerPixel == lastSaved->view.metersPerPixel && view.rotation == lastSaved->view.rotation &&
            view.tilt == lastSaved->view.tilt && session.cells == lastSaved->cells) return;
        try {
            chart::writeNoaaSession(options.sources.cacheDirectory, session);
            lastSaved = std::move(session);
        } catch (const std::exception& failure) {
            if (!reportedSaveError) {
                std::cerr << "Could not save NOAA view: " << failure.what() << '\n';
                reportedSaveError = true;
            }
        }
    };
    // Chart vertices hold palette tokens, so a palette change only swaps the
    // renderer's symbol atlas and token colors. No chart is rebuilt or re-uploaded.
    auto palette = options.sources.portrayal.palette;
    std::optional<chart::ChartPalette> pendingPalette;
    std::optional<chart::PaletteLoader> paletteLoader;
    std::optional<std::pair<Point, double>> attributionLayout;
    constexpr auto attributionId = std::numeric_limits<chart::OverlayId>::max();
    const auto updateAttribution = [&](bool visible, Point logical) {
        if (!visible) {
            if (attributionLayout) {
                renderer.applyOverlayBatch({{}, {attributionId}});
                attributionLayout.reset();
                dirty = true;
            }
            return;
        }
        const Point position{8, logical.y - (crosshair.enabled() ? 109 : 14)};
        const auto maxWidth = logical.x - 16;
        const auto layout = std::pair{position, maxWidth};
        if (attributionLayout == layout) return;
        auto result = renderer.applyOverlayBatch({{{attributionId,
            chart::OverlayAnnotation{position, logical.x >= 240 ? "© OpenStreetMap contributors · ODbL" :
                                     "© OpenStreetMap · ODbL", true, maxWidth},
            {chart::color(246, 249, 252), chart::color(8, 18, 24, 232), 1, 11},
            {.pickable = false, .zOrder = 89}}}, {}});
        if (result.rejected.empty()) {
            attributionLayout = layout;
            dirty = true;
        }
    };
    const auto cyclePalette = [&] {
        const auto next = nextPalette(pendingPalette.value_or(palette));
        if (next == palette) {
            pendingPalette.reset();
            return;
        }
        if (charts.empty() && !expectInitialCharts && !followViewport) {
            pendingPalette.reset();
            palette = next;
            renderer.setBasemapPalette(palette);
            dirty = true;
            return;
        }
        if (!paletteLoader) {
            const auto event = SDL_RegisterEvents(1);
            if (event == static_cast<Uint32>(-1)) {
                throw std::runtime_error("Could not register palette events");
            }
            paletteLoader.emplace(options.sources.cacheDirectory, options.sources.catalogue, event);
        }
        pendingPalette = next;
        paletteLoader->request(next);
    };
    const auto handleDisplayInput = [&](const SDL_Event& event) {
        if (event.type != SDL_KEYDOWN || event.key.repeat) return false;
        const auto key = event.key.keysym.sym;
        if (key == SDLK_u) {
            constexpr std::array next{chart::SoundingUnit::feet, chart::SoundingUnit::fathoms,
                                      chart::SoundingUnit::metres};
            display.soundingUnit = next[static_cast<std::size_t>(display.soundingUnit)];
        } else if (key == SDLK_d && options.portrayal != Portrayal::noaa) {
            constexpr std::array next{chart::DeclutterMode::overview, chart::DeclutterMode::full,
                                      chart::DeclutterMode::standard};
            display.visibility.mode = next[static_cast<std::size_t>(display.visibility.mode)];
        } else {
            return false;
        }
        renderer.setChartDisplay(display);
        dirty = true;
        return true;
    };
    chart::SafetyConfiguration requestedSafety{options.sources.portrayalRevision, options.sources.portrayal};
    chart::SafetyPreparationStatus safetyStatus{requestedSafety, requestedSafety, chart::SafetyPreparationState::active,
                                               0, 0, {}, {}, {}};
    enum class SafetyField { contour, depth };
    std::optional<SafetyField> safetyInput;
    std::string safetyText, safetyError;
    const auto safetyLabel = [](SafetyField field) {
        return field == SafetyField::contour ? "Safety contour" : "Safety depth";
    };
    const auto handleSafetyInput = [&](const SDL_Event& event) {
        const auto key = event.type == SDL_KEYDOWN ? event.key.keysym.sym : SDLK_UNKNOWN;
        if (initialReady && followViewport && options.portrayal != Portrayal::noaa &&
            (key == SDLK_F7 || key == SDLK_F8) && !event.key.repeat) {
            safetyInput = key == SDLK_F7 ? SafetyField::contour : SafetyField::depth;
            safetyText.clear();
            safetyError.clear();
            SDL_StartTextInput();
        } else if (!safetyInput) {
            return false;
        } else if (event.type == SDL_TEXTINPUT) {
            for (const char character : std::string_view(event.text.text)) {
                if (safetyText.size() < 20 && ((character >= '0' && character <= '9') || character == '.')) {
                    safetyText.push_back(character);
                }
            }
            safetyError.clear();
        } else if (key == SDLK_ESCAPE) {
            safetyInput.reset();
            SDL_StopTextInput();
        } else if (key == SDLK_BACKSPACE) {
            if (!safetyText.empty()) safetyText.pop_back();
            safetyError.clear();
        } else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
            try {
                const auto field = *safetyInput;
                const auto value = depth(safetyText, safetyLabel(field));
                auto& portrayal = requestedSafety.portrayal;
                if (field == SafetyField::contour && !portrayal.two_shades.value_or(true) &&
                    (value < portrayal.shallow_contour.value_or(0) ||
                     value > portrayal.deep_contour.value_or(std::numeric_limits<double>::infinity()))) {
                    throw std::invalid_argument("Safety contour must be between the shallow and deep contours");
                }
                auto& current = field == SafetyField::contour ? portrayal.safety_contour : portrayal.safety_depth;
                if (current != value || safetyStatus.state == chart::SafetyPreparationState::failed) {
                    current = value;
                    ++requestedSafety.revision;
                    safetyStatus = {requestedSafety, safetyStatus.effective, chart::SafetyPreparationState::pending,
                                    0, 0, {}, {}, {}};
                    loader.requestSafety(requestedSafety, chartViewport(window.get(), interaction.view(), windowSize(window.get())));
                }
                safetyInput.reset();
                SDL_StopTextInput();
            } catch (const std::invalid_argument& failure) {
                safetyError = failure.what();
            }
        } else if (key == SDLK_UNKNOWN) {
            return false;
        }
        dirty = true;
        return true;
    };
    bool inspectingVisibility = false;
    auto handle = [&](const SDL_Event& event) {
        const auto menuWasOpen = layerMenu.open();
        if (!menuWasOpen && handleSafetyInput(event)) return;
        const auto size = windowSize(window.get());
        layerMenu.setViewport(size);
        if (layerMenu.handle(event)) {
            interaction.cancelGesture();
            if (!menuWasOpen && layerMenu.open()) crosshair.cancelGesture();
            const auto previous = display;
            const auto previousReliefStyle = reliefStyle;
            for (const auto& change : layerMenu.takeChanges()) {
                if (change.id == nauticalLayerId) {
                    display.nautical = change.visible;
                    if (change.visible && !(display.layers & chart::nauticalChartLayers)) {
                        display.layers |= chart::nauticalChartLayers;
                    }
                    continue;
                }
                if (change.number && change.id >= terrainSettingStart &&
                    change.id < terrainSettingStart + terrainSettings.size()) {
                    reliefStyle.*(terrainSettings[change.id - terrainSettingStart].value) = *change.number;
                    continue;
                }
                if (change.id >= terrainLayerStart && change.id < terrainSettingStart) {
                    reliefStyle.*(terrainLayers[change.id - terrainLayerStart].enabled) = change.visible;
                    continue;
                }
                if (change.id >= terrainModeStart && change.id < terrainLayerStart) {
                    if (change.visible) {
                        reliefStyle.mode = terrainModes[change.id - terrainModeStart].mode;
                        if (reliefStyle.mode == chart::ReliefPresentation::standard) {
                            display.layers &= ~chart::layerBit(chart::ChartLayer::relief);
                        } else {
                            display.layers |= chart::layerBit(chart::ChartLayer::relief);
                        }
                    }
                    continue;
                }
                const auto layer = std::ranges::find(builtInLayers, change.id, &BuiltInLayer::id);
                if (layer == builtInLayers.end()) continue;
                const auto bit = chart::layerBit(layer->layer);
                if (change.visible && layer->layer == chart::ChartLayer::relief &&
                    !chart::usesRelief(interaction.view())) {
                    reliefStyle.mode = chart::ReliefPresentation::exploration;
                }
                if (change.visible) display.layers |= bit;
                else display.layers &= ~bit;
            }
            if (display != previous || reliefStyle != previousReliefStyle) {
                refreshLayerMenu();
                renderer.setChartDisplay(display);
                if (reliefStyle != previousReliefStyle) interaction.setReliefStyle(reliefStyle);
                if (crosshair.enabled()) crosshair.invalidate(renderer, inspector, true);
                else inspector.clear(renderer);
            }
            dirty = true;
            return;
        }
        crosshair.setViewport(size);
        if (crosshair.handle(event, renderer, inspector)) {
            interaction.cancelGesture();
            dirty = true;
            return;
        }
        if (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_F9 && !event.key.repeat) {
            int x{}, y{};
            SDL_GetMouseState(&x, &y);
            renderer.inspectVisibility({x - size.x * 0.5, size.y * 0.5 - y});
            inspectingVisibility = true;
            dirty = true;
            return;
        }
        if (handleDisplayInput(event)) {
            crosshair.invalidate(renderer, inspector, false);
            return;
        }
        switch (interaction.handle(event)) {
        case Interaction::Action::quit:
            running = false;
            break;
        case Interaction::Action::palette:
            cyclePalette();
            dirty = true;
            break;
        case Interaction::Action::resize:
            renderer.resize();
            crosshair.invalidate(renderer, inspector, true);
            dirty = true;
            break;
        case Interaction::Action::navigate:
            crosshair.invalidate(renderer, inspector, true);
            moved = true;
            [[fallthrough]];
        case Interaction::Action::redraw:
            dirty = true;
            break;
        case Interaction::Action::pick:
            if (!crosshair.enabled()) inspector.select(renderer, interaction.pickPosition());
            dirty = true;
            break;
        case Interaction::Action::nextPick:
            if (!crosshair.enabled()) inspector.next(renderer);
            dirty = true;
            break;
        case Interaction::Action::clearPick:
            inspector.clear(renderer);
            crosshair.invalidate(renderer, inspector, true);
            dirty = true;
            break;
        case Interaction::Action::associations:
            if (inspector.moreAssociations()) crosshair.refreshInspection();
            dirty = true;
            break;
        case Interaction::Action::none:
            break;
        }
    };

    std::uint64_t terrainTraceFrame{}, capturedFrames{};
    while (running) {
        const chart::terrain_trace::Frame traceFrame(terrainTraceFrame);
        SDL_Event event{};
        // The worker wakes this loop when a chart or progress update is ready.
        const bool visible = (SDL_GetWindowFlags(window.get()) & SDL_WINDOW_MINIMIZED) == 0;
        const bool chartGeometryBlocked = visible && renderer.chartGeometryUploadPending();
        const bool rasterUploadBlocked = visible && renderer.visibilityReport().resourceLimitedRasterPages != 0;
        if (!dirty || !visible) {
            const chart::terrain_trace::Scope trace("canvas_event_wait");
            const bool basemapPending = !basemap.settled();
            if (crosshair.waiting() || !finished || rasterPending || reliefLimited || !draftSettled ||
                terrainTransitionPending ||
                chartGeometryBlocked || rasterUploadBlocked ||
                basemapPending || (visible && ((basemapEnabled && !renderer.basemapViewReady()) || gpuLimitedRelief)) ||
                (batchMode && (!reliefReady || !draftSettled))) {
                const auto waitMs = terrainTransitionPending ? 16 : crosshair.waiting() || basemapPending ? 40 : 250;
                if (SDL_WaitEventTimeout(&event, waitMs)) {
                    handle(event);
                }
            } else if (const bool refreshTerrain = visible && terrain &&
                           chart::usesRelief(chart::presentationView(interaction.view(), display));
                       basemapEnabled || refreshTerrain) {
                if (SDL_WaitEventTimeout(&event, refreshTerrain ? 2000 : 4000)) handle(event);
            } else if (SDL_WaitEvent(&event)) {
                handle(event);
            } else {
                throw std::runtime_error(SDL_GetError());
            }
        }
        while (SDL_PollEvent(&event)) {
            handle(event);
        }
        if (!running) {
            break;
        }
        if (inspector.update(renderer)) {
            crosshair.refreshInspection();
            dirty = true;
        }
        if (auto update = loader.take()) {
            if (!update->charts.empty() || !update->retiredCells.empty() || update->desired) {
                crosshair.invalidate(renderer, inspector, false);
            }
            dirty = true;
            if (update->safety) {
                auto result = std::move(*update->safety);
                if (result.effective.revision != safetyStatus.effective.revision) {
                    activation.activatePortrayal(result.effective.revision);
                    planStale = true;
                }
                if (result.requested.revision == requestedSafety.revision) {
                    safetyStatus = std::move(result);
                } else {
                    safetyStatus.effective = std::move(result.effective);
                }
            }
            const bool firstChart = bounds.empty() && !discoveredInventory && !update->charts.empty();
            for (const auto& [item, status] : update->refresh) {
                if (!status.failure.empty()) std::clog << item << " refresh failed: " << status.failure << '\n';
            }
            for (const auto& cell : update->retiredCells) {
                const auto old = std::ranges::find(charts, cell, [](const auto& entry) {
                    return entry->id();
                });
                if (old != charts.end()) {
                    renderer.removeChart(**old);
                    activation.removeResident(**old);
                    charts.erase(old);
                    planStale = true;
                }
            }
            for (auto& entry : update->charts) {
                if (!initialReady || firstChart) bounds.push_back(entry.bounds);
                const auto& added = charts.emplace_back(std::make_shared<const chart::Chart>(std::move(entry)));
                renderer.addChart(added);
                activation.addResident(*added);
                planStale = true;
            }
            if (update->desired) {
                coverageLimits.clear();
                planStale |= activation.setDesired(std::move(*update->desired));
            }
            for (auto& [cell, reason] : update->resourceLimits) coverageLimits.insert_or_assign(cell, std::move(reason));
            for (const auto& [cell, generation] : update->failedCells) {
                activation.markFailed(cell, generation);
                planStale = true;
            }
            for (const auto& [cell, generation] : update->resourceLimitedCells) {
                activation.markResourceLimited(cell, generation);
                planStale = true;
            }
            if (update->finishedViewportGeneration) {
                activation.finishViewport(*update->finishedViewportGeneration);
                planStale = true;
            }
            if (update->memory) chartMemory = *update->memory;
            if (update->diskCacheOverBudget) {
                if (*update->diskCacheOverBudget && !diskCacheOverBudget) {
                    std::clog << "Disposable chart cache remains above its disk quota\n";
                }
                diskCacheOverBudget = *update->diskCacheOverBudget;
            }
            if (planStale) {
                // The renderer ignores an unchanged list, and a list it lost to
                // removeChart is restored here even if the plan looks the same.
                const auto previousRasterViewport = activation.plan().presentedRasterViewport;
                activeChartsChanged |= activation.update();
                loader.protectDisplayedCharts(activation.plan().charts);
                const auto drawOrder = activation.plan().drawOrder();
                renderer.setActiveCharts(drawOrder, activation.plan().presentedRasterViewport);
                if (terrain) {
                    std::vector<std::shared_ptr<const chart::Chart>> terrainCharts;
                    terrainCharts.reserve(drawOrder.size());
                    for (const auto* active : drawOrder) {
                        if (active->rasterPage) continue;
                        const auto owner = std::ranges::find_if(charts, [active](const auto& item) {
                            return item.get() == active;
                        });
                        if (owner != charts.end()) terrainCharts.push_back(*owner);
                    }
                    terrain->setCharts(terrainCharts);
                }
                if (update->finishedViewportGeneration && previousRasterViewport != activation.plan().presentedRasterViewport) {
                    crosshair.invalidate(renderer, inspector, false);
                }
                planStale = false;
            }
            if ((!initialReady || firstChart) && !saved && !requestedView && !update->charts.empty()) {
                interaction.setHome(chart::combinedBounds(bounds), !moved);
            }
            if (update->inventoryBounds) {
                discoveredInventory = true;
                if (!requestedView && !saved) interaction.setHome(*update->inventoryBounds, !moved);
            }
            if (update->progress) {
                progress = std::move(*update->progress);
                finished = false;
            }
            if (update->finished) {
                finished = true;
                error = std::move(update->error);
                rememberView();
                const auto& plan = activation.plan();
                if (plan.settled() && !plan.charts.empty() &&
                    (activeChartsChanged || reportedGeneration != plan.generation)) {
                    ChartStats activeStats;
                    for (const auto& entry : plan.charts) activeStats.add(*entry.chart);
                    activeStats.print();
                    activeChartsChanged = false;
                    reportedGeneration = plan.generation;
                } else if (expectInitialCharts && !coastlineSnapshot && !discoveredInventory &&
                           !initialReady && !moved && charts.empty() && error.empty()) {
                    error = "No charts were loaded";
                }
                initialReady = true;
                if (!error.empty()) {
                    if (batchMode && !optionalNauticalCoverage) {
                        throw std::runtime_error(error);
                    }
                    std::cerr << "chartplotter: " << error << '\n';
                }
            }
        }

        if (auto update = paletteLoader ? paletteLoader->take() : std::nullopt;
            update && update->palette == pendingPalette) {
            pendingPalette.reset();
            dirty = true;
            const auto prepared = std::ranges::find_if(charts, [](const auto& entry) {
                return entry->atlas != nullptr;
            });
            if (update->atlas && prepared != charts.end() && (*prepared)->atlas->layout != update->atlas->layout) {
                update->error = "its symbol layout does not match the prepared charts";
            } else if (update->atlas && !charts.empty() && prepared == charts.end()) {
                update->error = "the charts use basic portrayal, which has no palettes";
            }
            if (update->error.empty()) {
                renderer.setAtlas(*update->atlas);
                palette = update->palette;
                renderer.setBasemapPalette(palette);
                std::cout << paletteLabel(palette) << " palette" << std::endl;
            } else {
                std::cerr << paletteLabel(update->palette) << " palette unavailable: " << update->error << '\n';
            }
        }

        if (SDL_GetWindowFlags(window.get()) & SDL_WINDOW_MINIMIZED) {
            continue;
        }
        const chart::View view = chart::presentationView(interaction.view(), display);
        const auto logical = windowSize(window.get());
        if (basemap.update(view, logical, metresPerDrawablePixel(window.get(), view, logical))) {
            renderer.setBasemap(basemap.renderSet());
            dirty = true;
        }
        updateAttribution(basemap.usingOsm() && (display.layers & chart::basemapLayers) != 0, logical);
        dirty |= cacheCoverage.update(renderer, view, logical, !options.basemapOnly && !display.inspecting());
        const bool worldOverview = (!display.inspecting() || !display.showsNautical()) &&
                                   chart::usesWorldOverview(view, logical);
        const bool reliefAllowed = options.reliefEnabled && display.shows(chart::ChartLayer::relief);
        const bool reliefActive = reliefAllowed && chart::usesRelief(view);
        const bool reliefSoon = reliefAllowed && view.relief.mode == chart::ReliefPresentation::automatic &&
            view.tilt > std::max(0.0, view.relief.tiltThreshold - 15.0);
        const bool planarRelief = view.relief.mode == chart::ReliefPresentation::shaded;
        const bool detailedReliefActive = reliefActive && !worldOverview;
        if (reliefActive && !reliefEntered && (options.rendering.profile || chart::terrain_trace::enabled())) {
            reliefEntered = std::chrono::steady_clock::now();
            chart::terrain_trace::instant("terrain_presentation_started");
        }
        if (followViewport && (initialReady || moved)) {
            loader.requestViewport(chartViewport(window.get(), view, logical));
        }
        if (noaa && (worldOverview || (reliefActive && !planarRelief) || display.inspecting())) {
            noaa->suspend();
            if (official) {
                renderer.clearRaster();
                crosshair.invalidate(renderer, inspector, false);
            }
            rasterPending = false;
            official = false;
        } else if (noaa && (requestedView || !charts.empty())) {
            int drawableWidth{}, drawableHeight{};
            SDL_Vulkan_GetDrawableSize(window.get(), &drawableWidth, &drawableHeight);
            if (drawableWidth > 0 && drawableHeight > 0) {
                const auto [visibleBounds, imageWidth, imageHeight] =
                    rasterViewport(view, logical, drawableWidth, drawableHeight);
                if (noaa->request(visibleBounds, imageWidth, imageHeight)) {
                    rasterPending = true;
                }
            }
            if (auto update = noaa->take()) {
                rasterPending = false;
                dirty = true;
                if (update->raster) {
                    renderer.setRaster(*update->raster);
                    crosshair.invalidate(renderer, inspector, false);
                    official = true;
                    reportedRasterError = false;
                    if (options.frames != 0) {
                        std::cout << "Using official NOAA ENC Viewer portrayal" << std::endl;
                    }
                } else {
                    if (official) {
                        renderer.clearRaster();
                        crosshair.invalidate(renderer, inspector, false);
                    }
                    official = false;
                    if (!update->error.empty() && !reportedRasterError) {
                        std::cerr << "NOAA portrayal unavailable: " << update->error << '\n';
                        reportedRasterError = true;
                    }
                }
            }
        }
        if (terrain) {
            const auto updateTerrain = [&] {
                const auto chartActivity = rasterPending ? chart::Activity::visible : loader.activity();
                int drawableWidth{}, drawableHeight{};
                SDL_Vulkan_GetDrawableSize(window.get(), &drawableWidth, &drawableHeight);
                auto frame = terrain->update(view, logical, chartActivity, reliefActive, reliefSoon, !worldOverview,
                    {static_cast<double>(drawableWidth), static_cast<double>(drawableHeight)});
                const bool nowSettled = frame.surface.pending == 0;
                const bool draftChanged = std::exchange(draftSettled, nowSettled) != nowSettled;
                const bool detailChanged = std::exchange(reliefReady, frame.regionalReady) != frame.regionalReady;
                dirty |= batchMode && reliefActive && (draftChanged || detailChanged);
                // A denied download can recover without changing any visible
                // geometry. Refresh the title even if the camera stays still.
                dirty |= reliefActive && reliefLimited != frame.resourceLimited;
                reliefLimited = frame.resourceLimited;
                if (reliefActive && reliefLimited && options.rendering.profile &&
                    std::chrono::steady_clock::now() >= nextReliefMemoryReport) {
                    nextReliefMemoryReport = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                    const auto usage = options.sources.resources->snapshot();
                    std::clog << "Relief memory | height tiles deferred " << frame.surface.resourceLimited
                              << " | regional downloads deferred " << reliefLimited - frame.surface.resourceLimited
                              << " | CPU KiB " << usage.cpuBytes / 1024 << '/' << usage.budget.cpuBytes / 1024
                              << " | preparation KiB " << usage.temporaryBytes / 1024 << '/'
                              << usage.budget.temporaryBytes / 1024;
                    if (usage.budget.sharedBytes) {
                        std::clog << " | shared KiB " << (usage.cpuBytes + usage.gpuBytes) / 1024
                                  << '/' << usage.budget.sharedBytes / 1024;
                    }
                    std::clog << '\n';
                }
                if (frame.surface.changed || draftChanged || detailChanged) {
                    draftAvailable = !frame.surface.tiles.empty();
                    renderer.setTerrainTiles(std::move(frame.surface.tiles), !nowSettled || (detailedReliefActive && !reliefReady));
                    dirty |= reliefActive;
                }
                if (frame.regionalReadyChanged && reliefEntered && detailedReliefActive) {
                    const std::chrono::duration<double> since = std::chrono::steady_clock::now() - *reliefEntered;
                    std::clog << "Relief ready after " << since.count() << " s\n";
                    dirty = true;
                }
            };
            updateTerrain();
            if (dirty && reliefActive && !draftAvailable && renderer.prepareDrawable()) {
                // Pipeline creation overlaps coarse terrain preparation.
                // Collect a completed root before the first drawable frame.
                updateTerrain();
            }
        }
        if (!dirty && reliefActive && gpuLimitedRelief && renderer.reliefUploadMayRetry()) {
            dirty = true;
            crosshair.invalidate(renderer, inspector, false);
        }
        if (!dirty && reliefActive && renderer.terrainHierarchyMayAdvance()) dirty = true;
        if (!dirty && chartGeometryBlocked) dirty = renderer.chartGeometryUploadMayRetry();
        if (!dirty && rasterUploadBlocked) dirty = renderer.chartRasterUploadMayRetry();
        if (!dirty && basemapEnabled && !renderer.basemapViewReady()) dirty = renderer.basemapUploadMayRetry();
        dirty |= crosshair.waiting();
        if (!dirty) {
            continue;
        }
        crosshair.setViewport(logical);
        crosshair.draw(renderer, inspector);
        layerMenu.setViewport(logical);
        layerMenu.draw(renderer, !batchMode);
        const double groundMeters = chart::groundMetresPerPixel(view);
        std::ostringstream label;
        label << "BBN Chartplotter | " << std::setprecision(3) << groundMeters << " m/px";
        if (worldOverview) label << " | World overview";
        if (display.visibility.mode != chart::DeclutterMode::standard) {
            label << " | " << declutterLabel(display.visibility.mode);
        }
        if (layerMenu.open()) label << " | Layers menu";
        if (display.layers != chart::allChartLayers || !display.nautical) {
            label << " | Layers ";
            std::string_view separator;
            for (const auto& entry : builtInLayers) {
                if (entry.layer == chart::ChartLayer::relief && !options.reliefEnabled) continue;
                if (!display.shows(entry.layer)) continue;
                label << separator << entry.option;
                separator = ", ";
            }
            if (separator.empty()) label << "hidden";
        }
        if (!worldOverview && (!reliefActive || planarRelief) && !official &&
            (display.shows(chart::ChartLayer::soundings) || display.shows(chart::ChartLayer::symbols)) &&
            (display.inspecting() || display.soundingUnit != chart::SoundingUnit::metres)) {
            label << " | Depths in " << soundingUnitLabel(display.soundingUnit);
        }
        if (view.rotation != 0 || view.tilt != 0) {
            label << std::fixed << std::setprecision(0) << " | Rotation " << view.rotation << "° | Tilt "
                  << view.tilt << "°";
        }
        if (pendingPalette) {
            label << " | Loading " << chart::palette_name(*pendingPalette) << " palette";
        } else if (palette != chart::ChartPalette::day) {
            label << " | " << paletteLabel(palette) << " palette";
        }
        if (!inspector.label().empty()) label << " | " << inspector.label();
        if (rasterPending && !options.sources.offline) {
            label << " | Loading NOAA portrayal";
        } else if (official) {
            label << " | NOAA S-52";
        }
        if (reliefActive) {
            if (normalizedRegionalResident) label << " | Shaded relief";
            else if (draftAvailable) label << " | Worldwide draft relief";
            else if (reliefReady) label << " | Relief unavailable";
            if (reliefLimited) label << " | " << reliefLimited << " relief tile(s) waiting for CPU memory";
            else if (detailedReliefActive && !reliefReady) label << " | Loading relief detail";
            if (gpuLimitedRelief) label << " | " << gpuLimitedRelief << " relief tile(s) limited by GPU memory";
        }
        const auto& plan = activation.plan();
        if (!display.inspecting() && std::ranges::any_of(plan.charts, [](const auto& entry) {
                return bool(entry.chart->rasterPage);
            })) {
            label << " | BSB raster";
        }
        const bool customSafety = requestedSafety.revision || requestedSafety.portrayal.safety_depth ||
                                  requestedSafety.portrayal.safety_contour;
        if (safetyInput) {
            label << " | " << safetyLabel(*safetyInput) << " (m) " << safetyText << '_';
            if (!safetyError.empty()) label << " | " << safetyError;
        } else if (customSafety) {
            label << std::defaultfloat << std::setprecision(6);
            if (const auto depth = requestedSafety.portrayal.safety_depth) label << " | Requested depth " << *depth << " m";
            if (const auto contour = requestedSafety.portrayal.safety_contour) label << " | Requested contour " << *contour << " m";
            label << " | Active safety generation " << safetyStatus.effective.revision;
            if (safetyStatus.state == chart::SafetyPreparationState::pending) {
                label << " | Safety change pending (" << safetyStatus.prepared << '/' << safetyStatus.required
                      << " ENCs ready, view coverage may lag)";
            } else if (safetyStatus.state == chart::SafetyPreparationState::failed) {
                label << " | Safety change failed";
                if (!safetyStatus.unavailable.empty()) label << " (" << safetyStatus.unavailable.size() << " ENCs unavailable)";
                if (!safetyStatus.error.empty()) label << " | " << safetyStatus.error;
                else if (!safetyStatus.unavailable.empty()) label << " | " << safetyStatus.unavailable.begin()->second;
            } else if (finished && loader.activity() == chart::Activity::visible) {
                label << " | Updating view coverage";
            }
        }
        if (customSafety && !worldOverview && !official && !plan.charts.empty()) {
            std::optional<double> minimumContour, maximumContour, minimumDepth, maximumDepth;
            std::size_t unavailable{};
            for (const auto& active : plan.charts) {
                if (active.chart->rasterPage) continue;
                const auto& safety = active.chart->safetyPortrayal;
                if (!safety) {
                    ++unavailable;
                    continue;
                }
                minimumDepth = std::min(safety->depth, minimumDepth.value_or(safety->depth));
                maximumDepth = std::max(safety->depth, maximumDepth.value_or(safety->depth));
                if (const auto contour = safety->effectiveContour) {
                    minimumContour = std::min(*contour, minimumContour.value_or(*contour));
                    maximumContour = std::max(*contour, maximumContour.value_or(*contour));
                } else {
                    ++unavailable;
                }
            }
            const auto range = [&](std::string_view name, double minimum, double maximum) {
                label << " | " << name << ' ' << minimum;
                if (maximum != minimum) label << "–" << maximum;
                label << " m";
            };
            label << std::defaultfloat << std::setprecision(6);
            if (minimumDepth) range("Effective safety depth", *minimumDepth, *maximumDepth);
            if (minimumContour) range("Effective safety contour", *minimumContour, *maximumContour);
            if (unavailable) label << " | Safety contour unavailable for " << unavailable << " ENC(s)";
        }
        if (!finished) {
            label << " | " << (progress.total == 0 && !progress.label.empty() ? progress.label : "Loading charts");
            if (progress.total != 0) {
                label << " (" << progress.completed << '/' << progress.total << " complete)";
            }
        } else if (!plan.settled()) {
            // Loading stopped, but the current view's charts are still on their way.
            label << " | Loading charts";
        } else if (!error.empty()) {
            label << (charts.empty() ? " | Chart loading failed" : " | Some charts could not be loaded");
        }
        if (finished && plan.settled()) {
            // A settled view can still lack coverage; say so rather than look complete.
            if (!plan.missing.empty()) label << " | " << plan.missing.size() << " chart(s) unavailable";
            if (plan.truncated) label << " | Chart coverage limited";
        }
        if (const auto limited = std::max(chartMemory.limited, plan.resourceLimited.size()); limited != 0) {
            label << " | " << limited << " chart(s) limited by memory";
        }
        if (gpuLimitedTiles) label << " | " << gpuLimitedTiles << " chart tiles unavailable in GPU memory";
        if (chartMemory.budget != 0 && (options.rendering.profile || chartMemory.bytes > chartMemory.budget)) {
            constexpr std::size_t mebibyte = 1024 * 1024;
            label << " | Chart memory " << chartMemory.bytes / mebibyte << '/' << chartMemory.budget / mebibyte << " MiB";
        }
        if (diskCacheOverBudget) label << " | Disposable chart cache over quota";
        if (title != label.str()) {
            title = label.str();
            SDL_SetWindowTitle(window.get(), title.c_str());
        }
        const bool batchFrame = finished && !rasterPending && batchMode && basemap.settled() && cacheCoverage.ready() &&
                                (!detailedReliefActive || reliefReady) &&
                                (!reliefActive || (draftSettled && !terrainTransitionPending));
        const bool capturing = batchFrame && presented + 1 == targetFrames && !options.snapshot.empty();
        if (capturing) {
            if (options.portrayal == Portrayal::noaa && !worldOverview && (!reliefActive || planarRelief) && !official &&
                !display.inspecting()) {
                throw std::runtime_error("Official NOAA portrayal is unavailable for the requested snapshot");
            }
        }
        const bool recordFrame = !frameCaptureDirectory.empty();
        if (capturing || recordFrame) renderer.requestSnapshot();
        const auto terrainDrawStart = reliefActive ? chart::terrain_trace::now() : chart::terrain_trace::TimePoint{};
        const bool drew = renderer.draw(view);
        chart::terrain_trace::duration("terrain_canvas_draw", terrainDrawStart);
        if (drew) {
            const auto snapshot = capturing || recordFrame ? renderer.takeSnapshot() : std::nullopt;
            if (recordFrame) {
                if (!snapshot) throw std::runtime_error("Vulkan did not return the requested frame readback");
                chart::terrain_trace::instant("terrain_frame_capture", {}, ++capturedFrames);
                std::ostringstream name;
                name << std::setw(8) << std::setfill('0') << capturedFrames << '.'
                     << snapshot->width << 'x' << snapshot->height << ".rgba";
                std::ofstream output(frameCaptureDirectory / name.str(), std::ios::binary);
                output.exceptions(std::ios::failbit | std::ios::badbit);
                output.write(reinterpret_cast<const char*>(snapshot->rgba.data()),
                             static_cast<std::streamsize>(snapshot->rgba.size()));
                output.close();
            }
            const bool basemapTransitioned = basemap.confirmPresentation(renderer.basemapViewReady(),
                                                                          renderer.supersededBasemapPages());
            const bool cursorChanged = crosshair.presented(renderer, inspector);
            layerMenu.presented(renderer);
            const auto report = renderer.visibilityReport();
            normalizedRegionalResident = terrain && detailedReliefActive && terrain->confirmPresentation(
                [&](chart::TerrainTileId id, const chart::HeightTile* source) {
                    return renderer.presentedTerrainTile(id, source);
                });
            const bool terrainTransitionChanged =
                std::exchange(terrainTransitionPending, report.terrainTransitionPending) != report.terrainTransitionPending;
            if (reliefActive) chart::terrain_trace::instant("terrain_frame_presented", {}, report.visibleDraftRelief);
            if (reliefEntered) {
                const std::chrono::duration<double> since = std::chrono::steady_clock::now() - *reliefEntered;
                if (report.visibleDraftRelief && !firstDraftFrameLogged) {
                    chart::terrain_trace::instant("first_coarse_terrain_frame");
                    std::clog << "Relief draft first frame after " << since.count() << " s\n";
                    firstDraftFrameLogged = true;
                }
                if (!firstRegionalContributionLogged && terrain && detailedReliefActive &&
                    terrain->confirmPresentation([&](chart::TerrainTileId id, const chart::HeightTile* source) {
                        return renderer.presentedTerrainTile(id, source, true);
                    })) {
                    chart::terrain_trace::instant("first_regional_contribution_frame");
                    std::clog << "Relief regional contribution first frame after " << since.count() << " s\n";
                    firstRegionalContributionLogged = true;
                }
                if (!firstSettledFrameLogged && report.visibleDraftRelief && draftSettled &&
                    !terrainTransitionPending && (!detailedReliefActive || reliefReady)) {
                    chart::terrain_trace::instant("first_settled_terrain_frame");
                    std::clog << "Relief settled first frame after " << since.count() << " s\n";
                    firstSettledFrameLogged = true;
                }
                if (normalizedRegionalResident && !firstDetailFrameLogged) {
                    chart::terrain_trace::instant("first_admitted_regional_frame");
                    std::clog << "Relief detail first frame after " << since.count() << " s\n";
                    firstDetailFrameLogged = true;
                }
            }
            const auto limitedCharts = report.resourceLimitedTiles + report.resourceLimitedRasterPages;
            const bool limitsChanged = gpuLimitedTiles != limitedCharts || gpuLimitedRelief != report.resourceLimitedRelief;
            gpuLimitedTiles = limitedCharts;
            gpuLimitedRelief = report.resourceLimitedRelief;
            const bool basemapBlocked = report.resourceLimitedBasemapPages && !renderer.basemapViewReady();
            const bool basemapDegraded = basemapBlocked && !basemapTransitioned &&
                                         basemap.degradeForGpu(renderer.presentedBasemapPages());
            const bool confirmedBatchFrame = batchFrame && !basemapBlocked && !terrainTransitionPending;
            if (batchFrame && basemapBlocked) {
                if (!basemapTransitioned && !basemapDegraded) {
                    throw std::runtime_error("Degraded basemap coverage under the configured GPU memory budget");
                }
            }
            if (confirmedBatchFrame && (!plan.resourceLimited.empty() || limitedCharts)) {
                throw std::runtime_error("Degraded chart coverage under the configured memory budgets");
            }
            if (std::exchange(inspectingVisibility, false)) {
                std::clog << "Native visibility at " << groundMeters << " ground m/px"
                          << " | target band " << plan.targetBand << " | scale " << report.scaleTiles << " tiles"
                          << " | layers " << report.layerTiles << " tiles"
                          << " | annotation ranges " << report.annotationCandidates
                          << " | strict scale " << report.scaleAnnotations
                          << " | optional scale " << report.semanticAnnotations
                          << " | sounding density " << report.soundingDensityRejected
                          << " | rendered " << report.renderedAnnotations
                          << " | mandatory " << report.mandatoryAnnotations
                          << " | annotation budget " << report.limitedAnnotations
                          << " | coverage " << report.coveredAnnotations << " annotations"
                          << " | collision " << report.collidingAnnotations << " annotations"
                          << " | date " << report.dateFeatures << " features"
                          << " | category " << report.categoryFeatures << " features"
                          << " | resource pressure " << plan.resourceLimited.size() << " cells, "
                          << report.resourceLimitedTiles << " GPU tiles, " << report.resourceLimitedRasterPages
                          << " GPU raster pages, " << report.retainedRasterDraws << " retained raster draws, "
                          << report.resourceLimitedRelief
                          << " GPU terrain tiles, " << report.resourceLimitedOverlays << " GPU overlays\n";
                for (const auto& cell : plan.resourceLimited) {
                    const auto reason = coverageLimits.find(cell);
                    std::clog << "  " << cell << ' '
                              << (reason == coverageLimits.end() ? "managed resource pressure" : reason->second) << '\n';
                }
                if (options.portrayal != Portrayal::noaa) {
                    std::clog << "Safety portrayal generation " << safetyStatus.effective.revision;
                    if (safetyStatus.state == chart::SafetyPreparationState::pending) {
                        std::clog << " | pending generation " << requestedSafety.revision;
                    }
                    if (safetyStatus.state == chart::SafetyPreparationState::failed) {
                        std::clog << " | failed generation " << requestedSafety.revision;
                    }
                    std::clog << " | last preparation " << safetyStatus.elapsed.count() << " ms\n";
                    for (const auto& active : plan.charts) {
                        const auto& safety = active.chart->safetyPortrayal;
                        if (!safety) continue;
                        std::clog << "  " << active.chart->id() << " safety depth " << safety->depth
                                  << " m, requested contour " << safety->requestedContour << " m, selected contour ";
                        if (safety->effectiveContour) std::clog << *safety->effectiveContour << " m\n";
                        else std::clog << "unavailable\n";
                    }
                    for (const auto& [cell, reason] : safetyStatus.unavailable) std::clog << "  " << cell << ' ' << reason << '\n';
                }
                if (options.sources.resources) reportResources(*options.sources.resources, preparation);
                reportBasemap();
                for (const auto& finding : renderer.visibilityFindings()) {
                    std::clog << "  " << finding.cell << ' ';
                    switch (finding.cause) {
                    case chart::VisibilityCause::scale:
                        std::clog << "tile scale cutoff " << finding.scaleLimit << " ground m/px";
                        break;
                    case chart::VisibilityCause::sourceScamin:
                        std::clog << "producer SCAMIN 1:" << finding.scaleLimit;
                        break;
                    case chart::VisibilityCause::scaleMinimum:
                        std::clog << "S-101 scaleMinimum 1:" << finding.scaleLimit;
                        break;
                    case chart::VisibilityCause::portrayalScale:
                        std::clog << "portrayal scale limit 1:" << finding.scaleLimit;
                        break;
                    case chart::VisibilityCause::compilationScale:
                        std::clog << "compilation-scale generalization at " << finding.scaleLimit << " ground m/px";
                        break;
                    case chart::VisibilityCause::semanticScale:
                        std::clog << "semantic scale limit " << finding.scaleLimit << " ground m/px";
                        break;
                    case chart::VisibilityCause::displayMode:
                        std::clog << "overview mode limit " << finding.scaleLimit << " ground m/px";
                        break;
                    case chart::VisibilityCause::worldView: std::clog << "world view generalization"; break;
                    case chart::VisibilityCause::reliefView: std::clog << "relief view restrictions"; break;
                    case chart::VisibilityCause::layer: std::clog << "chart layer disabled"; break;
                    case chart::VisibilityCause::coverage: std::clog << "annotation under higher chart coverage"; break;
                    case chart::VisibilityCause::collision: std::clog << "annotation collision"; break;
                    case chart::VisibilityCause::soundingDensity: std::clog << "sounding grid selection"; break;
                    case chart::VisibilityCause::hiddenParent: std::clog << "associated primary symbol hidden"; break;
                    case chart::VisibilityCause::annotationBudget: std::clog << "optional annotation budget"; break;
                    }
                    std::clog << '\n';
                }
                if (options.rendering.profile) {
                    const auto counts = renderer.resourceCounts();
                    std::clog << "Terrain runtime | active=" << static_cast<int>(reliefActive)
                              << " draws=" << report.visibleDraftRelief
                              << " triangles=" << report.submittedTerrainTriangles
                              << " textures=" << counts.textures
                              << " texture_descriptor_sets=" << counts.textureDescriptorSets
                              << " terrain_textures=" << counts.terrainTextures
                              << " previous_terrain_textures=" << counts.previousTerrainTextures
                              << " retired_textures=" << counts.retiredTextures
                              << " gdal_cache_bytes=" << GDALGetCacheUsed64() << std::endl;
                }
            }
            dirty = confirmedBatchFrame || basemapTransitioned || basemapDegraded || cursorChanged || limitsChanged ||
                    (terrainTransitionPending && !report.terrainAwaitingHierarchy) || terrainTransitionChanged;
            if (confirmedBatchFrame && ++presented == targetFrames) {
                if (capturing) {
                    if (!snapshot) {
                        throw std::runtime_error("Vulkan did not return the requested snapshot");
                    }
                    chart::writePngSnapshot(options.snapshot, *snapshot);
                    std::cout << "Saved Vulkan snapshot " << options.snapshot << " ("
                              << snapshot->width << 'x' << snapshot->height << ")\n";
                    if (options.view) {
                        const auto extent = rasterViewport(view, windowSize(window.get()), snapshot->width,
                                                           snapshot->height).bounds;
                        std::cout << std::setprecision(std::numeric_limits<double>::max_digits10)
                                  << "Snapshot EPSG:3857 extent " << extent.west << ',' << extent.south
                                  << ',' << extent.east << ',' << extent.north << '\n';
                    }
                }
                if (options.frames != 0) {
                    std::cout << "Presented " << presented << " frame(s)\n";
                }
                if (options.rendering.profile) reportBasemap();
                return;
            }
        } else {
            // Out-of-date surfaces can briefly have zero drawable extent.
            SDL_Delay(16);
        }
    }
    SDL_HideWindow(window.get());
    loader.cancel();
    if (terrain) terrain->cancel();
    if (noaa) noaa->cancel();
    rememberView(true);
    if (options.rendering.profile) reportBasemap();
    if (!options.snapshot.empty()) {
        throw std::runtime_error("The window closed before the Vulkan snapshot was captured");
    }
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
    }, {}, {}, &preparation);
    if (!sources.optionalAreaCoverage && stats.cells == 0 && stats.rasterCharts == 0) {
        throw std::runtime_error("No charts were loaded");
    }
    stats.print();
    if (options.portrayal == Portrayal::noaa || steep) {
        Navigation navigation;
        navigation.setReliefStyle(options.reliefStyle);
        navigation.setReliefEnabled(options.reliefEnabled);
        const Point size{static_cast<double>(options.width), static_cast<double>(options.height)};
        const auto& requestedView = options.view ? options.view : options.sources.area;
        const auto initial = requestedView ? initialBounds(requestedView) : chart::combinedBounds(bounds);
        navigation.fit(initial, size, options.view ? 1.0 : 0.88,
                       options.rotation.value_or(0), options.tilt.value_or(0));
        const auto view = navigation.view();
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

void downloadRadius(const Options& options) {
    const auto& area = *options.downloadRadius;
    std::clog << (options.sources.offline ? "Checking cached sources within " : "Caching sources within ")
              << area.nauticalMiles << " NM of " << area.center.x << ", " << area.center.y << std::endl;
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

void prepareCachedEnc(const Options& options, chart::WorkerPool& preparation) {
    const auto started = std::chrono::steady_clock::now();
    auto sources = options.sources;
    std::clog << "Scanning cached ENC sources" << std::endl;
    auto cached = chart::discoverCachedEncSources(sources.cacheDirectory, sources.enableNoaa, sources.providers,
                                                 {}, {}, sources.resources.get());
    sources.providerCatalogue = std::move(cached.providerCatalogue);
    sources.allowBasicPortrayal = false;
    sources.meshRequest.verifyFrames = true;
    for (const auto& error : cached.errors) std::cerr << error << '\n';

    std::vector<std::pair<std::string, std::uintmax_t>> archiveSizes;
    archiveSizes.reserve(cached.archives.size());
    for (const auto& [id, archive] : cached.archives) {
        std::error_code error;
        const auto bytes = std::filesystem::file_size(archive, error);
        archiveSizes.emplace_back(id, error ? 0 : bytes);
    }
    // Give larger archives a head start so the last worker does not get
    // stuck with an expensive cell after the other workers have gone idle.
    std::ranges::stable_sort(archiveSizes, std::greater{}, &decltype(archiveSizes)::value_type::second);
    std::vector<std::string> cells;
    cells.reserve(archiveSizes.size());
    for (auto& [id, bytes] : archiveSizes) cells.push_back(std::move(id));
    if (!cells.empty()) {
        std::clog << "Checking " << cells.size() << " cached ENC cell(s) with up to "
                  << preparation.size() << " workers\n";
    }

    chart::ChartLoader loader(preparation);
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
    loader.warmCached(sources, {}, cells, [&](const auto& cell, auto error) { report(cell, error, true); },
                      {}, chart::Priority::visibleChart);
    // Retry memory-limited cells individually after the parallel jobs have finished.
    for (const auto& cell : deferred) {
        loader.warmCached(sources, {}, std::span(&cell, 1),
            [&](const auto& id, auto error) { report(id, error, false); }, {}, chart::Priority::visibleChart);
    }
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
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
        auto options = parse(argc, argv);
        if (options.help) {
            std::cout << usage;
            return 0;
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
        const auto minimumTemporary = (options.basemapInstall ? 80 : 32) * mebibyte;
        // Allow two dictionaries and one buffered 192 MiB stream on larger
        // hosts. Keep explicit limits and the smaller default on low RAM.
        const bool parallelArchives = options.basemapInstall &&
            *options.basemapInstall >= chart::BasemapResolution::high &&
            options.preparationJobs.value_or(0) != 1 && !options.managedCpuMiB;
        const auto automaticTemporary = parallelArchives
            ? std::clamp(decoded, minimumTemporary, 352 * mebibyte)
            : std::clamp(decoded / 2, minimumTemporary, 192 * mebibyte);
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
        if (options.downloadRadius) {
            downloadRadius(options);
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
            return installed.imported || installed.retained ? 0 : 1;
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
