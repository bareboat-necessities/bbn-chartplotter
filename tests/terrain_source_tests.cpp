/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/world_relief.hpp"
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
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

namespace fs = std::filesystem;
using namespace chart;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct TemporaryDirectory {
    TemporaryDirectory() {
        auto pattern = (fs::temp_directory_path() / "bbn-normalized-world-XXXXXX").string();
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

void writeStandingWaterFixture(const fs::path& path, int height = -831) {
    registerGdalDrivers();
    auto* driver = GetGDALDriverManager()->GetDriverByName("GTiff");
    require(driver != nullptr, "GeoTIFF driver is required for the import fixture");
    std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(
        driver->Create(path.c_str(), 8, 4, 1, GDT_Int16, nullptr), GDALClose);
    require(bool(dataset), "Could not create terrain import fixture");
    std::array<double, 6> geotransform{-180, 45, 0, 90, 0, -45};
    OGRSpatialReference srs;
    require(srs.importFromEPSG(4326) == OGRERR_NONE && dataset->SetSpatialRef(&srs) == CE_None &&
            dataset->SetGeoTransform(geotransform.data()) == CE_None &&
            dataset->GetRasterBand(1)->Fill(height) == CE_None, "Could not initialize world-grid fixture");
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
        const auto west = world.load({1, 0, 0});
        const auto east = world.load({1, 1, 0});
        require(west && east, "The offline grid must cover both halves of the northern hemisphere");
        compareNeighbors(*west, *east);
        compareNeighbors(*east, *west);
        for (int y = 0; y <= HeightTile::intervals; y += 2) {
            for (int x = 0; x <= HeightTile::intervals; x += 2) {
                require(elevation(*east, x, y) == elevation(*baseline, x / 2 + 16, y / 2),
                        "Parent and child samples must coincide at shared knots");
            }
        }
    }

    const auto database = directory.path / terrainStoreCacheDirectory / "world.sqlite3";
    require(fs::is_regular_file(database), "Normalized tiles must be persisted");
    const auto written = fs::last_write_time(database);
    {
        WorldTerrainSource reopened(directory.path, asset);
        const auto root = reopened.load({});
        require(root && *root == *baseline, "Restart must reproduce normalized heights and metadata");
    }
    require(fs::last_write_time(database) == written, "Restart must not rewrite unchanged terrain");

    // Force streaming row pairs instead of permitting the larger block read.
    TemporaryDirectory constrained;
    const auto budget = std::make_shared<ResourceManager>(ResourceBudgets{.temporaryBytes = 48 * 1024});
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
    require(!cached.load({2, 0, 0}), "A late read must not mix replacement data into the active generation");
    const auto retained = cached.load({});
    require(retained && *retained == *installed, "The active generation must retain cached root coverage");

    WorldTerrainSource updated(directory.path, asset);
    const auto updatedRoot = updated.load({});
    const auto updatedChild = updated.load({2, 0, 0});
    require(updatedRoot && updatedChild && elevation(*updatedRoot, 0, 0) == -1234 &&
            elevation(*updatedChild, 0, 0) == -1234, "A new source must adopt the replacement generation");

}

} // namespace

int main(int argc, char** argv) {
    try {
        const auto asset = argc == 2 ? fs::path{argv[1]} : chart::packagedTerrainGrid();
        require(!asset.empty(), "Supply the packaged GEBCO asset path");
        test(asset);
        testCancelledCanvas();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
