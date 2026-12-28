/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/world_relief.hpp"
#include "terrain/terrain_source.hpp"
#include "terrain/terrain_store.hpp"
#include "util/gdal_registration.hpp"

#include <gdal_priv.h>
#include <ogr_spatialref.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {

using namespace chart;
namespace fs = std::filesystem;

constexpr auto coarse = WorldReliefResolution::coarse;
constexpr short noData = -32768;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template <class Action>
void requireRejected(Action action, const char* message) {
    try {
        action();
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error(message);
}

class TemporaryDirectory {
public:
    TemporaryDirectory() {
        auto pattern = (fs::temp_directory_path() / "chart_api-world-relief-XXXXXX").string();
        if (!::mkdtemp(pattern.data())) throw std::runtime_error("Cannot create world relief test directory");
        path = pattern;
    }

    ~TemporaryDirectory() {
        std::error_code error;
        fs::remove_all(path, error);
    }

    fs::path path;
};

enum class Fixture { complete, noDataPatch, empty, invalidElevation, regional, tall };

void writeFixture(const fs::path& path, Fixture kind, double west = -180) {
    constexpr double radians = std::numbers::pi / 180.;
    const auto spacing = kind == Fixture::noDataPatch ? 0.25 : 1.0;
    const auto columns = static_cast<int>(360 / spacing);
    const auto rows = kind == Fixture::tall ? 1801 : columns / 2;
    const auto rowSpacing = 180.0 / rows;

    registerGdalDrivers();
    auto* driver = GetGDALDriverManager()->GetDriverByName("GTiff");
    require(driver != nullptr, "GeoTIFF fixture driver missing");
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> grid(
        driver->Create(path.c_str(), columns, rows, 1, GDT_Int16, nullptr), GDALClose);
    require(grid != nullptr, "Cannot create the world relief fixture");

    OGRSpatialReference spatial;
    require(spatial.importFromEPSG(4326) == OGRERR_NONE, "Cannot set fixture CRS");
    spatial.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    require(grid->SetSpatialRef(&spatial) == CE_None, "Cannot store fixture CRS");
    double transform[] = {west, kind == Fixture::regional ? 0.5 : spacing, 0.0, 90.0, 0.0, -rowSpacing};
    require(grid->SetGeoTransform(transform) == CE_None, "Cannot georeference world relief fixture");

    auto* band = grid->GetRasterBand(1);
    require(band->SetNoDataValue(noData) == CE_None && band->SetUnitType("m") == CE_None,
            "Cannot store fixture NoData or elevation units");
    std::vector<short> samples(columns * rows);
    for (int y = 0; y < rows; ++y) {
        const auto lat = 90 - (y + 0.5) * rowSpacing;
        for (int x = 0; x < columns; ++x) {
            const auto lon = west + (x + 0.5) * spacing;
            auto& sample = samples[static_cast<std::size_t>(y) * columns + x];
            const auto base = 600 * std::sin(lon * radians) + 250 * std::sin(lat * radians);
            sample = static_cast<short>(std::lround(base));
            if (kind == Fixture::empty || (kind == Fixture::noDataPatch && std::abs(lat) < 14 && std::abs(lon) < 14)) {
                sample = noData;
            }
        }
    }
    if (kind == Fixture::invalidElevation) samples.back() = 20'000;
    require(band->RasterIO(GF_Write, 0, 0, columns, rows, samples.data(), columns, rows,
                           GDT_Int16, 0, 0, nullptr) == CE_None, "Cannot write world relief fixture values");
}

void checkCoverage(const fs::path& cache, const fs::path& input) {
    require(worldReliefStatus(cache, true).empty(), "Empty cache reported installed world terrain");
    requireRejected([&] { installWorldRelief(cache, coarse, true, false); },
                    "Offline installation unexpectedly succeeded on an empty cache");
    importWorldRelief(cache, coarse, input);
    require(fs::is_regular_file(cache / terrainStoreCacheDirectory / "world-source-2.meta"),
            "World relief installation did not publish source metadata");
    installWorldRelief(cache, coarse, true, false);
    const auto installed = worldReliefStatus(cache, true);
    require(installed.size() == 1 && installed.front().valid && installed.front().resolution == coarse &&
            installed.front().columns == 360 && installed.front().rows == 180 && installed.front().arcSeconds == 3600,
            "World relief status did not report the imported global grid");

    const auto root = WorldTerrainSource(cache).load({});
    require(root && root->provenance.datumStatus == TerrainDatumStatus::approximate,
            "Normalized worldwide terrain must preserve its visual-only datum status");
}

void checkSeams(const fs::path& cache) {
    WorldTerrainSource world(cache);
    const auto west = world.load({2, 3, 1});
    const auto east = world.load({2, 0, 1});
    require(west && east, "Dateline fixture did not supply both longitude tiles");
    for (int y = -1; y <= HeightTile::intervals + 1; ++y) {
        for (int offset : {-1, 0, 1}) {
            require(west->elevations[HeightTile::sampleIndex(HeightTile::intervals + offset, y)] ==
                    east->elevations[HeightTile::sampleIndex(offset, y)],
                    "Terrain heights or normal-sampling halos split at the antimeridian");
        }
    }
}

void checkNoData(const fs::path& directory, const fs::path& input) {
    const auto masked = directory / "refined-masked.tif";
    const auto cache = directory / "levels-with-holes";
    writeFixture(masked, Fixture::noDataPatch);
    importWorldRelief(cache, coarse, input);
    importWorldRelief(cache, WorldReliefResolution::medium, masked);
    WorldTerrainSource world(cache);
    const auto root = world.load({});
    const auto detail = world.load({2, 2, 2});
    require(root && detail && root->provenance.source == "GEBCO" && detail->provenance.source == "GEBCO" &&
            std::ranges::none_of(detail->elevations, [](auto value) { return value == HeightTile::noData; }),
            "A sparse import without an identified datum must keep complete worldwide fallback coverage");
}

void checkBadImports(const fs::path& directory, const fs::path& good) {
    const auto cache = directory / "atomic";
    importWorldRelief(cache, coarse, good);
    const auto previous = worldReliefStatus(cache, true);
    const auto normalized = normalizedTerrainStatus(cache, true);
    const auto bad = directory / "bad.tif";
    for (const auto kind : {Fixture::regional, Fixture::empty, Fixture::invalidElevation, Fixture::tall}) {
        writeFixture(bad, kind);
        requireRejected([&] { importWorldRelief(cache, coarse, bad); }, "An invalid grid was imported successfully");
        const auto retained = worldReliefStatus(cache, true);
        require(retained.size() == 1 && retained.front().valid && retained.front().bytes == previous.front().bytes,
                "A rejected import replaced a previously verified world grid");
        const auto derived = normalizedTerrainStatus(cache, true);
        require(derived.rows == normalized.rows && derived.bytes == normalized.bytes && derived.invalid == 0,
                "A rejected import modified the prepared world terrain");
    }

    // Replace the installed grid after every reader has closed it so this
    // exercises fresh startup with corrupt data.
    std::vector<fs::path> files;
    for (const auto& entry : fs::recursive_directory_iterator(cache / worldReliefCacheDirectory)) {
        if (entry.is_regular_file() && entry.path().extension() != ".lock") files.push_back(entry.path());
    }
    require(files.size() == 1, "Failed imports left temporary grid files in the cache");
    std::ofstream(files.front(), std::ios::binary | std::ios::trunc) << "invalid world grid";
    const auto damaged = worldReliefStatus(cache, true);
    require(damaged.size() == 1 && !damaged.front().valid, "Cache verification accepted corrupt data");
    requireRejected([&] { installWorldRelief(cache, coarse, true, false); },
                    "Offline startup accepted a corrupt world relief grid");
    importWorldRelief(cache, coarse, good);
    require(worldReliefStatus(cache, true).front().valid, "A good import could not replace a corrupt cache entry");
}

void checkInterruptedDownload(const fs::path& directory, const fs::path& input) {
    const auto cache = directory / "interrupted";
    importWorldRelief(cache, coarse, input);
    importWorldRelief(cache, WorldReliefResolution::medium, input);
    const auto part = cache / worldReliefCacheDirectory / "full.grid.part";
    std::ofstream(part, std::ios::binary) << "partial";
    const auto levels = worldReliefStatus(cache, true);
    require(levels.size() == 3 && levels[0].valid && levels[1].valid &&
            levels[2].resolution == WorldReliefResolution::full && levels[2].bytes == 7 &&
            levels[2].partial && !levels[2].valid, "An interrupted download was reported as an installed grid");
    requireRejected([&] { installWorldRelief(cache, WorldReliefResolution::full, true, false); },
                    "Offline installation accepted an interrupted full download");
    require(fs::file_size(part) == 7, "Offline verification removed the resumable portion");

    const auto incoming = cache / worldReliefCacheDirectory / "full.grid.download.nc";
    std::ofstream(incoming, std::ios::binary) << "invalid downloaded raster";
    const auto invalid = [](const auto& item) { return item.staged && !item.valid && !item.partial; };
    require(std::ranges::any_of(worldReliefStatus(cache, true), invalid),
            "A completed invalid download was classified as a resumable partial transfer");
    requireRejected([&] { installWorldRelief(cache, WorldReliefResolution::full, false, false); },
                    "An invalid completed download entered the world terrain cache");
    const auto rejected = cache / worldReliefCacheDirectory / "full.grid.download.invalid.nc";
    require(!fs::exists(incoming) && fs::exists(rejected) && std::ranges::any_of(worldReliefStatus(cache, true), invalid),
            "A failed completed download was not retained separately for diagnosis");
    // An existing installed grid must remain intact while a normal retry
    // reads the retained body and rejects its invalid raster header.
    importWorldRelief(cache, WorldReliefResolution::full, input);
    constexpr std::uint64_t nativeBytes = 7'466'018'396;
    fs::resize_file(rejected, nativeBytes);
    bool checkedHeader = false;
    try {
        installWorldRelief(cache, WorldReliefResolution::full, false, false);
    } catch (const std::runtime_error& error) {
        checkedHeader = std::string_view(error.what()).find("Expected a single-band geographic") != std::string_view::npos;
    }
    require(checkedHeader && fs::file_size(rejected) == nativeBytes && !fs::exists(incoming),
            "Retrying verification skipped the retained body or discarded it");
    require(std::ranges::any_of(worldReliefStatus(cache, true), [](const auto& item) {
        return item.resolution == WorldReliefResolution::full && !item.staged && item.valid;
    }), "Retrying verification replaced a valid installed grid with the rejected body");
    require(bool(WorldTerrainSource(cache).load({})),
            "A partial or invalid staged download prevented use of the installed grid");
}

void checkNetcdf4Cache(const fs::path& directory, const fs::path& input) {
    registerGdalDrivers();
    const auto path = directory / "world-netcdf4.nc";
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> raster(
        static_cast<GDALDataset*>(GDALOpen(input.c_str(), GA_ReadOnly)), GDALClose);
    auto* driver = GetGDALDriverManager()->GetDriverByName("netCDF");
    require(raster && driver, "Cannot open a source or driver for the NetCDF4 fixture");
    CPLStringList options;
    options.SetNameValue("FORMAT", "NC4");
    {
        const std::unique_ptr<GDALDataset, decltype(&GDALClose)> netcdf(
            driver->CreateCopy(path.c_str(), raster.get(), true, options.List(), nullptr, nullptr), GDALClose);
        require(netcdf != nullptr, "Cannot create a NetCDF4 world relief fixture");
    }
    const auto cache = directory / "netcdf4: cache";
    importWorldRelief(cache, coarse, path);
    const auto levels = worldReliefStatus(cache, true);
    require(levels.size() == 1 && levels[0].valid && levels[0].columns == 360,
            "NetCDF4 relief did not retain its geographic grid under the cache filename");
    require(bool(WorldTerrainSource(cache).load({})),
            "The installed NetCDF4 grid did not normalize into offline terrain");
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--write-fixture") {
            writeFixture(argv[2], Fixture::complete);
            return 0;
        }
        require(argc == 1, "Usage: world-relief-tests [--write-fixture OUTPUT.tif]");

        TemporaryDirectory directory;
        const auto fixture = directory.path / "world.tif";
        const auto cache = directory.path / "world";
        writeFixture(fixture, Fixture::complete);
        checkCoverage(cache, fixture);
        checkSeams(cache);
        writeFixture(fixture, Fixture::complete, 0);
        importWorldRelief(cache, coarse, fixture);
        checkSeams(cache);
        writeFixture(fixture, Fixture::complete);
        checkNoData(directory.path, fixture);
        checkBadImports(directory.path, fixture);
        checkInterruptedDownload(directory.path, fixture);
        checkNetcdf4Cache(directory.path, fixture);
        std::cout << "World relief tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
