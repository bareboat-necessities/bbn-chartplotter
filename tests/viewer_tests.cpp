/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "facade/runtime/viewer.hpp"
#include "facade/runtime/cached_coverage_overlay.hpp"
#include "facade/runtime/viewer_status.hpp"
#include "charts/pack_roots.hpp"
#include "ui/viewer_layers.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

using namespace chart;
using namespace chart::app;
namespace fs = std::filesystem;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Cache {
    fs::path path;

    Cache() {
        auto pattern = (fs::temp_directory_path() / "bbn-viewer-XXXXXX").string();
        if (!mkdtemp(pattern.data())) throw std::runtime_error("Could not create viewer cache");
        path = pattern;
    }

    ~Cache() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

void startup() {
    Cache cache;
    Options options;
    expect(options.autoInstallBasemap(), "Online viewers should install OSM basemaps by default");
    options.basemapAutoDownload = false;
    expect(!options.autoInstallBasemap() && options.basemapEnabled,
           "Disabling background installation must leave cached OSM enabled");
    options.basemapAutoDownload = true;
    options.basemapEnabled = false;
    expect(!options.autoInstallBasemap(), "Bundled coastline mode must not install OSM");
    options.basemapEnabled = true;
    options.snapshot = "snapshot.png";
    expect(!options.autoInstallBasemap(), "Snapshots must not start a worldwide download");
    options.snapshot.clear();
    options.frames = 1;
    expect(!options.autoInstallBasemap(), "Batch frames must not start a worldwide download");
    options.frames = 0;
    options.sources.cacheDirectory = cache.path;
    options.sources.offline = true;
    expect(!options.autoInstallBasemap(), "Offline viewers must not install basemaps");
    expect(options.packsOffline() && options.sources.portrayalOffline(), "Offline covers packs and portrayal");
    options.packsOnly = options.sources.downloadPortrayal = true;
    expect(!options.packsOffline() && !options.sources.portrayalOffline() && !options.autoInstallBasemap(),
           "Packs-only viewers may download packs and the portrayal catalogue, but no basemaps");
    options.packsOnly = options.sources.downloadPortrayal = false;
    options.sources.enableNoaa = true;
    options.sources.providers.clear();
    const Point size{800, 600};
    const View view{.center = {120, 300}, .metersPerPixel = 2, .rotation = 15, .tilt = 10};
    const auto resolve = [&] {
        auto plan = resolveStartup(options);
        selectStartupCharts(plan, options, plan.savedHome.value_or(view), size, 1);
        return plan;
    };

    writeNoaaSession(cache.path, {view, {"US5BOSCD", "US5NYCBG"}});
    const auto empty = resolve();
    expect(empty.resume && !empty.saved && !empty.followViewport && !empty.expectInitialCharts,
           "Offline startup with missing archives should discard the saved session");
    fs::create_directories(cache.path / "noaa");
    std::ofstream(cache.path / "noaa/US5BOSCD.zip").put('x');
    options.rotation = 40;
    options.tilt = 0;
    const auto resumed = resolve();
    expect(resumed.saved && resumed.saved->view == view && resumed.savedHome &&
           resumed.savedHome->rotation == 40 && resumed.savedHome->tilt == 0,
           "Camera overrides should leave the saved view intact");
    expect(resumed.sources.noaaCells == std::vector<std::string>{"US5BOSCD"} &&
           !resumed.sources.area && resumed.expectInitialCharts, "Resume should retain only installed cells");

    fs::remove(cache.path / "last-noaa-view");
    std::ofstream(cache.path / "noaa/broken.zip").put('x');
    const auto recovered = resolve();
    expect(!recovered.saved && recovered.sources.noaaCells == resumed.sources.noaaCells,
           "Offline startup should recover a valid installed archive without a session");

    writeNoaaSession(cache.path, {view, {"US5BOSCD"}});
    std::ofstream(cache.path / "noaa/catalog-v1.txt").put('x');
    const auto catalogued = resolve();
    expect(catalogued.cachedCatalog && catalogued.followViewport && catalogued.sources.area &&
           catalogued.sources.areaView && catalogued.sources.meshRequest.viewport &&
           catalogued.sources.meshRequest.viewport->metresPerPixel == 1,
           "A cached catalogue should enable viewport selection at drawable resolution");

    options.view = ChartArea{-75, 39, -72, 42};
    const auto explicitView = resolve();
    expect(!explicitView.resume && !explicitView.savedHome && explicitView.sources.optionalAreaCoverage &&
           !explicitView.expectInitialCharts, "A view alone should allow missing coverage");
    options.sources.area = ChartArea{-74, 40, -73, 41};
    const auto limited = resolve();
    expect(limited.sources.area == options.sources.area && limited.sources.areaView && limited.expectInitialCharts,
           "A separate tilted view should respect an explicit source limit");

    options.frames = 1;
    options.display.layers = layerBit(ChartLayer::coastline);
    options.sources.noaaCells.push_back("US5BOSCD");
    const auto snapshot = resolve();
    expect(snapshot.batchMode && snapshot.coastlineSnapshot && !snapshot.followViewport &&
           !hasSources(snapshot.sources), "A coastline snapshot should skip chart loading");

    options = Options{};
    options.sources.cacheDirectory = cache.path / "empty";
    options.sources.providers.clear();
    options.view = ChartArea{-74.05, 40.68, -73.98, 40.74};
    auto cold = resolveStartup(options);
    selectStartupCharts(cold, options, {.center = mercator(-74.01, 40.71), .metersPerPixel = 12}, size, 12);
    expect(cold.followViewport && !cold.cachedCatalog && cold.sources.areaView &&
           cold.sources.area == cold.sources.areaView->area && cold.sources.noaaCells.empty(),
           "An online US viewport must start catalogue selection on the first frame");

    options.sources.cacheDirectory = cache.path;
    options.sources.offline = true;
    options.frames = 1;
    options.basemapEnabled = false;
    const auto offlineView = resolve();
    expect(offlineView.batchMode && offlineView.sources.noaaCells.empty() && offlineView.sources.areaView &&
           offlineView.sources.area == offlineView.sources.areaView->area,
           "A cached NOAA snapshot should select the fitted viewport instead of the default startup cell");

    options = Options{};
    options.sources.cacheDirectory = cache.path;
    options.sources.providers = {ChartProvider::openseamap};
    options.sources.enableNoaa = false;
    options.view = ChartArea{4.1, 39, 5, 41};
    options.frames = 1;
    const View fitted{.center = mercator(4.55, 40), .metersPerPixel = 510};
    auto european = resolveStartup(options);
    selectStartupCharts(european, options, fitted, size, 510);
    expect(european.sources.areaView && european.sources.area == european.sources.areaView->area &&
           european.sources.area->east > 5, "A fitted view must include the next General sheet");
    options.sources.area = options.view;
    auto clipped = resolveStartup(options);
    selectStartupCharts(clipped, options, fitted, size, 510);
    expect(clipped.sources.area == options.view, "Explicit area must still limit European sheet selection");

    options = Options{};
    options.sources.cacheDirectory = cache.path;
    options.sources.providers = {ChartProvider::elwis};
    options.basemapOnly = true;
    expect(options.autoInstallBasemap(), "The interactive basemap-only viewer should also upgrade");
    const auto basemap = resolve();
    expect(!basemap.sources.enableNoaa && basemap.sources.providers.empty() && !basemap.followViewport &&
           !basemap.nativeSession && !basemap.expectInitialCharts, "Basemap only should disable chart providers");
}

// The first start after installing packs opens the main port of the latest one.
void installedPackHome() {
    Cache cache;
    const auto packs = cache.path / "packs";
    const auto execute = [](const fs::path& path, const char* sql) {
        const auto db = sqlite::open(path.c_str(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        sqlite::execute(db.get(), sql);
    };
    for (const auto* id : {"noaa-west", "osea-japan"}) {
        const auto root = packs / id / "r1";
        fs::create_directories(root);
        execute(root / "chart-inventory.sqlite", R"(
            CREATE TABLE head(identity,collection,active);
            CREATE TABLE revision(id INTEGER PRIMARY KEY,generation_manifest,band,source_bytes);
            CREATE TABLE part(revision,west,south,east,north,excluded);
            INSERT INTO revision VALUES(1,'m',3,900),(2,'m',4,100),(3,'m',5,500),(4,'',5,999);
            INSERT INTO head VALUES('a','installed',1),('b','installed',2),('c','installed',3),('d','installed',4);
        )");
    }
    execute(packs / "noaa-west/r1/chart-inventory.sqlite",
            "INSERT INTO part SELECT id,-120-id,30+id,-119.5-id,30.5+id,0 FROM revision;");
    execute(packs / "osea-japan/r1/chart-inventory.sqlite",
            "INSERT INTO part SELECT id,130+id,30+id,130.5+id,30.5+id,0 FROM revision;");
    execute(packs / "registry.sqlite", R"(
        CREATE TABLE active(id,revision,manifest);
        CREATE TABLE footprints(id,n);
        CREATE TABLE extent(n,w,e,s,north);
        INSERT INTO active VALUES('noaa-west','r1','{"version":2}'),('osea-japan','r1','{"version":2}');
    )");
    const auto now = fs::file_time_type::clock::now();
    const auto latest = [&](const char* id, int minutes) {
        fs::last_write_time(packs / id / "r1", now + std::chrono::minutes(minutes));
    };
    setPackRoot(packs);
    Options options;
    options.sources.cacheDirectory = cache.path / "fresh";
    options.sources.providers = {ChartProvider::openseamap};
    for (const bool offline : {false, true}) {
        options.sources.offline = offline;
        latest("osea-japan", 1);
        latest("noaa-west", 0);
        const auto japan = resolveStartup(options).requestedView;
        expect(japan && japan->west == 133 && japan->south == 33, "The start view must show the installed charts");
        latest("noaa-west", 2);
        const auto west = resolveStartup(options).requestedView;
        expect(west && west->west == -123 && west->south == 33, "The latest pack must open first");
    }
    options.view = ChartArea{1, 2, 3, 4};
    expect(resolveStartup(options).requestedView == options.view, "An explicit view must win over packs");
    options.view.reset();
    options.sources.offline = false;
    writeNoaaSession(options.sources.cacheDirectory, {{.center = {120, 300}, .metersPerPixel = 2}, {}});
    expect(!resolveStartup(options).requestedView, "The last view must win over packs");
    setPackRoot({});
}

void providerLayers() {
    Options options;
    options.sources.providers.assign(automaticChartProviders.begin(), automaticChartProviders.end());
    const auto defaults = initialProviderLayers(options);
    for (const auto provider : activeChartProviders) {
        expect(providerForLayer(providerLayerId(provider)) == provider && !providerLabel(provider).empty(),
               "Every chart provider should have a distinct, named Layers row");
        expect(defaults.charts.contains(provider) == (provider != ChartProvider::cm93),
               "Initial Layers rows must match automatic providers plus NOAA");
    }
    expect(!providerForLayer(nauticalLayerId) && !providerForLayer(noaaTilesLayerId) && !defaults.noaaTiles,
           "Online imagery and the nautical master must be independent of NOAA ENC");
    options.sources.enableNoaa = false;
    options.sources.providers = {ChartProvider::usace};
    const auto inland = initialProviderLayers(options);
    expect(inland.charts.contains(ChartProvider::usace) && !inland.charts.contains(ChartProvider::noaa) &&
           !inland.charts.contains(ChartProvider::openseamap), "Explicit providers should replace automatic ones");
    options.sources = {};
    options.portrayal = Portrayal::noaa;
    expect(initialProviderLayers(options).noaaTiles, "NOAA portrayal did not enable its online layer");
    options.portrayal.reset();
    options.sources.localInputs = {"US5TEST1.000"};
    const auto local = initialProviderLayers(options);
    expect(local.charts.contains(ChartProvider::local) && !local.charts.contains(ChartProvider::noaa),
           "A local ENC must not implicitly enable the NOAA catalogue");
}

void coveragePublication() {
    CoveragePublication update;
    const CoveragePaths lines{{{7, 51}, {7.1, 51.1}}};
    expect(update.publish(lines, false) && !update.ready(), "Partial coverage was marked ready");
    expect(update.publish({}, true) && update.paths == lines && !update.ready(),
           "A final scan with no changes must keep the last unpublished lines");
    update.paths.reset();
    update.retry = true;
    expect(!update.ready(), "Renderer rejection must keep a snapshot waiting");
    expect(update.publish(lines, true) && !update.ready(), "Retry should wait for renderer admission");
    update.paths.reset();
    update.retry = false;
    expect(update.ready(), "Accepted coverage should allow a snapshot");
    expect(update.publish({}, false) && !update.ready() && update.publish({}, true) && update.ready(),
           "Deferred extraction must report completion independently of geometry");
}

void viewerStatus() {
    View view{.center = {}, .metersPerPixel = 2};
    ActivePlan plan;
    StatusContext context{.view = view, .plan = plan, .inspection = {}, .chartsEmpty = true};
    ViewerStatus status;
    const auto check = [&](std::string_view suffix) {
        const auto actual = status.content(context).describe();
        if (actual != "Scale 1:7143 | Center 0.00000°N  0.00000°E | 2 m/px" + std::string(suffix)) {
            throw std::runtime_error("Unexpected status " + actual);
        }
    };
    check(" | Loading charts");
    status.progress = {0, 0, "Preprocessing US5BOSCD.000"};
    check(" | Preprocessing US5BOSCD.000");
    status.progress = {1, 3, "Preparing"};
    check(" | Loading charts (1/3 complete) · Preparing");
    expect(status.content(context).progress == 1. / 3, "Progress indicator lost the completion fraction");
    status.finished = true;
    check("");
    context.activity = Activity::visible;
    check(" | Updating view coverage");
    context.activity = Activity::background;
    check(" | Preparing charts in the background");
    context.activity = Activity::idle;
    ChartQuilt quilt{{"US4OTHER"}, "US5BOSCD", true};
    context.quilt = &quilt;
    check(" | Single chart US5BOSCD | Hidden charts 1");
    context.quilt = nullptr;
    plan.pending = {"US5BOSCD"};
    status.error = "failed";
    check(" | Loading charts");
    plan.pending.clear();
    plan.missing = {"US5BOSCD"};
    plan.truncated = true;
    check(" | Chart loading failed | 1 chart(s) unavailable | Chart coverage limited");
    context.chartsEmpty = false;
    check(" | Some charts could not be loaded | 1 chart(s) unavailable | Chart coverage limited");

    plan = {};
    status.error.clear();
    status.layers.providers.noaaTiles = true;
    check(" | Providers noaa-tiles");
    status.layers.providers.charts.set(ChartProvider::brasil, true);
    check(" | Providers brasil, noaa-tiles");
    status.layers.providers = {};
    status.rasterPending = true;
    check(" | Loading NOAA portrayal");
    context.offline = true;
    check("");
    status.official = true;
    check(" | NOAA S-52");
    status.rasterPending = status.official = false;
    status.requestedSafety.portrayal.safety_depth = 3.5;
    status.safetyStatus.state = SafetyPreparationState::pending;
    status.safetyStatus.required = 2;
    status.safetyStatus.prepared = 1;
    check(" | Requested depth 3.5 m | Active safety generation 0 | Safety change pending (1/2 ENCs ready, view coverage may lag)");
    status.safetyStatus.state = SafetyPreparationState::failed;
    status.safetyStatus.error = "Unavailable";
    check(" | Requested depth 3.5 m | Active safety generation 0 | Safety change failed | Unavailable");
    status.safetyInput = SafetyField::contour;
    status.safetyText = "12";
    check(" | Safety contour (m) 12_");
    status.safetyError = "Invalid depth";
    check(" | Safety contour (m) 12_ | Invalid depth");

    status = {};
    status.finished = true;
    status.layers.display.layers = layerBit(ChartLayer::coastline) | layerBit(ChartLayer::relief);
    context.menuOpen = true;
    context.inspection = "Inspecting";
    view.rotation = 45;
    view.tilt = 30;
    check(" | Layers menu | Layers coastline | Rotation 45° | Tilt 30° | Inspecting");
    context.reliefEnabled = true;
    context.reliefActive = true;
    status.draftAvailable = true;
    status.reliefLimited = 2;
    status.gpuLimitedRelief = 1;
    status.chartMemory = {3 * 1024 * 1024, 2 * 1024 * 1024, 4};
    check(" | Layers menu | Layers relief, coastline | Rotation 45° | Tilt 30° | Inspecting"
          " | Worldwide draft relief | 2 relief tile(s) waiting for CPU memory"
          " | 1 relief tile(s) limited by GPU memory | 4 chart(s) limited by memory | Chart memory 3/2 MiB");
}

void rasterScale() {
    // Two drawable pixels in each logical one, as with --ui-scale 2.
    const View view{.center = mercator(-77.156, -12.05), .metersPerPixel = 10};
    const Point size{640, 400};
    expect(rasterViewport(view, {1280, 800}, 1280, 800).dpi == 96, "An unscaled window changed the NOAA image");
    const auto scaled = rasterViewport(view, size, 1280, 800, 2);
    expect(scaled.width == 1280 && scaled.height == 800 && scaled.dpi == 192,
           "A scaled window needs the same pixels with larger symbols");
    auto turned = view;
    turned.rotation = 30;
    expect(rasterViewport(turned, size, 1280, 800, 2).dpi == 192, "Rotation changed the size of the symbols");
    expect(rasterViewport(view, size, 1280, 800).dpi == 96,
           "A dense display must not make NOAA leave out buoys and soundings");

    Options sizes;
    expect(startupMagnification(sizes, {2}).factor == 2, "The saved magnification was ignored");
    sizes.magnify = 1.5;
    expect(startupMagnification(sizes, {2}).factor == 1.5, "The option did not replace the saved magnification");

    Options options;
    ChartSources sources;
    const std::optional area{ChartArea{-77.175, -12.062, -77.137, -12.038}};
    sources.providers = {ChartProvider::peru};
    expect(startsOnRasterCharts(options, sources, area, view, size), "A view of Peru shows its sheets");
    expect(!startsOnRasterCharts(options, sources, {}, view, size), "No start area, no sheets");
    auto relief = view;
    relief.relief.mode = ReliefPresentation::exploration;
    relief.tilt = 65;
    expect(!startsOnRasterCharts(options, sources, area, relief, size), "3D relief does not show sheets");
    options.display.layers = nauticalChartLayers;
    relief.relief.mode = ReliefPresentation::automatic;
    expect(startsOnRasterCharts(options, sources, area, relief, size), "Sheets show in a tilted view without relief");
    options.display = {};
    const View boston{.center = mercator(-71, 42.3), .metersPerPixel = 10};
    expect(!startsOnRasterCharts(options, sources, ChartArea{-71.1, 42.2, -70.9, 42.4}, boston, size),
           "A view of Boston has no Peru sheets");
    sources.providers = {ChartProvider::openseamap};
    expect(!startsOnRasterCharts(options, sources, area, view, size), "Vector charts keep the requested area");
    sources.remoteCells = {"openseamap:b5_247500000_600000000"};
    expect(!startsOnRasterCharts(options, sources, {}, view, size), "A vector chart is not a sheet");
    options.portrayal = Portrayal::noaa;
    expect(startsOnRasterCharts(options, sources, area, boston, size), "NOAA's image is a raster chart");
    options.portrayal.reset();
    sources.remoteCells = {"brasil:1501"};
    expect(startsOnRasterCharts(options, sources, {}, view, size), "A selected Brazil chart is a sheet");
    options.display.layers = layerBit(ChartLayer::coastline);
    expect(!startsOnRasterCharts(options, sources, area, view, size), "A view of the coastline alone has no sheets");
}

} // namespace

int main() {
    try {
        startup();
        installedPackHome();
        providerLayers();
        coveragePublication();
        viewerStatus();
        rasterScale();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
