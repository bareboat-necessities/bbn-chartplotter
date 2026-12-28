/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/world_relief.hpp"
#include "relief_fixtures.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "terrain/terrain_canvas.hpp"
#include "terrain/terrain_source.hpp"
#include "terrain/terrain_store.hpp"
#include "util/gdal_registration.hpp"

#include <gdal_priv.h>
#include <ogr_spatialref.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {

namespace fs = std::filesystem;
using namespace chart;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct TemporaryDirectory {
    TemporaryDirectory() {
        auto pattern = (fs::temp_directory_path() / "chart_api-normalized-world-XXXXXX").string();
        if (!::mkdtemp(pattern.data())) throw std::runtime_error("Cannot create terrain test directory");
        path = pattern;
    }
    ~TemporaryDirectory() {
        std::error_code error;
        fs::remove_all(path, error);
    }
    fs::path path;
};

std::int16_t elevation(const HeightTile& tile, int x, int y) {
    return tile.elevations[HeightTile::sampleIndex(x, y)];
}

void compareNeighbors(const HeightTile& west, const HeightTile& east) {
    for (int row = -1; row <= HeightTile::intervals + 1; ++row) {
        for (int offset : {-1, 0, 1}) {
            require(elevation(west, HeightTile::intervals + offset, row) == elevation(east, offset, row),
                    "Neighbor samples and halos must coincide");
        }
    }
}

void writeStandingWaterFixture(const fs::path& path, int height = -831, int columns = 5400,
                               bool knownDatum = false, bool sparse = false, bool striped = false) {
    registerGdalDrivers();
    auto* driver = GetGDALDriverManager()->GetDriverByName("GTiff");
    require(driver != nullptr, "GeoTIFF driver is required for the import fixture");
    CPLStringList options;
    options.SetNameValue("TILED", "YES");
    options.SetNameValue("COMPRESS", "DEFLATE");
    const int rows = columns / 2;
    std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(
        driver->Create(path.c_str(), columns, rows, 1, GDT_Int16, options.List()), GDALClose);
    require(bool(dataset), "Could not create terrain import fixture");
    std::array<double, 6> geotransform{-180, 360.0 / columns, 0, 90, 0, -180.0 / rows};
    OGRSpatialReference srs;
    require(srs.importFromEPSG(4326) == OGRERR_NONE && dataset->SetSpatialRef(&srs) == CE_None &&
            dataset->SetGeoTransform(geotransform.data()) == CE_None &&
            dataset->GetRasterBand(1)->Fill(height) == CE_None, "Could not initialize world-grid fixture");
    if (knownDatum) require(dataset->SetMetadataItem("VERTICAL_DATUM", "EGM2008") == CE_None,
                            "Could not store fixture vertical datum");
    auto* band = dataset->GetRasterBand(1);
    if (sparse) {
        constexpr std::int16_t noData = -32768;
        require(band->SetNoDataValue(noData) == CE_None, "Could not store fixture NoData value");
        const int width = columns / 12;
        const int lines = rows / 6;
        std::vector<std::int16_t> pixels(static_cast<std::size_t>(width) * lines, noData);
        require(band->RasterIO(GF_Write, columns / 2 - width / 2, rows / 2 - lines / 2, width, lines,
                               pixels.data(), width, lines, GDT_Int16, 0, 0, nullptr) == CE_None,
                "Could not store fixture NoData region");
    }
    if (striped) {
        std::vector<std::int16_t> pixels(columns);
        for (int x = 0; x < columns; ++x) pixels[x] = static_cast<std::int16_t>(height + (x % 2 ? -200 : 200));
        for (int row = 0; row < rows; ++row) {
            require(band->RasterIO(GF_Write, 0, row, columns, 1,
                                   pixels.data(), columns, 1, GDT_Int16, 0, 0, nullptr) == CE_None,
                    "Could not store alternating elevations");
        }
    }
}

void testCancelledCanvas() {
    TemporaryDirectory directory;
    WorkerPool workers(1);
    std::atomic<unsigned> wakes{};
    TerrainCanvas canvas(workers, {
        .cacheDirectory = directory.path,
        .resources = {},
        .wake = [&] { ++wakes; },
        .offline = true,
        .viewportOnly = true,
    });
    canvas.cancel();
    canvas.cancel();
    canvas.setCharts({});
    const View view{.center = {}, .metersPerPixel = 30, .tilt = 65};
    const auto frame = canvas.update(view, {640, 400}, Activity::idle, true, false, true);
    require(frame.regionalReady && !frame.regionalReadyChanged && frame.surface.pending == 0 &&
            frame.surface.tiles.empty() && wakes == 0, "A canceled canvas must not restart terrain streaming");
    require(!canvas.confirmPresentation([](TerrainTileId, const HeightTile*) { return true; }),
            "A canceled canvas must not report a terrain presentation");
}

void testShadedCanvasRecoversFromChartPressure() {
    using namespace std::chrono_literals;
    TemporaryDirectory directory;
    const ResourceBudgets limits{.cpuBytes = 64U << 20, .temporaryBytes = 16U << 20};
    const auto resources = std::make_shared<ResourceManager>(limits);
    auto chart = resources->tryReserve(ResourceKind::decodedChart, limits.cpuBytes - limits.temporaryBytes,
                                       Priority::visibleChart);
    require(chart.has_value(), "Could not occupy the retained chart budget");
    WorkerPool workers(2, resources, WorkerPool::CountPolicy::headless);
    const TerrainCanvasOptions options{.cacheDirectory = directory.path, .resources = resources, .wake = {},
                                       .offline = true, .viewportOnly = true};
    TerrainCanvas first(workers, options);
    TerrainCanvas second(workers, options);
    constexpr View view{.center = {}, .metersPerPixel = 60'000, .relief = {.mode = ReliefPresentation::shaded}};
    const auto update = [&](TerrainCanvas& canvas) {
        return canvas.update(view, {640, 400}, Activity::idle, true, false, false);
    };
    const auto until = [&](auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        do {
            auto left = update(first);
            auto right = update(second);
            if (ready(left) && ready(right)) return std::pair{std::move(left), std::move(right)};
            std::this_thread::sleep_for(5ms);
        } while (std::chrono::steady_clock::now() < deadline);
        throw std::runtime_error("Timed out waiting for shaded terrain canvases");
    };

    const auto limited = until([](const auto& frame) { return frame.surface.resourceLimited && !frame.surface.pending; });
    for (const auto* frame : {&limited.first, &limited.second}) {
        require(frame->resourceLimited == frame->surface.resourceLimited && frame->regionalReady,
                "A shaded-only canvas hid terrain resource pressure from the caller");
        require(frame->surface.tiles.empty(), "Terrain consumed memory reserved for the chart");
    }

    chart.reset();
    const auto ready = until([](const auto& frame) { return !frame.resourceLimited && !frame.surface.tiles.empty(); });
    const auto& firstRoot = ready.first.surface.tiles.front();
    const auto& secondRoot = ready.second.surface.tiles.front();
    require(firstRoot->id == TerrainTileId{} && *firstRoot == *secondRoot,
            "Canvases sharing a cache did not recover matching coarse terrain");
    first.cancel();
    const auto retained = update(second);
    require(!retained.surface.tiles.empty() && retained.surface.tiles.front() == secondRoot,
            "Canceling one canvas invalidated another canvas's presented fallback");
}

void testCanvasCancellationDuringSharedPreparation() {
    using namespace std::chrono_literals;
    TemporaryDirectory directory;
    const auto raw = directory.path / worldReliefCacheDirectory;
    fs::create_directories(raw);
    const auto medium = raw / "medium.grid";
    writeStandingWaterFixture(medium, -831);
    const auto resources = std::make_shared<ResourceManager>(
        ResourceBudgets{.cpuBytes = 32U << 20, .temporaryBytes = 8U << 20});
    WorkerPool workers(1, resources);
    std::promise<void> releaseWorker;
    std::promise<void> workerEntered;
    const auto entered = workerEntered.get_future();
    auto blockingWork = workers.submit(Priority::visibleChart,
        [ready = std::move(workerEntered), release = releaseWorker.get_future()]() mutable {
            ready.set_value();
            release.wait();
        });
    require(entered.wait_for(5s) == std::future_status::ready, "The shared worker did not start");

    std::atomic<unsigned> firstWakes{};
    std::atomic<unsigned> secondWakes{};
    auto first = std::make_unique<TerrainCanvas>(workers, TerrainCanvasOptions{
        .cacheDirectory = directory.path, .resources = resources, .wake = [&] { ++firstWakes; },
        .offline = true, .viewportOnly = true});
    TerrainCanvas second(workers, {.cacheDirectory = directory.path, .resources = resources,
        .wake = [&] { ++secondWakes; }, .offline = true, .viewportOnly = true});
    constexpr Point size{640, 400};
    const View initial{.center = mercator(-71, 42), .metersPerPixel = 60'000,
        .relief = {.mode = ReliefPresentation::shaded}};
    const View distant{.center = mercator(151, -34), .metersPerPixel = 20'000,
        .rotation = 32, .tilt = 67, .relief = {.mode = ReliefPresentation::exploration}};
    const auto firstRequest = first->update(initial, size, Activity::idle, true, false, false);
    const auto secondRequest = second.update(distant, size, Activity::idle, true, false, false);
    const auto coarse = static_cast<std::size_t>(Priority::coarseTerrain);
    const auto nearby = static_cast<std::size_t>(Priority::nearbyChart);
    const auto queued = workers.snapshot().queued;
    require(firstRequest.surface.pending && secondRequest.surface.pending &&
            queued[coarse] == 2 && queued[nearby] == 2,
            "Both terrain canvases must be queued behind chart preparation");
    const auto paused = first->update(initial, size, Activity::idle, false, false, false);
    const auto inactive = workers.snapshot().queued;
    require(!paused.surface.pending && inactive[coarse] == 1 && inactive[nearby] == 1,
            "Leaving relief must remove only the inactive canvas's queued refresh and tile");
    const auto resumed = first->update(initial, size, Activity::idle, true, false, false);
    require(resumed.surface.pending && workers.snapshot().queued == queued,
            "Immediate re-entry must reschedule the canceled inventory refresh");
    first.reset();
    const auto remaining = workers.snapshot().queued;
    require(remaining[coarse] == 1 && remaining[nearby] == 1,
            "Destroying a canvas removed another canvas's queued tile or refresh job");
    releaseWorker.set_value();
    blockingWork.get();

    const auto waitForRoot = [&](View view, int expected) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        do {
            auto frame = second.update(view, size, Activity::idle, true, false, false);
            if (!frame.surface.tiles.empty()) {
                auto root = frame.surface.tiles.front();
                require(root->id == TerrainTileId{}, "Changing the view lost root coverage");
                if (elevation(*root, 0, 0) == expected) return root;
            }
            std::this_thread::sleep_for(5ms);
        } while (std::chrono::steady_clock::now() < deadline);
        throw std::runtime_error("The surviving canvas did not present the expected terrain generation");
    };
    const auto oldRoot = waitForRoot(distant, -831);
    require(firstWakes == 0 && secondWakes > 0, "Canvas destruction delivered a stale wake or suppressed an active one");
    for (int iteration = 0; iteration < 3; ++iteration) {
        require(second.update(initial, size, Activity::idle, false, false, false).surface.tiles.empty(),
                "Leaving relief must stop presenting the terrain");
        require(waitForRoot(distant, -831) == oldRoot, "Relief re-entry discarded the retained root");
    }
    const auto replacement = raw / "replacement.grid";
    writeStandingWaterFixture(replacement, -1234);
    fs::rename(replacement, medium);
    const auto newRoot = waitForRoot(distant, -1234);
    require(newRoot != oldRoot && elevation(*oldRoot, 0, 0) == -831,
            "Source replacement mutated a terrain generation retained by a caller");
    second.cancel();
    require(elevation(*newRoot, 0, 0) == -1234,
            "Canvas cancellation must preserve already published terrain references");
}

void testRegionalCanvasPublication() {
    using namespace std::chrono_literals;
    TemporaryDirectory directory;
    const auto resources = std::make_shared<ResourceManager>();
    WorkerPool workers(2, resources);
    constexpr Point size{640, 400};
    const View view{.center = mercator(-71, 42.34), .metersPerPixel = 20, .rotation = 19, .tilt = 65,
        .relief = {.mode = ReliefPresentation::exploration}};
    const auto visible = selectReliefTiles(view, size, 0).visible;
    require(!visible.empty(), "The regional canvas fixture needs a visible raster");
    registerGdalDrivers();
    relief_fixtures::writeReliefTile(directory.path, visible.front());
    ReliefProviderSelection providers{};
    providers[static_cast<std::size_t>(ReliefProvider::etopo)] = true;
    const TerrainCanvasOptions options{.cacheDirectory = directory.path, .resources = resources, .wake = {},
        .providers = providers, .offline = true, .viewportOnly = true};
    TerrainCanvas first(workers, options);
    TerrainCanvas second(workers, options);

    const auto deadline = std::chrono::steady_clock::now() + 5s;
    do {
        const auto left = first.update(view, size, Activity::idle, true, false, true);
        const auto right = second.update(view, size, Activity::idle, true, false, true);
        const auto find = [](const TerrainCanvasFrame& frame, const HeightTile* source) {
            return std::ranges::any_of(frame.surface.tiles, [&](const auto& tile) { return tile.get() == source; });
        };
        if (first.confirmPresentation([&](TerrainTileId id, const HeightTile* source) {
            if (!find(left, source)) return false;
            // A presenter may query an observed tile again. The callback
            // must run with no source publication lock held.
            return first.confirmPresentation([&](TerrainTileId repeated, const HeightTile* current) {
                return repeated == id && current == source;
            }) && second.confirmPresentation([&](TerrainTileId shared, const HeightTile* other) {
                return shared == id && find(right, other) && *source == *other;
            });
        })) {
            first.cancel();
            require(second.confirmPresentation([&](TerrainTileId, const HeightTile* tile) { return find(right, tile); }),
                    "Canceling one canvas discarded another canvas's regional presentation");
            return;
        }
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error("Two canvases did not publish matching regional terrain from the same cache");
}

void test(const fs::path& asset) {
    TemporaryDirectory directory;
    const auto raw = directory.path / worldReliefCacheDirectory;
    fs::create_directories(raw);
    const auto full = raw / "full.grid";
    {
        std::ofstream invalid(full);
        invalid << "corrupted world source";
    }

    std::shared_ptr<const HeightTile> baseline;
    {
        WorldTerrainSource world(directory.path, asset);
        std::stop_source cancel;
        cancel.request_stop();
        require(!world.load({}, cancel.get_token()), "A canceled tile read must return no tile");
        require(!world.load({2, -1, 0}), "Invalid canonical coordinates must be rejected");
        baseline = world.load({});
        require(baseline && baseline->provenance.source == "GEBCO" &&
                baseline->provenance.datumStatus == TerrainDatumStatus::approximate && baseline->maximumError > 0,
                "Packaged GEBCO must produce visual elevations after an invalid higher-resolution file");
        require(std::ranges::any_of(baseline->elevations, [](auto height) { return height > 1000; }) &&
                std::ranges::any_of(baseline->elevations, [](auto height) { return height < -5000; }),
                "The offline grid must include signed land and seabed heights");
        auto westRead = std::async(std::launch::async, [&] { return world.load({1, 0, 0}); });
        auto eastRead = std::async(std::launch::async, [&] { return world.load({1, 1, 0}); });
        const auto west = westRead.get();
        const auto east = eastRead.get();
        require(west && east, "The offline grid must cover both halves of the northern hemisphere");
        compareNeighbors(*west, *east);
        compareNeighbors(*east, *west);
        const auto parent = world.load({8, 132, 52});
        const auto child = world.load({9, 265, 104});
        require(parent && child, "Fine offline tiles are available at the package's native spacing");
        for (int y = 0; y <= HeightTile::intervals; y += 2) {
            for (int x = 0; x <= HeightTile::intervals; x += 2) {
                require(elevation(*child, x, y) == elevation(*parent, x / 2 + 16, y / 2),
                        "Parent and child samples must coincide at shared knots");
            }
        }
    }

    const auto database = directory.path / terrainStoreCacheDirectory / normalizedTerrainDatabaseName;
    require(fs::is_regular_file(database), "Normalized tiles must be persisted");
    const auto written = normalizedTerrainStatus(directory.path, true);
    const auto sourceHeader = database.parent_path() / "world-source-3.meta";
    {
        std::ofstream corrupt(sourceHeader, std::ios::trunc);
        corrupt << "corrupted source header";
    }
    {
        WorldTerrainSource reopened(directory.path, asset);
        const auto root = reopened.load({});
        require(root && *root == *baseline && fs::file_size(sourceHeader) > 23,
                "Restart must rebuild a corrupt source header and reuse the normalized terrain");
    }
    const auto reopened = normalizedTerrainStatus(directory.path, true);
    require(reopened.rows == written.rows && reopened.invalid == 0,
            "Restart must reuse the existing normalized tile generation");

    // Force streaming row pairs instead of permitting the larger block read.
    TemporaryDirectory constrained;
    const auto budget = std::make_shared<ResourceManager>(ResourceBudgets{.temporaryBytes = 96 * 1024});
    WorldTerrainSource smallBuffers(constrained.path, asset, budget);
    const auto bounded = smallBuffers.load({});
    require(bounded && *bounded == *baseline && budget->snapshot().temporaryBytes == 0 &&
            budget->snapshot().peakTemporaryBytes > 0, "Bounded row reads must agree and release their reservation");

    const auto medium = raw / "medium.grid";
    writeStandingWaterFixture(medium);
    std::shared_ptr<const HeightTile> installed;
    {
        WorldTerrainSource imported(directory.path, asset);
        installed = imported.load({});
        require(installed && installed->provenance.source == "Imported worldwide grid" &&
                installed->provenance.datumStatus == TerrainDatumStatus::approximate && installed->maximumError == 0 &&
                std::ranges::all_of(installed->elevations, [](auto height) { return height == -831; }),
                "A valid installed world source must supersede the packaged source without claiming a physical datum");
    }

    WorldTerrainSource cached(directory.path, asset);
    const auto oldRoot = cached.load({});
    require(oldRoot && *oldRoot == *installed, "The installed root must survive restart");

    const auto replacement = raw / "updated.grid";
    writeStandingWaterFixture(replacement, -1234);
    fs::rename(replacement, medium);
    const auto oldRevision = cached.revision();
    require(cached.refresh() > oldRevision, "A replacement must publish a new live source revision");
    const auto updatedRoot = cached.load({});
    const auto updatedChild = cached.load({2, 0, 0});
    require(updatedRoot && updatedChild && elevation(*updatedRoot, 0, 0) == -1234 &&
            elevation(*updatedChild, 0, 0) == -1234 && elevation(*oldRoot, 0, 0) == -831,
            "Live replacement must preserve the old surface's lifetime and source identity");
    const auto updatedRevision = cached.revision();
    require(cached.refresh() == updatedRevision, "An unchanged raster must retain its source revision");

    // The new grid first fits the source window at zoom 5. Certify
    // both sides of that boundary while the original grid still wins.
    const TerrainTileId retained{4, 7, 7}, promoted{5, 14, 14};
    const auto certify = [&](TerrainTileId id) {
        const auto child = cached.load(id);
        const auto parent = cached.load({id.zoom - 1, id.x / 2, id.y / 2});
        require(child && parent, "Missing standing-water pair");
        const auto error = terrainSurfaceApproximation(*child, *parent);
        require(error && error->maximumError == 0, "Standing water must give an exact certificate");
        cached.recordErrorCertificate(*child, *error);
    };
    certify(retained);
    certify(promoted);
    cached.flushPrepared();
    const auto original = cached.errorCertificates();
    require(original && original->edges.contains(retained) && original->edges.contains(promoted),
            "Could not publish both same-source measurements");

    writeStandingWaterFixture(replacement, -3500, 8192);
    fs::rename(replacement, full);
    require(cached.refresh() > updatedRevision && cached.availableResolutionMetres() < 5'000,
            "A newly available native level must be published within the active source");
    const auto current = cached.errorCertificates();
    require(current && current->edges.contains(retained) && !current->edges.contains(promoted) &&
            original->edges.contains(promoted), "New detail must invalidate only the affected certificate levels");
    WorldTerrainSource restarted(directory.path, asset);
    require(restarted.refresh() && restarted.errorCertificates() &&
            !restarted.errorCertificates()->edges.contains(promoted),
            "Reopening the store resurrected an obsolete certificate across a source boundary");
    const auto multiresolutionRoot = cached.load({});
    const auto multiresolutionDetail = cached.load({5, 14, 14});
    require(multiresolutionRoot && *multiresolutionRoot == *updatedRoot && multiresolutionDetail &&
            elevation(*multiresolutionDetail, 0, 0) == -3500 &&
            multiresolutionDetail->provenance.resolutionMetres < multiresolutionRoot->provenance.resolutionMetres,
            "A fine installed raster must refine detail while preserving the current coarse level");
}

void testInitiallyUnavailable() {
    TemporaryDirectory directory;
    const auto raw = directory.path / worldReliefCacheDirectory;
    fs::create_directories(raw);
    WorldTerrainSource source(directory.path, directory.path / "unavailable.nc");
    require(!source.load({}), "Missing world terrain must report unavailable coverage");
    const auto before = source.revision();
    writeStandingWaterFixture(raw / "coarse.grid");
    require(source.refresh() > before && source.load({}),
            "An initially empty source must recover after a worldwide grid is installed");
}

void testSettledGridRecordsCopies() {
    TemporaryDirectory directory;
    const auto raw = directory.path / worldReliefCacheDirectory;
    fs::create_directories(raw);
    const auto grid = raw / "coarse.grid";
    writeStandingWaterFixture(grid);
    // Within its timestamp resolution, a grid could still be replaced unseen.
    const auto settledAt = std::chrono::system_clock::now() + std::chrono::seconds(2);
    fs::last_write_time(grid, std::chrono::clock_cast<fs::file_time_type::clock>(settledAt));
    const auto copyRecords = [&] {
        std::size_t count = 0;
        std::error_code error;
        for (const auto& entry : fs::directory_iterator(directory.path / "fingerprints", error)) {
            // Records for copies list modification time fractions after the digest.
            std::ifstream input(entry.path());
            std::string digest, next;
            if (input >> digest >> next && next.size() < 16 &&
                next.find_first_not_of("0123456789") == std::string::npos) ++count;
        }
        return count;
    };
    {
        WorldTerrainSource fresh(directory.path, directory.path / "unavailable.nc");
        require(fresh.refresh() && fresh.load({}), "Cannot read a fresh world grid");
        // Only meaningful while the grid is still unsettled.
        require(std::chrono::system_clock::now() >= settledAt || copyRecords() == 0,
                "A grid within its timestamp resolution must not be recorded for copies");
    }
    std::this_thread::sleep_until(settledAt + std::chrono::milliseconds(300));
    WorldTerrainSource settled(directory.path, directory.path / "unavailable.nc");
    require(settled.refresh() && settled.load({}) && copyRecords() == 1,
            "A settled grid with a cached header was not recorded for copies of the cache");
}

void testSparseComposition() {
    TemporaryDirectory directory;
    const auto raw = directory.path / worldReliefCacheDirectory;
    fs::create_directories(raw);
    writeStandingWaterFixture(raw / "coarse.grid", -800, 1360, true);
    writeStandingWaterFixture(raw / "medium.grid", -600, 1400, true, true);
    WorldTerrainSource source(directory.path, directory.path / "unavailable.nc");
    auto east = std::async(std::launch::async, [&] { return source.load({3, 4, 4}); });
    auto west = std::async(std::launch::async, [&] { return source.load({3, 3, 4}); });
    const auto right = east.get();
    const auto left = west.get();
    require(left && right && left->contributions.size() == 2 && right->contributions.size() == 2 &&
            std::ranges::count(left->elevations, -800) > 0 && std::ranges::count(left->elevations, -600) > 0 &&
            std::ranges::none_of(left->elevations, [](auto value) { return value == HeightTile::noData; }),
            "Compatible sparse layers must compose valid observations with sample provenance");
    compareNeighbors(*left, *right);
    const auto persisted = normalizedTerrainStatus(directory.path, true);
    require(persisted.rows == 4 && persisted.invalid == 0,
            "Parallel normalization must persist both source generations for each tile");
}

void testAntialias() {
    TemporaryDirectory directory;
    const auto raw = directory.path / worldReliefCacheDirectory;
    fs::create_directories(raw);
    writeStandingWaterFixture(raw / "coarse.grid", -800, 1400, false, false, true);
    const auto tile = WorldTerrainSource(directory.path, directory.path / "unavailable.nc").load({});
    require(tile && std::ranges::all_of(tile->elevations, [](auto height) { return std::abs(height + 800) <= 6; }),
            "A coarse tile must average high-frequency source data before decimation");

}

void testPackagedBootstrap(const fs::path& asset) {
    TemporaryDirectory packaged, rebuilt;
    WorldTerrainSource ready(packaged.path);
    WorldTerrainSource raw(rebuilt.path, asset);
    const auto early = ready.loadPackagedRoot();
    require(early && ready.revision() == 0 && ready.availableResolutionMetres() < 0,
            "Packaged startup coverage must be available before worldwide source discovery");
    constexpr std::array ids{
        TerrainTileId{}, TerrainTileId{1, 0, 0}, TerrainTileId{1, 1, 0},
        TerrainTileId{1, 0, 1}, TerrainTileId{1, 1, 1},
    };
    for (const auto id : ids) {
        const auto bootstrap = ready.load(id);
        const auto normalized = raw.load(id);
        require(bootstrap && normalized && bootstrap->elevations == normalized->elevations &&
                bootstrap->classification == normalized->classification &&
                bootstrap->provenance == normalized->provenance &&
                bootstrap->maximumError == normalized->maximumError,
                "Packaged canonical tiles must match raw normalization");
        if (id.zoom == 0) {
            require(early->elevations == bootstrap->elevations && early->classification == bootstrap->classification &&
                    early->provenance == bootstrap->provenance,
                    "Provisional coverage must use the same validated packaged root as the catalog");
        }
    }
    require(normalizedTerrainStatus(packaged.path, false).rows == 0 &&
            normalizedTerrainStatus(rebuilt.path, false).rows == ids.size(),
            "The immutable package must not duplicate canonical tiles in the writable store");
}

void testPreparedTail(const fs::path& asset) {
    TemporaryDirectory directory;
    WorldTerrainSource source(directory.path, asset);
    for (int x = 0; x < 17; ++x) {
        require(static_cast<bool>(source.load({5, x, 14}, {}, true)),
                "Headless preparation did not normalize an available tile");
    }
    source.flushPrepared();
    const auto status = normalizedTerrainStatus(directory.path, true);
    require(status.rows == 17 && status.invalid == 0,
            "Headless preparation dropped the final partial persistence batch");
}

} // namespace

int main(int argc, char** argv) {
    try {
        const auto asset = argc == 2 ? fs::path{argv[1]} : chart::packagedTerrainGrid();
        require(!asset.empty(), "Supply the packaged GEBCO asset path");
        test(asset);
        testInitiallyUnavailable();
        testSettledGridRecordsCopies();
        testSparseComposition();
        testAntialias();
        testPackagedBootstrap(asset);
        testPreparedTail(asset);
        testCancelledCanvas();
        testShadedCanvasRecoversFromChartPressure();
        testCanvasCancellationDuringSharedPreparation();
        testRegionalCanvasPublication();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
