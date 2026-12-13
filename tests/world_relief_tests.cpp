/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/coordinates.hpp"
#include "relief/relief_loader.hpp"
#include "relief/world_relief.hpp"
#include "util/gdal_registration.hpp"

#include <gdal_priv.h>
#include <ogr_spatialref.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <mutex>
#include <numbers>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace chart;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

constexpr auto coarse = WorldReliefResolution::coarse;
constexpr Point viewport{1000, 700};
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
        auto pattern = (fs::temp_directory_path() / "bbn-world-relief-XXXXXX").string();
        if (!::mkdtemp(pattern.data())) throw std::runtime_error("Cannot create world relief test directory");
        path = pattern;
    }

    ~TemporaryDirectory() {
        std::error_code error;
        fs::remove_all(path, error);
    }

    fs::path path;
};

enum class Fixture { complete, refined, refinedWithHole, flatOcean, noDataPatch, empty, invalidElevation, regional, tall };

void writeFixture(const fs::path& path, Fixture kind, double west = -180) {
    constexpr double radians = std::numbers::pi / 180.;
    const bool refined = kind == Fixture::refined || kind == Fixture::refinedWithHole;
    const auto spacing = refined ? 0.25 : 1.0;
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
            sample = static_cast<short>(std::lround(base + (refined ? 2'000 : 0)));
            if (kind == Fixture::flatOcean) sample = -4200;
            const bool hole = kind == Fixture::noDataPatch || kind == Fixture::refinedWithHole;
            if (kind == Fixture::empty || (hole && std::abs(lat) < 14 && std::abs(lon) < 14)) {
                sample = noData;
            }
        }
    }
    if (kind == Fixture::invalidElevation) samples.back() = 20'000;
    require(band->RasterIO(GF_Write, 0, 0, columns, rows, samples.data(), columns, rows,
                           GDT_Int16, 0, 0, nullptr) == CE_None, "Cannot write world relief fixture values");
}

WorldReliefMeshes awaitViewport(WorldReliefLoader& loader, View view) {
    loader.requestViewport(view, viewport, true);
    loader.wait();
    auto result = loader.take();
    require(result.has_value() && !result->empty(), "World relief failed to publish visible terrain");
    return std::move(*result);
}

void checkCoverage(const fs::path& cache, const fs::path& input) {
    require(worldReliefStatus(cache, true).empty(), "Empty cache reported installed world terrain");
    requireRejected([&] { installWorldRelief(cache, coarse, true, false); },
                    "Offline installation unexpectedly succeeded on an empty cache");
    importWorldRelief(cache, coarse, input);
    installWorldRelief(cache, coarse, true, false);
    const auto installed = worldReliefStatus(cache, true);
    require(installed.size() == 1 && installed.front().valid && installed.front().resolution == coarse &&
            installed.front().columns == 360 && installed.front().rows == 180 && installed.front().arcSeconds == 3600,
            "World relief status did not report the imported global grid");

    WorldReliefLoader loader(cache);
    const View origin{mercator(2, 3), 12'000, 0, 72};
    const auto meshes = awaitViewport(loader, origin);
    require(loader.installed(), "Asynchronous loader did not discover the installed grid");

    bool land = false, seabed = false;
    std::vector<const ReliefMesh*> surfaces;
    for (const auto& mesh : meshes) {
        require(mesh->physical.empty(), "Worldwide draft exposed authoritative physical elevations");
        for (const auto index : mesh->indices) {
            require(index < mesh->vertices.size(), "Draft triangle referenced an invalid vertex");
            const auto& vertex = mesh->vertices[index];
            require(std::isfinite(vertex.elevation) && vertex.elevation == vertex.classificationElevation,
                    "Draft surface lost signed source heights");
            land |= vertex.elevation > 1;
            seabed |= vertex.elevation < -1;
        }
        surfaces.push_back(mesh.get());
    }
    require(land && seabed, "Draft terrain did not contain both land and seabed");
    const ChartCoordinates coordinates(origin, viewport, viewport);
    const auto hit = coordinates.terrainAtScreen({viewport.x / 2, viewport.y / 2}, surfaces);
    require(hit.has_value(), "Picking the displayed worldwide relief did not hit terrain");
    require(!hit->physicalElevationMetres, "Picking visual terrain returned a physical depth or elevation");

    loader.requestViewport(origin, viewport, false);
    loader.wait();
    require(!loader.take(), "Leaving relief mode did not clear the pending terrain update");
    const auto resumed = awaitViewport(loader, origin);
    require(meshes == resumed, "Reentering the same view rebuilt resident world relief tiles");
}

void checkSeams(const fs::path& cache) {
    WorldReliefLoader loader(cache);
    const auto meshes = awaitViewport(loader, {mercator(179.8, 8), 6'000, 0, 70});
    constexpr double edgeTolerance = 2.0;
    const auto edge = [&](const ReliefMesh& mesh, bool east) {
        std::vector<ReliefVertex> vertices;
        const auto x = (east ? mesh.bounds.east : mesh.bounds.west) - mesh.origin.x;
        for (const auto& vertex : mesh.vertices) {
            if (std::abs(vertex.x - x) < edgeTolerance) vertices.push_back(vertex);
        }
        std::ranges::sort(vertices, {}, &ReliefVertex::y);
        return vertices;
    };

    std::size_t seams{};
    for (const auto& left : meshes) {
        if (std::abs(left->bounds.east - worldWidth / 2) > edgeTolerance) continue;
        const auto right = std::ranges::find_if(meshes, [&](const auto& mesh) {
            return std::abs(mesh->bounds.west + worldWidth / 2) < edgeTolerance &&
                mesh->bounds.south == left->bounds.south && mesh->bounds.north == left->bounds.north;
        });
        if (right == meshes.end()) continue;
        const auto a = edge(*left, true);
        const auto b = edge(**right, false);
        require(a.size() == b.size() && a.size() > 2, "Antimeridian tiles did not share a sampled mesh edge");
        for (std::size_t i = 0; i < a.size(); ++i) {
            require(a[i].y == b[i].y && std::abs(a[i].elevation - b[i].elevation) < 0.001F &&
                    std::abs(a[i].nx - b[i].nx) < 0.00001F && std::abs(a[i].ny - b[i].ny) < 0.00001F,
                    "World relief heights or normals split at an antimeridian seam");
        }
        ++seams;
    }
    require(seams > 0, "Antimeridian fixture did not render tiles on both sides of the dateline");
}

void checkFlatOcean(const fs::path& directory) {
    const auto input = directory / "flat-ocean.tif";
    const auto cache = directory / "flat-ocean";
    writeFixture(input, Fixture::flatOcean);
    importWorldRelief(cache, coarse, input);
    WorldReliefLoader loader(cache);
    const auto meshes = awaitViewport(loader, {mercator(179.8, 8), 6'000, 0, 70});
    for (const auto& mesh : meshes) {
        require(mesh->indices.size() == 176 * 3, "Flat ocean did not produce the expected 176 draft faces");
        require(mesh->minimumElevation == -4200 && mesh->maximumElevation == -4200,
                "Flat offshore terrain bounds should match its signed depth");

        const auto& northwest = mesh->vertices.front();
        const auto& southeast = mesh->vertices.back();
        std::array<unsigned, 4> boundarySegments{};
        double area = 0;
        for (std::size_t i = 0; i < mesh->indices.size(); i += 3) {
            const auto& a = mesh->vertices.at(mesh->indices[i]);
            const auto& b = mesh->vertices.at(mesh->indices[i + 1]);
            const auto& c = mesh->vertices.at(mesh->indices[i + 2]);
            const auto twiceArea = (double{b.x} - a.x) * (double{c.y} - a.y) -
                (double{b.y} - a.y) * (double{c.x} - a.x);
            require(twiceArea > 0 && a.elevation == -4200 && b.elevation == -4200 && c.elevation == -4200,
                    "Offshore simplification changed face winding or moved the seabed");
            area += twiceArea / 2;
            const auto countEdge = [&](const ReliefVertex& first, const ReliefVertex& second) {
                if (first.x == northwest.x && second.x == northwest.x) ++boundarySegments[0];
                if (first.x == southeast.x && second.x == southeast.x) ++boundarySegments[1];
                if (first.y == northwest.y && second.y == northwest.y) ++boundarySegments[2];
                if (first.y == southeast.y && second.y == southeast.y) ++boundarySegments[3];
            };
            countEdge(a, b);
            countEdge(b, c);
            countEdge(c, a);
        }
        require(boundarySegments == std::array{32U, 32U, 32U, 32U},
                "Offshore simplification removed an external edge segment");
        const auto tileArea = (double{southeast.x} - northwest.x) * (double{northwest.y} - southeast.y);
        require(std::abs(area / tileArea - 1) < 1e-9, "Simplified offshore faces left uncovered terrain or overlapped");
    }
    checkSeams(cache);
}

void checkNoData(const fs::path& directory) {
    const auto input = directory / "masked.tif";
    const auto cache = directory / "masked";
    writeFixture(input, Fixture::noDataPatch);
    importWorldRelief(cache, coarse, input);
    WorldReliefLoader loader(cache);
    const auto meshes = awaitViewport(loader, {mercator(6, 4), 12'000, 0, 72});
    bool uncovered = false;
    for (const auto& mesh : meshes) {
        for (const auto& vertex : mesh->vertices) uncovered |= !std::isfinite(vertex.classificationElevation);
        for (const auto index : mesh->indices) {
            require(index < mesh->vertices.size() && std::isfinite(mesh->vertices[index].classificationElevation),
                    "A NoData location was rendered as an invented elevation");
        }
    }
    require(uncovered, "The masked relief fixture did not exercise a visible NoData boundary");
}

void checkResolutionChanges(const fs::path& directory, const fs::path& input) {
    const auto refined = directory / "refined.tif";
    const auto cache = directory / "levels";
    writeFixture(refined, Fixture::refined);
    importWorldRelief(cache, coarse, input);
    importWorldRelief(cache, WorldReliefResolution::medium, refined);
    WorldReliefLoader loader(cache);
    const auto center = mercator(20, 18);
    const View wide{center, 25'000, 0, 72};
    const auto draft = awaitViewport(loader, wide);
    const auto detail = awaitViewport(loader, {center, 1000, 0, 72});
    const auto usesRefinedHeights = [](const auto& mesh) {
        return std::ranges::any_of(mesh->vertices, [](const auto& vertex) { return vertex.elevation > 1'000; });
    };
    require(std::ranges::none_of(draft, usesRefinedHeights), "A wide view decoded unnecessarily fine relief");
    require(std::ranges::all_of(detail, usesRefinedHeights), "Zooming in did not use available higher-resolution terrain");
    require(draft == awaitViewport(loader, wide), "Returning to a wide view rebuilt its resident draft terrain");

    const auto masked = directory / "refined-masked.tif";
    const auto coverageCache = directory / "levels-with-holes";
    writeFixture(masked, Fixture::refinedWithHole);
    importWorldRelief(coverageCache, coarse, input);
    importWorldRelief(coverageCache, WorldReliefResolution::medium, masked);
    WorldReliefLoader coverageLoader(coverageCache);
    const View overlap{mercator(13.8, 4), 1'500, 0, 72};
    const auto fullCoverage = awaitViewport(loader, overlap);
    const auto fallbackCoverage = awaitViewport(coverageLoader, overlap);
    require(fallbackCoverage.size() == fullCoverage.size(), "Higher-resolution NoData removed a coarse tile");
    require(std::ranges::all_of(fullCoverage, usesRefinedHeights) && std::ranges::none_of(fallbackCoverage, usesRefinedHeights),
            "Neighboring draft tiles used incompatible grid heights across a coverage boundary");
    for (const auto& mesh : fallbackCoverage) {
        require(std::ranges::all_of(mesh->vertices, [](const auto& vertex) {
            return std::isfinite(vertex.classificationElevation);
        }), "A partly covered fine tile punched a hole through the coarse surface");
    }
    const auto clearCoverage = awaitViewport(coverageLoader, {mercator(30, 4), 1'500, 0, 72});
    require(std::ranges::all_of(clearCoverage, usesRefinedHeights), "Selecting a complete fine area did not restore refinement");
}

void checkBadImports(const fs::path& directory, const fs::path& good) {
    const auto cache = directory / "atomic";
    importWorldRelief(cache, coarse, good);
    const auto previous = worldReliefStatus(cache, true);
    const auto bad = directory / "bad.tif";
    for (const auto kind : {Fixture::regional, Fixture::empty, Fixture::invalidElevation, Fixture::tall}) {
        writeFixture(bad, kind);
        requireRejected([&] { importWorldRelief(cache, coarse, bad); }, "An invalid grid was imported successfully");
        const auto retained = worldReliefStatus(cache, true);
        require(retained.size() == 1 && retained.front().valid && retained.front().bytes == previous.front().bytes,
                "A rejected import replaced a previously verified world grid");
    }

    // Replace the installed grid after every reader has closed it so this
    // exercises fresh startup with corrupt data.
    std::vector<fs::path> files;
    for (const auto& entry : fs::recursive_directory_iterator(cache)) {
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
    WorldReliefLoader loader(cache);
    require(!awaitViewport(loader, {mercator(2, 3), 12000, 0, 72}).empty(),
            "Partial full download prevented the installed draft from rendering");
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
    WorldReliefLoader loader(cache);
    require(!awaitViewport(loader, {mercator(2, 3), 12000, 0, 72}).empty(),
            "The installed NetCDF4 grid did not produce offline world terrain");
}

void checkViewportReplacement(const fs::path& cache) {
    std::atomic_uint wakeups{};
    const View latest{mercator(-68, -43), 2'000, 11, 76};
    const auto expected = selectReliefTiles(latest, viewport, 0).visible;
    {
        WorldReliefLoader loader(cache, [&] { ++wakeups; });
        for (int i = 0; i < 20; ++i) {
            const View elsewhere{mercator(125 + i, 30 - i), 1'000. + i * 40, 12. * i, 62. + i * 0.4};
            loader.requestViewport(elsewhere, viewport, true);
            loader.requestViewport(elsewhere, viewport, false);
        }
        const auto meshes = awaitViewport(loader, latest);
        require(meshes.size() == expected.size(), "Latest viewport did not receive all its world relief tiles");
        for (const auto& mesh : meshes) {
            require(std::ranges::any_of(expected, [&](auto tile) { return mesh->bounds == reliefTileBounds(tile); }),
                    "An obsolete viewport published a world relief tile");
        }
    }
    require(wakeups > 0, "World relief worker did not signal terrain availability before shutdown");

    for (int i = 0; i < 12; ++i) {
        WorldReliefLoader loader(cache, [&] { ++wakeups; });
        loader.requestViewport(latest, viewport, true);
        loader.requestViewport(latest, viewport, i % 2 == 0);
    }
}

void checkDownloadRetry(const fs::path& cache, const fs::path& fixture, bool suspend) {
    std::mutex mutex;
    std::condition_variable changed;
    unsigned notices = 0;
    std::atomic_uint attempts{};
    bool firstWakeMayReturn = !suspend;
    constexpr auto retryDelay = 20ms;
    WorldReliefLoader loader(cache, [&] {
        std::unique_lock lock(mutex);
        ++notices;
        changed.notify_all();
        if (notices == 1 && !firstWakeMayReturn) {
            // Pause the worker after scheduling its retry. A slow test
            // runner must have a chance to suspend before it can retry.
            changed.wait_for(lock, 3s, [&] { return firstWakeMayReturn; });
        }
    }, WorldReliefDownload{[&](const fs::path& directory, std::stop_token stop) {
        if (++attempts == 1) throw std::runtime_error("Simulated world relief transport failure");
        require(!stop.stop_requested(), "World download retry started with a cancelled token");
        importWorldRelief(directory, coarse, fixture);
    }, retryDelay});

    const View view{mercator(-68, -43), 2'000, 11, 76};
    loader.requestViewport(view, viewport, true);
    const auto waitFor = [&](unsigned count) {
        std::unique_lock lock(mutex);
        return changed.wait_for(lock, 3s, [&] { return notices >= count; });
    };
    require(waitFor(1), "The first failed download did not finish");
    if (suspend) {
        loader.requestViewport(view, viewport, false);
        loader.wait();
        {
            std::unique_lock lock(mutex);
            firstWakeMayReturn = true;
            changed.notify_all();
            require(!changed.wait_for(lock, retryDelay * 5, [&] { return attempts > 1; }),
                    "The world relief worker retried while the view was suspended");
        }
        loader.requestViewport(view, viewport, true);
    }
    require(waitFor(2), "The idle world relief worker did not wake at its retry deadline");
    const auto result = loader.take();
    require(attempts == 2 && result && !result->empty(), "The retry did not install and publish cached terrain");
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
        checkFlatOcean(directory.path);
        checkNoData(directory.path);
        checkResolutionChanges(directory.path, fixture);
        checkBadImports(directory.path, fixture);
        checkInterruptedDownload(directory.path, fixture);
        checkNetcdf4Cache(directory.path, fixture);
        checkViewportReplacement(cache);
        checkDownloadRetry(directory.path / "retry", fixture, false);
        checkDownloadRetry(directory.path / "retry-suspended", fixture, true);
        std::cout << "World relief tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
