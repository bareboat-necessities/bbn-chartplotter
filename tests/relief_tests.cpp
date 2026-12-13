/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/navigation.hpp"
#include "relief_fixtures.hpp"
#include "downloader/enc_archive.hpp"
#include "relief/enc_relief.hpp"
#include "relief/enc_polygon_union.hpp"
#include "relief/pacific_relief.hpp"
#include "relief/relief_coast.hpp"
#include "relief/relief_cache.hpp"
#include "relief/relief_loader.hpp"
#include "relief/relief_profile.hpp"
#include "relief/raster_sidecars.hpp"
#include "scheduler/worker_pool.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/elevation_raster.hpp"

#include <gdal_priv.h>
#include <ogr_spatialref.h>
#include <ogrsf_frmts.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <iostream>
#include <memory>
#include <numbers>
#include <optional>
#include <semaphore>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace {

constexpr int fixtureZoom = 10;
constexpr auto tileSize = chart::worldWidth / (1 << fixtureZoom);
using namespace relief_fixtures;

const chart::VerticalDatum& chartDatum() {
    static const auto datum = chart::VerticalDatum::s57(12, "relief-tests");
    return datum;
}

// Every source of these tests is in the chart's sounding datum unless a test
// says otherwise, so the frame relates them by identity.
chart::ReliefFrame chartFrame(const chart::VerticalDatumModel* model = nullptr) {
    static const std::array observations{chart::ReliefObservationSource{chartDatum(), "test ENC"}};
    return {chartDatum(), model, observations};
}

chart::ReliefRaster raster(const std::filesystem::path& path,
                           chart::ReliefRasterKind kind = chart::ReliefRasterKind::regional, bool landOnly = false,
                           std::optional<chart::VerticalDatum> datum = {}) {
    return {path, landOnly, kind, datum.value_or(chartDatum()), path.filename().string(), "fixture"};
}

void writeBostonRelief(const std::filesystem::path& cache) {
    // Match the 640x400 Boston snapshot so changing the scheduler's zoom
    // thresholds does not invalidate the offline fixture.
    constexpr chart::Point viewport{640, 400};
    const auto lower = chart::mercator(-71.016, 42.326);
    const auto upper = chart::mercator(-70.973, 42.350);
    chart::Navigation navigation;
    navigation.fit({lower.x, lower.y, upper.x, upper.y}, viewport, 1, 0, 80);
    for (const auto tile : chart::selectReliefTiles(navigation.view(), viewport, 0).visible) {
        writeReliefTile(cache, tile, true);
    }
}

void writeCachedRelief(const std::filesystem::path& cache) {
    const chart::ReliefTile west{fixtureZoom, 309, 378};
    const chart::ReliefTile east{fixtureZoom, 310, 378};
    writeReliefTile(cache, west);
    writeReliefTile(cache, west, true);
    writeReliefTile(cache, east, true);
    writeReliefTile(cache, {8, 41, 99});

    const auto dem = cache / "relief-v1" / "3dep" / "10" / "309" / "378.tif";
    writeReliefTile(cache, west, false, 100, dem, false);
    std::ofstream(dem.string() + ".vdatum") << R"({"VerticalDatum":"NAVD 88"})";
}

void testRawReliefDownload(const std::filesystem::path& cache) {
    const auto pacific = cache / "antimeridian";
    const auto boston = cache / "boston";
    const auto invalid = cache / "invalid";
    const chart::ReliefTile fixture{fixtureZoom, 309, 378};
    const auto netcdf = cache / "fixture.nc";
    const auto tiff = cache / "fixture.tif";
    writeReliefTile(cache, fixture, true, 0, netcdf);
    writeElevationFixture(tiff, chart::reliefTileBounds(fixture), [](double, double) { return 100; });
    std::atomic_size_t netcdfRequests{};
    std::atomic_size_t tiffRequests{};
    std::size_t metadataRequests{};
    bool invalidPayload{};
    std::string metadataBody;
    const auto transport = [&](std::string_view url, const std::filesystem::path& staged, std::stop_token) {
        const auto ocean = url.find("ETOPO_2022") != std::string_view::npos;
        if (!ocean && url.find("3DEPElevation") == std::string_view::npos) {
            throw std::runtime_error("Unexpected raw relief provider");
        }
        ++(ocean ? netcdfRequests : tiffRequests);
        if (invalidPayload) {
            const auto signature = ocean ? std::array<char, 4>{'C', 'D', 'F', 1} :
                                          std::array<char, 4>{'I', 'I', 42, 0};
            std::ofstream(staged, std::ios::binary).write(signature.data(), signature.size());
        } else std::filesystem::copy_file(ocean ? netcdf : tiff, staged);
    };
    const auto metadata = [&](std::string_view url, const std::filesystem::path& staged, std::stop_token) {
        if (url.find("3DEPElevation/ImageServer/query?") == std::string_view::npos) {
            throw std::runtime_error("Unexpected relief metadata provider");
        }
        ++metadataRequests;
        std::ofstream(staged) << metadataBody;
    };
    std::size_t completed{};
    std::size_t total{};
    std::vector<std::string> reports;
    const auto progress = [&](auto done, auto count, std::string_view detail) {
        if (done != ++completed) throw std::runtime_error("Raw relief download progress is out of order");
        total = count;
        reports.emplace_back(detail);
    };
    const auto run = [&](chart::Point center, double radius, const std::filesystem::path& directory, bool offline,
                         std::string_view expectedFailure = {}) {
        completed = 0;
        reports.clear();
        try {
            chart::downloadReliefRasters(center, radius, directory, offline, nullptr, progress, {}, transport, metadata,
                                         chart::parseReliefProviders("etopo,3dep"));
        } catch (const std::runtime_error&) {
            if (!expectedFailure.empty() && std::ranges::any_of(reports, [&](std::string_view report) {
                return report.find(expectedFailure) != std::string_view::npos;
            })) return;
            throw;
        }
        if (!expectedFailure.empty()) throw std::runtime_error("Raw relief accepted invalid or incomplete input");
    };
    const auto firstRaster = [](const std::filesystem::path& root, std::string_view extension) {
        for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
            if (entry.path().extension() == extension) return entry.path();
        }
        throw std::runtime_error("Raw relief did not publish a raster");
    };

    constexpr chart::Point antimeridian{179.99, 0}, massachusetts{-71.06, 42.35};
    invalidPayload = true;
    run(massachusetts, 0.01, invalid, false, "incomplete or unreadable elevation raster");
    if (std::ranges::any_of(std::filesystem::recursive_directory_iterator(invalid), [](const auto& entry) {
            return entry.is_regular_file();
        }) || metadataRequests != 0) {
        throw std::runtime_error("Raw relief published a signature without a readable raster");
    }
    invalidPayload = false;
    tiffRequests = 0;
    netcdfRequests = 0;
    run(antimeridian, 10, pacific, false);
    const auto etopo = pacific / "relief-v1" / "etopo";
    auto tileset = std::filesystem::directory_iterator(etopo);
    if (tileset == std::filesystem::directory_iterator{}) {
        throw std::runtime_error("Raw relief did not cache an ETOPO zoom level");
    }
    const auto zoom = tileset->path();
    const auto eastIndex = (1 << std::stoi(zoom.filename().string())) - 1;
    if (completed == 0 || completed != total || completed != netcdfRequests || tiffRequests != 0 ||
        ++tileset != std::filesystem::directory_iterator{} || !std::filesystem::is_directory(zoom / "0") ||
        !std::filesystem::is_directory(zoom / std::to_string(eastIndex))) {
        throw std::runtime_error("Raw relief around the antimeridian must cover both sides with ETOPO");
    }
    const std::size_t firstDownload = netcdfRequests;
    run(antimeridian, 10, pacific, true);
    if (completed != total || netcdfRequests != firstDownload) {
        throw std::runtime_error("Offline relief verification must reuse all raw rasters");
    }

    const auto brokenNetcdf = firstRaster(etopo, ".nc");
    std::filesystem::resize_file(brokenNetcdf, std::filesystem::file_size(brokenNetcdf) - 17);
    run(antimeridian, 10, pacific, true, "no readable cached raster");
    run(antimeridian, 10, pacific, false);
    if (netcdfRequests != firstDownload + 1 || std::filesystem::file_size(brokenNetcdf) != std::filesystem::file_size(netcdf)) {
        throw std::runtime_error("Raw relief did not repair the truncated NetCDF independently");
    }

    metadataBody = R"({"features":[]})";
    run(massachusetts, 64, boston, false, "downloaded but datum metadata failed");
    const auto usgs = boston / "relief-v1" / "3dep";
    if (completed != total || tiffRequests == 0 || !std::filesystem::is_directory(usgs / "8") ||
        !std::filesystem::is_directory(usgs / "9")) {
        throw std::runtime_error("Raw US relief must include 3DEP at the overview and eligible detail levels");
    }
    const auto firstTiffDownload = tiffRequests.load();
    const auto firstMetadataRequests = metadataRequests;
    run(massachusetts, 64, boston, true, "cached but datum metadata failed");
    if (metadataRequests != firstMetadataRequests) throw std::runtime_error("Offline relief requested datum metadata");
    metadataBody = R"({"features":[{"attributes":{"VerticalDatum":"NGVD 29"}}]})";
    run(massachusetts, 64, boston, false);
    if (tiffRequests != firstTiffDownload || metadataRequests != 2 * firstMetadataRequests) {
        throw std::runtime_error("Raw relief did not retry only missing 3DEP datum metadata");
    }
    const auto brokenTiff = firstRaster(usgs, ".tif");
    std::filesystem::resize_file(brokenTiff, std::filesystem::file_size(brokenTiff) - 17);
    run(massachusetts, 64, boston, true, "no readable cached raster");
    run(massachusetts, 64, boston, false);
    if (tiffRequests != firstTiffDownload + 1 || metadataRequests != 2 * firstMetadataRequests) {
        throw std::runtime_error("Raw relief did not repair the truncated TIFF while retaining datum metadata");
    }
    const auto islandCoverage = cache / "puerto-rico";
    chart::downloadReliefRasters(chart::Point{-66, 10}, 423, islandCoverage, false, nullptr, {}, {}, transport, metadata,
                                 chart::parseReliefProviders("3dep"));
    const auto detail = islandCoverage / "relief-v1" / "3dep" / "9";
    std::size_t islandTiles{};
    for (const auto& entry : std::filesystem::recursive_directory_iterator(detail)) {
        islandTiles += entry.path().extension() == ".tif";
    }
    if (islandTiles != 4) throw std::runtime_error("The radius should retain all four eligible 3DEP detail tiles");
    for (const auto& dir : {pacific, boston}) {
        for (const auto& entry : std::filesystem::directory_iterator(dir)) {
            if (entry.path().filename() != "relief-v1") {
                throw std::runtime_error("Raw relief download created a prepared artifact");
            }
        }
    }
}

void testAuxiliaryReliefTransport(const std::filesystem::path& cache) {
    const auto capped = chart::parseReliefProviders("aw3d30");
    bool rejected = false;
    try {
        chart::downloadReliefRasters(chart::Bounds{10, 45, 12, 47}, cache, true, nullptr, {}, {}, {}, {}, capped);
    } catch (const std::invalid_argument& error) {
        const std::string_view message(error.what());
        rejected = message.find("tile limit for aw3d30") != message.npos &&
                   message.find("smaller area") != message.npos;
    }
    if (!rejected) throw std::runtime_error("An oversized relief request must report the skipped provider");

    constexpr chart::Bounds area{10.010, 45.010, 10.013, 45.013};
    for (const auto& [id, host] : {std::pair{"mapzen", "elevation-tiles-prod"},
                                  std::pair{"srtm", "generic-mapping-tools.org"},
                                  std::pair{"aw3d30", "wasabisys.com"}}) {
        std::atomic_size_t calls{};
        const chart::ReliefDownload unavailable = [&](std::string_view url, const std::filesystem::path&,
                                                       std::stop_token) {
            if (url.find(host) == url.npos) throw std::runtime_error("Unexpected auxiliary relief request");
            ++calls;
            // Empty fixture output stands in for a tile not offered by the provider.
        };
        const auto selection = chart::parseReliefProviders(id);
        const auto download = [&] {
            chart::downloadReliefRasters(area, cache, false, nullptr, {}, {}, unavailable, {}, selection);
        };
        download();
        const auto requested = calls.load();
        download();
        if (requested == 0 || calls != requested) {
            throw std::runtime_error("Auxiliary relief bypassed the custom transport or ignored its negative cache");
        }
    }
}

template<class Sample>
void writeGebcoFixture(const std::filesystem::path& path, const char* name, GDALDataType type,
                       std::array<double, 6> affine, int side, Sample sample) {
    auto* memory = GetGDALDriverManager()->GetDriverByName("MEM");
    auto* netcdf = GetGDALDriverManager()->GetDriverByName("netCDF");
    if (!memory || !netcdf) throw std::runtime_error("GEBCO fixture drivers are unavailable");
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> raster(
        memory->Create("", side, side, 1, type, nullptr), GDALClose);
    OGRSpatialReference reference;
    if (!raster || reference.importFromEPSG(4326) != OGRERR_NONE ||
        raster->SetSpatialRef(&reference) != CE_None || raster->SetGeoTransform(affine.data()) != CE_None) {
        throw std::runtime_error("Creating a GEBCO source type fixture failed");
    }
    std::vector<float> samples(static_cast<std::size_t>(side) * side);
    for (int row = 0; row < side; ++row) {
        for (int column = 0; column < side; ++column) samples[row * side + column] = sample(column, row);
    }
    auto* band = raster->GetRasterBand(1);
    if (band->SetMetadataItem("NETCDF_VARNAME", name) != CE_None ||
        band->RasterIO(GF_Write, 0, 0, side, side, samples.data(), side, side, GDT_Float32, 0, 0, nullptr) != CE_None) {
        throw std::runtime_error("Writing a GEBCO source type fixture failed");
    }
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> output(
        netcdf->CreateCopy(path.c_str(), raster.get(), true, nullptr, nullptr, nullptr), GDALClose);
    if (!output) throw std::runtime_error("Publishing a GEBCO source type fixture failed");
}

void testWorldwideReliefProviderSelection(const std::filesystem::path& cache) {
    const auto index = [](chart::ReliefProvider provider) { return static_cast<std::size_t>(provider); };
    const auto defaults = chart::defaultReliefProviders();
    if (!defaults[index(chart::ReliefProvider::gebco)] || defaults[index(chart::ReliefProvider::etopo)]) {
        throw std::runtime_error("Global relief providers should not download duplicate defaults");
    }
    const auto empty = chart::parseReliefProviders("none");
    const auto selected = chart::parseReliefProviders("gebco, copernicus");
    if (std::ranges::any_of(empty, std::identity{}) ||
        std::ranges::count(selected, true) != 3 ||
        !selected[index(chart::ReliefProvider::copernicus90)] ||
        !selected[index(chart::ReliefProvider::copernicus30)]) {
        throw std::runtime_error("Relief provider selection did not expand the land DEM group");
    }

    std::filesystem::create_directories(cache);
    const auto netcdf = cache / "fixture.nc";
    const auto tid = chart::gebcoTypeIdentifierPath(netcdf);
    const std::array transform{179.8, 0.1, 0.0, 0.3, 0.0, -0.1};
    writeGebcoFixture(netcdf, "elevation", GDT_Int16, transform, 4, [](int, int) { return -2600; });
    writeGebcoFixture(tid, "tid", GDT_Byte, transform, 4, [](int, int) { return 11; });
    std::vector<std::string> requests;
    const auto transport = [&](std::string_view url, const std::filesystem::path& output, std::stop_token) {
        if (url.find("gebco_2026") == std::string_view::npos || url.find("horizStride=") == std::string_view::npos) {
            throw std::runtime_error("Expected selective GEBCO subset request");
        }
        requests.emplace_back(url);
        std::filesystem::copy_file(url.find("var=tid") != std::string_view::npos ? tid : netcdf, output);
    };
    const chart::Bounds crossing{179.9, 0.1, -179.9, 0.2};
    const auto onlyGebco = chart::parseReliefProviders("gebco");
    chart::downloadReliefRasters(crossing, cache, false, nullptr, {}, {}, transport, {}, onlyGebco);
    const auto downloaded = requests.size();
    if (downloaded < 4 || downloaded % 2 ||
        std::ranges::none_of(requests, [](const auto& url) { return url.find("west=-180") != std::string::npos; }) ||
        std::ranges::none_of(requests, [](const auto& url) { return url.find("east=180") != std::string::npos; })) {
        throw std::runtime_error("GEBCO antimeridian request did not cover both world copies");
    }
    for (std::size_t index = 0; index < downloaded; index += 2) {
        const auto& elevation = requests[index];
        const auto& types = requests[index + 1];
        if (elevation.find("var=elevation") == std::string::npos || types.find("var=tid") == std::string::npos ||
            elevation.substr(elevation.find("&north=")) != types.substr(types.find("&north="))) {
            throw std::runtime_error("GEBCO source types must use the same crop and stride as the elevations");
        }
    }
    chart::downloadReliefRasters(crossing, cache, true, nullptr, {}, {}, transport, {}, onlyGebco);
    if (requests.size() != downloaded) throw std::runtime_error("Offline GEBCO verification contacted the server");
    std::filesystem::path cachedTypes;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(cache / "relief-v1")) {
        if (entry.path().filename().string().ends_with(".tid.nc")) {
            cachedTypes = entry.path();
            break;
        }
    }
    if (cachedTypes.empty()) throw std::runtime_error("GEBCO type identifiers were not cached");
    std::filesystem::resize_file(cachedTypes, 4);
    chart::downloadReliefRasters(crossing, cache, false, nullptr, {}, {}, transport, {}, onlyGebco);
    if (requests.size() != downloaded + 1 || requests.back().find("var=tid") == std::string::npos) {
        throw std::runtime_error("Recovering GEBCO source types must reuse the cached elevation");
    }
    const auto staging = cachedTypes.parent_path() / ".dem-download-fixture";
    std::filesystem::create_directory(staging);
    std::filesystem::copy_file(cachedTypes, staging / cachedTypes.filename());
    auto derivative = cachedTypes.stem();
    derivative.replace_extension(".nc.converted.tif");
    std::ofstream(cachedTypes.parent_path() / derivative) << "incomplete converted TIFF";
    const auto counted = chart::reliefCacheStatus(cache, true);
    if (counted.invalid != 0 || counted.sourceTiles[index(chart::ReliefProvider::gebco)] != downloaded / 2) {
        throw std::runtime_error("Relief cache verification included a staged or derived raster");
    }
    std::filesystem::resize_file(cachedTypes, 4);
    const auto invalid = chart::reliefCacheStatus(cache, true);
    if (invalid.invalid != 1 || invalid.sourceTiles != counted.sourceTiles) {
        throw std::runtime_error("Relief cache verification missed a corrupt published source identifier raster");
    }
}

void testGebcoTypeIdentifiers(const std::filesystem::path& cache) {
    std::filesystem::create_directories(cache);
    const auto elevation = cache / "elevation.nc";
    const auto path = chart::gebcoTypeIdentifierPath(elevation);
    const std::array affine{179.8, 0.1, 0.0, 0.3, 0.0, -0.1};
    writeGebcoFixture(elevation, "elevation", GDT_Int16, affine, 4, [](int, int) { return -2600; });
    const auto identifierFixture = [&](std::array<double, 6> lattice) {
        writeGebcoFixture(path, "tid", GDT_Byte, lattice, 4, [](int x, int) {
            return std::array{11, 41, 12, 127}[x];
        });
        return chart::GebcoTypeIdentifiers{path, chart::gebcoTypeIdentifierIdentity(path)};
    };
    const auto identifiers = identifierFixture(affine);
    const auto west = chart::mercator(179.85, 0.25);
    constexpr int side = 4;
    const auto step = chart::metersPerDegree / 10;
    const auto wrappedWest = chart::Point{west.x - chart::worldWidth, west.y};
    const auto sampled = chart::sampleGebcoDirectCells(elevation, identifiers, west, step, side);
    const auto wrapped = chart::sampleGebcoDirectCells(elevation, identifiers, wrappedWest, step, side);
    if (sampled != wrapped || sampled != std::vector<std::uint8_t>{1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0}) {
        throw std::runtime_error("GEBCO source classes must use their nearest cell across the date line");
    }
    auto shifted = affine;
    shifted[0] += 0.05;
    const auto mismatch = identifierFixture(shifted);
    if (chart::validGebcoTypeIdentifiers(elevation, path) ||
        !chart::sampleGebcoDirectCells(elevation, mismatch, west, step, side).empty() ||
        !chart::sampleGebcoDirectCells(elevation, identifiers, west, step, side).empty()) {
        throw std::runtime_error("Misaligned or replaced GEBCO source types must fall back to heights alone");
    }
}

void testReliefCacheVerification(const std::filesystem::path& cache) {
    const auto root = cache / "relief-v1";
    const auto unreferenced = root / "etopo" / "10" / "309" / "378.tif";
    const auto emptySurvey = root / chart::reliefProviderCacheKey(chart::ReliefProvider::gmrt) /
        "10" / "309" / "378.tif";
    std::filesystem::create_directories(unreferenced.parent_path());
    std::filesystem::create_directories(emptySurvey.parent_path());
    auto* driver = GetGDALDriverManager()->GetDriverByName("GTiff");
    {
        const std::unique_ptr<GDALDataset, decltype(&GDALClose)> raster(
            driver ? driver->Create(unreferenced.c_str(), 8, 8, 1, GDT_Float32, nullptr) : nullptr, GDALClose);
        if (!raster || raster->GetRasterBand(1)->Fill(5) != CE_None) {
            throw std::runtime_error("Could not create an unreferenced relief fixture");
        }
    }
    const auto tile = chart::reliefTileBounds({10, 309, 378});
    writeElevationFixture(emptySurvey, tile, [](double, double) { return noElevation; });
    const auto status = chart::reliefCacheStatus(cache, true);
    if (status.invalid != 1 || status.sourceTiles[static_cast<std::size_t>(chart::ReliefProvider::gmrt)] != 1) {
        throw std::runtime_error("Cache verification must reject unreferenced rasters and accept an empty GMRT crop");
    }

    const auto restricted = root / chart::reliefProviderCacheKey(chart::ReliefProvider::mapzen) / "10" / "310";
    std::filesystem::create_directories(restricted);
    std::filesystem::permissions(restricted, std::filesystem::perms::none);
    std::error_code access;
    const std::filesystem::directory_iterator probe(restricted, access);
    const auto inspected = chart::reliefCacheStatus(cache, true);
    std::filesystem::permissions(restricted, std::filesystem::perms::owner_all);
    if (access == std::errc::permission_denied && inspected.invalid != 2) {
        throw std::runtime_error("An inaccessible crop directory must fail cache verification");
    }

    const auto noaa = root / chart::reliefProviderCacheKey(chart::ReliefProvider::noaaCrm) / "10" / "309" / "378.tif";
    std::filesystem::create_directories(noaa.parent_path());
    writeElevationFixture(noaa, tile, [](double, double) { return -50.0F; });
    if (chart::reliefCacheStatus(cache, true).invalid != 2) {
        throw std::runtime_error("NOAA CRM cache verification accepted a crop without its vertical datum");
    }
    {
        const std::unique_ptr<GDALDataset, decltype(&GDALClose)> raster(
            static_cast<GDALDataset*>(GDALOpenEx(noaa.c_str(), GDAL_OF_RASTER | GDAL_OF_UPDATE,
                                                 nullptr, nullptr, nullptr)), GDALClose);
        if (!raster || raster->SetMetadataItem("VERTICAL_DATUM", "EGM2008") != CE_None) {
            throw std::runtime_error("Could not store a NOAA CRM fixture datum");
        }
    }
    if (chart::reliefCacheStatus(cache, true).invalid != 1) {
        throw std::runtime_error("NOAA CRM cache verification rejected a crop with a verified vertical datum");
    }
}

void testGebcoTypeQualityFeather(const std::filesystem::path& cache) {
    std::filesystem::create_directories(cache);
    const auto elevation = cache / "gebco.nc";
    const auto path = chart::gebcoTypeIdentifierPath(elevation);
    const auto survey = cache / "survey.tif";
    const std::array transform{-0.5, 0.1, 0.0, 0.5, 0.0, -0.1};
    const chart::Bounds bounds{-20000, -20000, 20000, 20000};
    writeGebcoFixture(elevation, "elevation", GDT_Int16, transform, 10, [](int, int) { return -2600; });
    writeGebcoFixture(path, "tid", GDT_Byte, transform, 10, [](int, int) { return 11; });
    writeElevationFixture(survey, bounds, [](double x, double) { return x >= 0 ? -3200.0F : noElevation; });
    auto local = raster(survey, chart::ReliefRasterKind::regional, false,
                        chart::VerticalDatum::unknown("survey fixture"));
    local.nativePreview = chart::ReliefNativePreview::surveyedWater;
    auto global = raster(elevation, chart::ReliefRasterKind::regional, false,
                         chart::VerticalDatum::regional("GEBCO:nominal"));
    global.nativePreview = chart::ReliefNativePreview::combined;
    chart::ReliefMeshInputs input;
    input.frame = chartFrame().datum;
    input.rasters = {local, global};
    constexpr auto intervals = 40;
    const auto plainKey = input.cacheKey({10, 512, 512}, intervals);
    const auto estimated = chart::prepareReliefMesh(bounds, chartFrame(), input.rasters, intervals);
    input.rasters.back().gebcoTypes = {path, chart::gebcoTypeIdentifierIdentity(path)};
    const auto measured = chart::prepareReliefMesh(bounds, chartFrame(), input.rasters, intervals);
    if (!plainKey || plainKey == input.cacheKey({10, 512, 512}, intervals) ||
        !estimated.offshoreGrid.visualOnly || !measured.offshoreGrid.visualOnly) {
        throw std::runtime_error("GEBCO source types must change the cache input without granting datum authority");
    }
    const auto index = (intervals / 2 + 1) * measured.offshoreGrid.width + (intervals / 2 + 1);
    const auto height = measured.offshoreGrid.elevations.at(index);
    if (!(height > estimated.offshoreGrid.elevations.at(index) && height < -2600 &&
          measured.offshoreGrid.elevations.at(index + 8) == -3200)) {
        throw std::runtime_error("Survey transitions should keep more of the measured GEBCO baseline at their edges");
    }
    for (const auto* mesh : {&estimated, &measured}) {
        const auto& heights = mesh->offshoreGrid.elevations;
        float largestStep{};
        for (auto i = index - 3; i < index + 8; ++i) {
            largestStep = std::max(largestStep, std::abs(heights.at(i + 1) - heights.at(i)));
        }
        if (heights.at(index - 3) != -2600 || heights.at(index + 8) != -3200 || largestStep > 300) {
            throw std::runtime_error("A survey feather interval retained more than half the source height step");
        }
        if (std::ranges::any_of(mesh->physical, [](float z) { return std::isfinite(z); })) {
            throw std::runtime_error("The nominal survey transition produced physical elevations");
        }
    }

    // Reopen the same source footprint through neighboring windows. Their
    // edge cuts through the transition, one knot inside the survey.
    constexpr double edge = 1000;
    const chart::Bounds west{edge - 40000, -20000, edge, 20000};
    const chart::Bounds east{edge, -20000, edge + 40000, 20000};
    const auto westMesh = chart::prepareReliefMesh(west, chartFrame(), input.rasters, intervals);
    const auto eastMesh = chart::prepareReliefMesh(east, chartFrame(), input.rasters, intervals);
    const auto a = vertexAt(westMesh, {edge, 0});
    const auto b = vertexAt(eastMesh, {edge, 0});
    if (!a || !b) throw std::runtime_error("A survey transition omitted a shared boundary knot");
    const auto& left = westMesh.vertices[*a];
    const auto& right = eastMesh.vertices[*b];
    if (left.elevation != right.elevation || !(left.elevation > -3200 && left.elevation < -2600) ||
        left.nx != right.nx || left.ny != right.ny || left.nz != right.nz) {
        throw std::runtime_error("Neighboring survey windows disagreed about the shared transition profile");
    }
}

void testCoastalSurveyPreview(const std::filesystem::path& cache) {
    std::filesystem::create_directories(cache);
    const auto path = cache / "coastal-survey.tif";
    const chart::Bounds bounds{-100, -100, 100, 100};
    writeElevationFixture(path, bounds, [](double, double) { return -8.0F; });
    auto coastal = raster(path, chart::ReliefRasterKind::regional, false,
                          chart::VerticalDatum::unknown("coastal lidar fixture"));
    coastal.nativePreview = chart::ReliefNativePreview::surveyedCoastalWater;
    const std::array rasters{coastal};
    const auto mesh = chart::prepareReliefMesh(bounds, chartFrame(), rasters, 40);
    if (mesh.indices.empty() ||
        std::ranges::any_of(mesh.vertices, [](const auto& vertex) { return vertex.elevation != -8; }) ||
        std::ranges::any_of(mesh.physical, [](float height) { return std::isfinite(height); })) {
        throw std::runtime_error("Shallow coastal survey should render outside charts without returning physical depths");
    }
}

void testEstimatedCoastalPreview(const std::filesystem::path& cache) {
    std::filesystem::create_directories(cache);
    const chart::Bounds bounds{-100, -100, 100, 100};
    const auto estimatePath = cache / "optical.tif";
    const auto surveyPath = cache / "measured.tif";
    const auto baselinePath = cache / "baseline.tif";
    const auto gebcoPath = cache / "gebco.nc";
    const auto tidPath = chart::gebcoTypeIdentifierPath(gebcoPath);
    const std::array transform{-0.5, 0.1, 0.0, 0.5, 0.0, -0.1};
    writeGebcoFixture(gebcoPath, "elevation", GDT_Int16, transform, 10, [](int, int) { return -22; });
    writeGebcoFixture(tidPath, "tid", GDT_Byte, transform, 10, [](int, int) { return 11; });
    writeElevationFixture(estimatePath, bounds, [](double x, double) { return x >= 0 ? -4.0F : noElevation; });
    writeElevationFixture(surveyPath, bounds, [](double, double) { return -17.0F; });
    writeElevationFixture(baselinePath, bounds, [](double, double) { return -12.0F; });
    auto estimate = raster(estimatePath, chart::ReliefRasterKind::regional, false, chart::VerticalDatum::unknown("optical depth"));
    estimate.nativePreview = chart::ReliefNativePreview::estimatedCoastalWater;
    auto survey = raster(surveyPath, chart::ReliefRasterKind::regional, false, chart::VerticalDatum::unknown("measured depth"));
    survey.nativePreview = chart::ReliefNativePreview::surveyedCoastalWater;
    auto draft = raster(baselinePath, chart::ReliefRasterKind::regional, false, chart::VerticalDatum::regional("nominal MSL"));
    draft.nativePreview = chart::ReliefNativePreview::combined;
    auto direct = raster(gebcoPath, chart::ReliefRasterKind::regional, false, chart::VerticalDatum::regional("GEBCO:nominal"));
    direct.nativePreview = chart::ReliefNativePreview::combined;
    direct.gebcoTypes = {tidPath, chart::gebcoTypeIdentifierIdentity(tidPath)};
    const auto resolved = raster(baselinePath);
    constexpr chart::Point outside{-60, 0}, inside{60, 0};
    const auto optical = chart::prepareReliefMesh(bounds, chartFrame(), std::array{estimate, draft}, 40);
    const auto surveyed = chart::prepareReliefMesh(bounds, chartFrame(), std::array{estimate, survey, draft}, 40);
    const auto authoritative = chart::prepareReliefMesh(bounds, chartFrame(), std::array{estimate, resolved}, 40);
    const auto measured = chart::prepareReliefMesh(bounds, chartFrame(), std::array{estimate, direct}, 40);
    const auto overlapping = chart::prepareReliefMesh(bounds, chartFrame(), std::array{estimate, draft, direct}, 40);
    const auto matches = [](const chart::ReliefMesh& mesh, chart::Point point, float expected) {
        const auto z = surfaceAt(mesh, point);
        return z && std::abs(*z - expected) < 0.01F;
    };
    if (!matches(optical, outside, -12) || !matches(optical, inside, -4) || !matches(surveyed, inside, -17) ||
        !matches(authoritative, inside, -12) || !matches(measured, inside, -22) || !matches(overlapping, inside, -12) ||
        !std::isnan(physicalAt(optical, inside)) || !std::isnan(physicalAt(overlapping, inside)) ||
        !(std::abs(physicalAt(authoritative, inside) + 12) <= 0.01F)) {
        throw std::runtime_error("Modeled coastal relief must preserve the supported physical depth and source footprint");
    }
}

void testCoastalCacheWithNoDrawableWater(const std::filesystem::path& cache) {
    const chart::ReliefTile tile{14, 16208, 10045};
    const auto rasterPath = cache / "relief-v1" / chart::reliefProviderCacheKey(chart::ReliefProvider::linzCoastal) /
        "14" / "16208" / "10045.tif";
    std::filesystem::create_directories(rasterPath.parent_path());
    writeElevationFixture(rasterPath, chart::reliefTileBounds(tile), [](double, double) { return -1.0F; });
    chart::WorkerPool pool(2);
    for (int attempt = 0; attempt < 2; ++attempt) {
        const auto result = chart::prepareCachedRelief(pool, cache, {}, {}, {});
        if (result.total != 1 || result.ready != 0 || result.skipped != 1) {
            throw std::runtime_error("A valid coastal donor without safe visual coverage must be skipped");
        }
    }
}

void testNominalReliefIsVisual(const std::filesystem::path& cache) {
    const auto path = cache / "nominal-gebco.tif";
    const auto bounds = chart::reliefTileBounds({fixtureZoom, 309, 378});
    writeElevationFixture(path, bounds, [](double, double) { return -2600; });
    auto visual = raster(path, chart::ReliefRasterKind::regional, false, chart::VerticalDatum::regional("GEBCO:nominal"));
    visual.nativePreview = chart::ReliefNativePreview::combined;
    const std::array rasters{visual};
    const auto mesh = chart::prepareReliefMesh(bounds, chartFrame(), rasters, 48);
    if (mesh.indices.empty() || mesh.offshoreGrid.width == 0 ||
        std::ranges::any_of(mesh.physical, [](float height) { return std::isfinite(height); }) ||
        std::ranges::any_of(mesh.vertices, [](const auto& vertex) { return vertex.elevation != -2600; }) ||
        std::isfinite(mesh.physicalOnTriangle({mesh.indices[0], mesh.indices[1], mesh.indices[2]},
                                              {0.25, 0.25, 0.5}))) {
        throw std::runtime_error("Nominal bathymetry must draw a simplified surface without giving physical depths");
    }
    const auto saved = cache / "nominal-gebco.mesh";
    chart::writeReliefMesh(saved, mesh);
    const auto reopened = chart::readReliefMesh(saved);
    if (!reopened || !reopened->offshoreGrid.visualOnly || reopened->offshoreGrid.width != mesh.offshoreGrid.width ||
        std::isfinite(reopened->physicalOnTriangle({mesh.indices[0], mesh.indices[1], mesh.indices[2]},
                                                   {0.25, 0.25, 0.5}))) {
        throw std::runtime_error("Reopening nominal relief restored a physical depth");
    }
}

void testStitchedVisualPhysicalDepth(const std::filesystem::path& cache) {
    constexpr chart::Bounds visualBounds{0, 0, 2000, 2000};
    constexpr chart::Bounds northBounds{0, 2000, 2000, 4000};
    constexpr chart::Bounds westBounds{-2000, 0, 0, 2000};
    constexpr int intervals = 40;
    const auto nominalPath = cache / "visual-corner.tif";
    const auto resolvedPath = cache / "resolved-corner.tif";
    writeElevationFixture(nominalPath, visualBounds, [](double, double) { return -2600.0F; });
    writeElevationFixture(resolvedPath, {-2000, 0, 2000, 4000}, [](double, double) { return -2400.0F; });
    auto nominal = raster(nominalPath, chart::ReliefRasterKind::regional, false,
                          chart::VerticalDatum::regional("GEBCO:nominal"));
    nominal.nativePreview = chart::ReliefNativePreview::combined;
    const std::array nominalSources{nominal}, resolvedSources{raster(resolvedPath)};
    const auto prepare = [&](chart::Bounds bounds, std::span<const chart::ReliefRaster> sources, bool decimate = true) {
        return std::make_shared<const chart::ReliefMesh>(
            chart::prepareReliefMesh(bounds, chartFrame(), sources, intervals, {}, {}, {}, {}, {}, decimate));
    };
    const auto visual = prepare(visualBounds, nominalSources);
    const auto dense = prepare(visualBounds, nominalSources, false);
    const auto north = prepare(northBounds, resolvedSources);
    const auto west = prepare(westBounds, resolvedSources);
    if (!visual->offshoreGrid.visualOnly || dense->offshoreGrid.width) {
        throw std::runtime_error("The visual stitching fixture needs both sparse and dense meshes");
    }
    for (const auto& input : {visual, dense}) {
        const auto joined = chart::stitchReliefMeshes(std::array{input, north, west});
        if (joined.tiles.size() != 3 || !joined.issues.empty()) {
            throw std::runtime_error("The visual tile did not stitch to both resolved neighbors");
        }
        const auto& mesh = *joined.tiles.front().mesh;
        // The first cell keeps its dense triangulation. Its northwest face
        // touches both seams, but the other face still has an unresolved vertex.
        const auto physical = [&](std::size_t first) {
            return mesh.physicalOnTriangle({mesh.indices.at(first), mesh.indices.at(first + 1),
                                            mesh.indices.at(first + 2)}, {0.25, 0.25, 0.5});
        };
        if (physical(0) != -2400 || !std::isnan(physical(3))) {
            throw std::runtime_error("Picking a stitched visual tile lost its resolved corner depth or exposed a nominal depth");
        }
    }
}

void testResolvedHeightsReplaceNominalPreview(const std::filesystem::path& cache) {
    std::filesystem::create_directories(cache);
    const chart::Bounds bounds{-100, -100, 100, 100};
    const auto nominalPath = cache / "nominal-gebco.tif";
    const auto resolvedPath = cache / "resolved-grid.tif";
    writeElevationFixture(nominalPath, bounds, [](double, double) { return -3000.0F; });
    writeElevationFixture(resolvedPath, bounds, [](double, double) { return -2500.0F; });
    auto nominal = raster(nominalPath, chart::ReliefRasterKind::regional, false,
                          chart::VerticalDatum::regional("GEBCO:nominal"));
    nominal.nativePreview = chart::ReliefNativePreview::combined;
    const std::array rasters{nominal, raster(resolvedPath)};
    const auto mesh = chart::prepareReliefMesh(bounds, chartFrame(), rasters, 40);
    if (mesh.indices.empty() || std::ranges::any_of(mesh.indices, [&](auto index) {
            return mesh.vertices.at(index).elevation != -2500 || mesh.physical.at(index) != -2500;
        })) {
        throw std::runtime_error("A nominal preview replaced a later datum-resolved elevation");
    }
}

void testCopernicusFallbackCoverage(const std::filesystem::path& cache) {
    const std::array tiles{chart::ReliefTile{13, 2301, 3061}, chart::ReliefTile{13, 2301, 3062}};
    const auto north = chart::reliefTileBounds(tiles.front());
    const auto width = north.east - north.west;
    const auto latitude = [](double y) {
        constexpr auto radians = std::numbers::pi / 180.0;
        return std::atan(std::sinh(y * radians / chart::metersPerDegree)) / radians;
    };
    const chart::Bounds area{(north.west + width * 0.1) / chart::metersPerDegree,
        latitude(north.south - width * 0.75), (north.east - width * 0.1) / chart::metersPerDegree,
        latitude(north.south + width * 0.75)};
    const auto path = [&](chart::ReliefTile tile) {
        return cache / "relief-v1" / chart::reliefProviderCacheKey(chart::ReliefProvider::copernicus30) /
            std::to_string(tile.zoom) / std::to_string(tile.x) / (std::to_string(tile.y) + ".tif");
    };
    std::filesystem::create_directories(path(tiles.front()).parent_path());
    for (auto tile : tiles) {
        writeElevationFixture(path(tile), chart::reliefTileBounds(tile), [](double, double) { return 80.0F; });
    }
    int covered{};
    int missing{};
    const auto progress = [&](std::size_t, std::size_t, std::string_view label) {
        covered += label.find("covered by cached Copernicus GLO-30") != std::string_view::npos;
        missing += label.find("no readable cached raster") != std::string_view::npos;
    };
    const auto verify = [&] {
        chart::downloadReliefRasters(area, cache, true, nullptr, progress, {}, {}, {},
                                    chart::parseReliefProviders("copernicus"));
    };
    verify();
    if (covered != 2 || missing != 0) throw std::runtime_error("Complete GLO-30 crops should cover the GLO-90 requests");
    writeElevationFixture(path(tiles.front()), north, [&](double x, double) {
        return x < north.center().x ? noElevation : 80.0F;
    });
    bool needsCoarse = false;
    covered = 0;
    try {
        verify();
    } catch (const std::runtime_error&) {
        needsCoarse = missing == 1 && covered == 1;
    }
    if (!needsCoarse) throw std::runtime_error("An incomplete GLO-30 crop suppressed its GLO-90 fallback");

    // Hold both provider workers after their first cache probes. Publish the
    // finer crops before either worker reserves memory for its download.
    chart::ResourceManager resources({.temporaryBytes = 16U << 20});
    auto held = resources.tryReserve(chart::ResourceKind::download, 16U << 20, chart::Priority::visibleChart);
    if (!held) throw std::runtime_error("Could not hold the Copernicus fixture download budget");
    const auto late = cache / "late";
    std::stop_source cancel;
    int lateCovered{};
    auto job = std::async(std::launch::async, [&] {
        chart::downloadReliefRasters(area, late, false, &resources,
            [&](std::size_t, std::size_t, std::string_view label) {
                lateCovered += label.find("covered by cached Copernicus GLO-30") != label.npos;
            }, cancel.get_token(), [](std::string_view, const std::filesystem::path&, std::stop_token) {
                throw std::runtime_error("A published GLO-30 crop should bypass the network");
            }, {}, chart::parseReliefProviders("copernicus"));
    });
    try {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (resources.snapshot().pending < 2 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (resources.snapshot().pending != 2) throw std::runtime_error("Both Copernicus workers must wait for capacity");
        for (auto tile : tiles) {
            const auto output = late / path(tile).lexically_relative(cache);
            std::filesystem::create_directories(output.parent_path());
            writeElevationFixture(output, chart::reliefTileBounds(tile), [](double, double) { return 80.0F; });
        }
    } catch (...) {
        cancel.request_stop();
        throw;
    }
    held.reset();
    job.get();
    if (lateCovered != 2) throw std::runtime_error("The late GLO-30 substitution must report covered GLO-90 requests");
}

void testSurveyedWaterPreviewHalo(const std::filesystem::path& cache) {
    const auto path = cache / "surveyed-water.tif";
    const auto bounds = chart::reliefTileBounds({fixtureZoom, 309, 378});
    constexpr float depth = -3200.0F;
    constexpr int intervals = 40;
    writeElevationFixture(path, bounds, [](double, double) { return depth; });
    auto survey = raster(path, chart::ReliefRasterKind::regional, false,
                         chart::VerticalDatum::unknown("survey fixture"));
    survey.nativePreview = chart::ReliefNativePreview::surveyedWater;

    // Without another source, retain water whose normal-stencil knots all
    // have a fully covered neighborhood.
    const std::array rasters{survey};
    const auto mesh = chart::prepareReliefMesh(bounds, chartFrame(), rasters, intervals);
    if (!mesh.offshoreGrid.visualOnly || mesh.offshoreGrid.width != intervals + 3u ||
        std::ranges::any_of(mesh.offshoreGrid.elevations, [](float value) { return value != depth; }) ||
        std::ranges::any_of(mesh.physical, [](float value) { return std::isfinite(value); })) {
        throw std::runtime_error("A fully covered survey must retain visual heights throughout the normal halo");
    }
}

void testSurveyNormalsAcrossTileEdge(const std::filesystem::path& cache) {
    std::filesystem::create_directories(cache);
    constexpr chart::Bounds west{-40000, -20000, 0, 20000};
    constexpr chart::Bounds east{0, -20000, 40000, 20000};
    constexpr int intervals = 40;
    const auto surveyPath = cache / "survey.tif";
    const auto baselinePath = cache / "baseline.tif";
    // The missing column is three knots east of the common edge. It affects
    // an incident face's normal even though the edge height stays unchanged.
    writeElevationFixture(surveyPath, west, [](double x, double) { return x < 3000 ? -3200.0F : noElevation; });
    writeElevationFixture(baselinePath, {-40000, -40000, 40000, 40000}, [](double, double) { return -2600.0F; });
    auto survey = raster(surveyPath, chart::ReliefRasterKind::regional, false,
                         chart::VerticalDatum::unknown("survey fixture"));
    survey.nativePreview = chart::ReliefNativePreview::surveyedWater;
    auto baseline = raster(baselinePath, chart::ReliefRasterKind::regional, false,
                           chart::VerticalDatum::regional("GEBCO:nominal"));
    baseline.nativePreview = chart::ReliefNativePreview::combined;
    const std::array rasters{survey, baseline};
    const auto left = chart::prepareReliefMesh(west, chartFrame(), rasters, intervals);
    const auto right = chart::prepareReliefMesh(east, chartFrame(), rasters, intervals);
    const auto leftEdge = vertexAt(left, {});
    const auto rightEdge = vertexAt(right, {});
    if (!leftEdge || !rightEdge) throw std::runtime_error("The survey omitted a shared edge vertex");
    const auto& a = left.vertices[*leftEdge];
    const auto& b = right.vertices[*rightEdge];
    if (a.elevation != -3200 || b.elevation != a.elevation ||
        !(std::abs(b.nx) >= 0.01F && std::abs(a.nx - b.nx) <= 1e-6F &&
          std::abs(a.ny - b.ny) <= 1e-6F && std::abs(a.nz - b.nz) <= 1e-6F)) {
        throw std::runtime_error("A three-knot survey boundary changed the shared terrain normal");
    }
}

void testSurveyPreviewRetainsResolvedDepth(const std::filesystem::path& cache) {
    std::filesystem::create_directories(cache);
    constexpr chart::Bounds bounds{-100, -100, 100, 100};
    const auto surveyPath = cache / "survey.tif";
    const auto baselinePath = cache / "resolved.tif";
    writeElevationFixture(surveyPath, bounds, [](double, double) { return -100.0F; });
    writeElevationFixture(baselinePath, bounds, [](double, double) { return -200.0F; });
    auto survey = raster(surveyPath, chart::ReliefRasterKind::regional, false,
                         chart::VerticalDatum::unknown("survey fixture"));
    survey.nativePreview = chart::ReliefNativePreview::surveyedWater;
    const std::array rasters{survey, raster(baselinePath)};
    const auto mesh = chart::prepareReliefMesh(bounds, chartFrame(), rasters, 40);
    if (mesh.indices.empty() || std::ranges::any_of(mesh.indices, [&](auto index) {
            return mesh.vertices.at(index).elevation != -100 || mesh.physical.at(index) != -200;
        }) || mesh.physicalOnTriangle({mesh.indices[0], mesh.indices[1], mesh.indices[2]}, {0.25, 0.25, 0.5}) != -200) {
        throw std::runtime_error("A nominal survey preview removed the resolved physical depth");
    }
}

void testRawGridMemo(const std::filesystem::path& cache) {
    const chart::ReliefTile tile{fixtureZoom, 309, 378};
    writeReliefTile(cache, tile, true);
    auto raw = reliefPath(cache, tile);
    raw.replace_extension(".nc");
    const auto memo = cache / "relief-mesh-v7" / "raw-grid-v2-etopo-10-309-378.nc.memo";
    const auto memoText = [&] {
        std::ifstream input(memo);
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    chart::WorkerPool pool(1);
    const auto prepare = [&] { return chart::prepareCachedRelief(pool, cache, {}, {}, {}, {}, {}, false); };
    const auto cold = prepare();
    const auto verified = memoText();
    if (cold.ready != 1 || cold.total != 1 || !verified.ends_with("\nEGM2008")) {
        throw std::runtime_error("Relief preparation did not memoize the verified ETOPO grid and datum");
    }

    std::ofstream(memo, std::ios::trunc) << "partial memo";
    chart::relief_profile::reset();
    const auto warm = prepare();
    const auto profile = chart::relief_profile::snapshot();
    using chart::relief_profile::Counter;
    if (warm.ready != 1 || memoText() != verified ||
        profile.counters[static_cast<std::size_t>(Counter::meshCacheHits)] != 1) {
        throw std::runtime_error("An unreadable raster memo did not fall back to validation and reuse the mesh");
    }

    const auto conversion = [&] {
        for (const auto& entry : std::filesystem::directory_iterator(raw.parent_path())) {
            if (entry.path().extension() == ".tif") return entry.path();
        }
        throw std::runtime_error("The NetCDF relief tile did not produce a converted TIFF");
    };
    const auto converted = conversion();
    auto netcdfPam = raw;
    netcdfPam += ".aux.xml";
    std::ofstream(netcdfPam) << "<PAMDataset><Metadata><MDI key='fixture'>sidecar</MDI></Metadata></PAMDataset>";
    if (prepare().ready != 1 || conversion() == converted) {
        throw std::runtime_error("Changing GDAL sidecar identity reused the old NetCDF conversion");
    }
    std::filesystem::remove(netcdfPam);

    auto replacement = raw;
    replacement += ".new";
    std::filesystem::copy_file(raw, replacement);
    {
        std::fstream corrupted(replacement, std::ios::in | std::ios::out | std::ios::binary);
        corrupted.write("bad!", 4);
    }
    std::filesystem::last_write_time(replacement, std::filesystem::last_write_time(raw));
    std::filesystem::rename(replacement, raw);
    const auto stale = prepare();
    if (stale.ready != 0 || stale.total != 1) {
        throw std::runtime_error("A memo allowed a replaced corrupt raster with the same size and mtime");
    }

    const auto auxiliaryCache = cache / "auxiliary";
    const auto tiff = reliefPath(auxiliaryCache, tile);
    writeReliefTile(auxiliaryCache, tile, false, 0, {}, false);
    auto pam = tiff;
    pam += ".aux.xml";
    const auto prepareAuxiliary = [&] {
        return chart::prepareCachedRelief(pool, auxiliaryCache, {}, {}, {}, {}, {}, false);
    };
    const auto writePam = [&](double scale) {
        std::ofstream(pam, std::ios::trunc)
            << "<PAMDataset><Metadata><MDI key='source'>ETOPO 2022</MDI>"
               "<MDI key='vertical'>EGM2008 height</MDI></Metadata><PAMRasterBand band='1'><Scale>"
            << scale << "</Scale></PAMRasterBand></PAMDataset>";
    };
    if (prepareAuxiliary().ready != 0) throw std::runtime_error("Untagged ETOPO tile had a usable datum");
    writePam(1);
    if (prepareAuxiliary().ready != 1) throw std::runtime_error("The added GDAL sidecar did not supply the datum");
    writePam(2);
    chart::relief_profile::reset();
    if (prepareAuxiliary().ready != 1 ||
        chart::relief_profile::snapshot().counters[static_cast<std::size_t>(Counter::meshCacheHits)] != 0) {
        throw std::runtime_error("Changing the GDAL sidecar reused the old relief mesh");
    }
    std::filesystem::remove(pam);
    if (prepareAuxiliary().ready != 0) throw std::runtime_error("Removing the GDAL sidecar kept its datum");
}

void testUnavailableRasterCoverage(const std::filesystem::path& cache) {
    const chart::Bounds tile{-200, -200, 200, 200};
    // Only half of the target tile intersects the source, so the omitted
    // count also checks the boundary of the GDAL warp and its normal halo.
    const chart::Bounds sourceBounds{-395, -195, 5, 205}; // Half a target pixel off axis.
    const auto path = cache / "unavailable-coverage.tif";
    const auto water = encodePolygon(polygon(std::array{chart::Point{-250, -250}, chart::Point{250, -250},
                                                        chart::Point{250, 250}, chart::Point{-250, 250}}));
    const std::array masks{chart::ReliefSurfaceMask{{}, water}};
    const auto coverageWarps = [] {
        return chart::relief_profile::snapshot().counters[
            static_cast<std::size_t>(chart::relief_profile::Counter::coverageWarps)];
    };
    for (const auto positive : {false, true}) {
        writeElevationFixture(path, sourceBounds, [positive](double, double) { return positive ? 8.0F : -8.0F; });
        auto source = raster(path, chart::ReliefRasterKind::regional, false, chart::VerticalDatum::egm2008());
        source.identity = chart::relief_detail::rawTiffIdentity(path);
        if (source.identity.empty()) throw std::runtime_error("Missing elevation fixture");
        const auto prepare = [&](const chart::ReliefFrame& frame) {
            return chart::prepareReliefMesh(tile, frame, std::span(&source, 1), 40, {}, {}, {}, masks);
        };
        const auto original = prepare(chartFrame());
        source.coverage = positive ? chart::ReliefRasterCoverage::positive : chart::ReliefRasterCoverage::nonPositive;
        const auto before = coverageWarps();
        const auto candidate = prepare(chartFrame());
        if (coverageWarps() != before + 1 || original.indices != candidate.indices || original.provenance != candidate.provenance ||
            candidate.provenance.front().omitted == 0 || surfaceAt(candidate, {-100, 0}).has_value() != positive ||
            !surfaceAt(candidate, {100, 0}).has_value()) {
            throw std::runtime_error("Unavailable DEM coverage changed the extent, sign, or omitted sample count");
        }

        // Only part of the incoming source can be transformed to the chart.
        // Even one usable node requires full height sampling.
        const auto model = constantModel(source.datum, chartDatum(), 1.5,
                                         {-0.0015, -0.001, -0.0003, 0.001});
        const auto partial = prepare(chartFrame(&model));
        source.coverage = chart::ReliefRasterCoverage::unchecked;
        const auto reference = prepare(chartFrame(&model));
        const auto equalHeight = [](float a, float b) { return a == b || (std::isnan(a) && std::isnan(b)); };
        if (coverageWarps() != before + 1 || !std::ranges::equal(partial.physical, reference.physical, equalHeight) ||
            partial.indices != reference.indices ||
            partial.provenance.front().used == 0 || partial.provenance.front().omitted == 0) {
            throw std::runtime_error("A partially transformable DEM lost its measured heights");
        }
        if (!positive) {
            source.nativePreview = chart::ReliefNativePreview::combined;
            const auto preview = prepare(chartFrame());
            if (surfaceAt(preview, {-100, 0}) || !surfaceAt(preview, {100, 0})) {
                throw std::runtime_error("An incompatible native preview replaced the chart fill in charted water");
            }
            source.nativePreview = chart::ReliefNativePreview::none;
        }

        // A changed file may now have holes despite the old dense certificate.
        const auto replacement = cache / "replacement.tif";
        writeElevationFixture(replacement, sourceBounds, [positive](double x, double) {
            return x < -120 ? noElevation : positive ? 8.0F : -8.0F;
        });
        std::filesystem::rename(replacement, path);
        // The old build must fail. A fresh probe can use the replacement's real mask.
        source.coverage = positive ? chart::ReliefRasterCoverage::positive : chart::ReliefRasterCoverage::nonPositive;
        bool rejected = false;
        try {
            static_cast<void>(prepare(chartFrame()));
        } catch (const harbor::ElevationRasterChanged&) {
            rejected = true;
        }
        source.coverage = chart::ReliefRasterCoverage::unchecked;
        source.identity = chart::relief_detail::rawTiffIdentity(path);
        const auto replaced = prepare(chartFrame());
        if (!rejected || coverageWarps() != before + 1 ||
            replaced.provenance.front().omitted >= original.provenance.front().omitted) {
            throw std::runtime_error("A stale dense certificate filled a changed DEM's missing data");
        }
    }
}

void testNearNoDataCoverage(const std::filesystem::path& cache) {
    const chart::ReliefTile tile{fixtureZoom, 309, 378};
    const auto bounds = chart::reliefTileBounds(tile);
    const auto path = reliefPath(cache, tile);
    std::filesystem::create_directories(path.parent_path());
    constexpr float noData = -9999.0F;
    const float nearNoData = std::nextafter(noData, 0.0F);
    writeElevationFixture(path, bounds, [&](double x, double) {
        return x < bounds.center().x ? nearNoData : -250.0F;
    });
    {
        const std::unique_ptr<GDALDataset, decltype(&GDALClose)> raster(
            static_cast<GDALDataset*>(GDALOpen(path.c_str(), GA_Update)), &GDALClose);
        if (!raster || raster->GetRasterBand(1)->SetNoDataValue(noData) != CE_None ||
            raster->SetMetadataItem("summary", "ETOPO 2022 test fixture") != CE_None ||
            raster->SetMetadataItem("description", "Topography; EGM2008 height") != CE_None) {
            throw std::runtime_error("Could not set Float32 NoData and datum on the fixture");
        }
    }
    chart::WorkerPool pool(1);
    const auto prepared = chart::prepareCachedRelief(pool, cache, {}, {}, {});
    std::ifstream input(cache / "relief-mesh-v7" / "raw-grid-v3-etopo-10-309-378.tif.memo");
    const std::string memo(std::istreambuf_iterator<char>(input), {});
    if (prepared.ready != 1 || !memo.ends_with("\nEGM2008")) {
        throw std::runtime_error("A GeoTIFF with near-NoData pixels was certified as dense");
    }
}

void testMesh(const std::filesystem::path& cache) {
    const chart::ReliefTile westTile{fixtureZoom, 309, 378};
    const chart::ReliefTile eastTile{fixtureZoom, 310, 378};
    writeReliefTile(cache, westTile);
    writeReliefTile(cache, eastTile);
    const std::array westRasters{raster(reliefPath(cache, westTile))};
    const std::array eastRasters{raster(reliefPath(cache, eastTile))};
    constexpr int intervals = 64;
    const auto westBounds = chart::reliefTileBounds(westTile);
    const auto eastBounds = chart::reliefTileBounds(eastTile);
    const auto west = chart::prepareReliefMesh(westBounds, chartFrame(), westRasters, intervals);
    const auto east = chart::prepareReliefMesh(eastBounds, chartFrame(), eastRasters, intervals);
    constexpr std::size_t side = intervals + 1;
    if (west.vertices.size() != side * side || east.vertices.size() != side * side ||
        west.indices.size() != intervals * intervals * 6 || west.indices.size() != east.indices.size()) {
        throw std::runtime_error("Relief did not produce a complete georeferenced tile mesh");
    }
    if (west.minimumElevation > -100 || west.maximumElevation < 100) {
        throw std::runtime_error("The mesh lost signed sea-floor depths or land elevations");
    }

    const auto raised = cache / "raised-land.tif";
    writeReliefTile(cache, westTile, false, 400, raised);
    const std::array sources{westRasters[0], raster(raised, chart::ReliefRasterKind::regional, true)};
    const auto refined = chart::prepareReliefMesh(westBounds, chartFrame(), sources, intervals);
    if (refined.vertices.size() != west.vertices.size() ||
        std::abs(refined.minimumElevation - west.minimumElevation) > 1e-3F ||
        std::abs(refined.maximumElevation - west.maximumElevation - 400.0F) > 1e-3F) {
        throw std::runtime_error("Land-only data did not refine only the land elevations");
    }

    for (std::size_t row = 0; row < side; ++row) {
        const auto& a = west.vertices[row * side + intervals];
        const auto& b = east.vertices[row * side];
        if (std::abs(a.elevation - b.elevation) > 1e-3F ||
            std::abs(a.nx - b.nx) > 1e-4F || std::abs(a.ny - b.ny) > 1e-4F ||
            std::abs(a.nz - b.nz) > 1e-4F) {
            throw std::runtime_error("Adjacent relief tiles disagree at a shared edge");
        }
        if (a.nz <= 0 || std::abs(std::hypot(a.nx, a.ny, a.nz) - 1.0F) > 1e-5F) {
            throw std::runtime_error("Relief normals must point up and have unit length");
        }
    }
}

void testOpenOceanMesh(const std::filesystem::path& cache) {
    constexpr int intervals = 40;
    constexpr double step = 1024;
    constexpr double half = intervals * step * 0.5;
    constexpr chart::Bounds tile{-half, -half, half, half};
    const auto path = cache / "open-ocean.tif";
    const auto datum = chart::VerticalDatum::egm2008();
    const chart::ReliefFrame frame{datum};
    const std::array sources{raster(path, chart::ReliefRasterKind::regional, false, datum)};
    // A smooth inclined plain with modest ripples and a single-sample shoal.
    writeElevationFixture(path, tile, [](double x, double y) {
        const auto col = x / step, row = y / step;
        const auto shoal = col == 7 && row == -9 ? 350.0 : 0.0;
        return static_cast<float>(-4010.0 + col * 0.25 + row * 0.125 +
                                  std::sin(col + row * 0.4) * 0.06 + shoal);
    });
    const auto dense = chart::prepareReliefMesh(tile, frame, sources, intervals, {}, {}, {}, {}, {}, false);
    const auto sparse = chart::prepareReliefMesh(tile, frame, sources, intervals);
    chart::writeReliefMesh(cache / "offshore.mesh", sparse);
    const auto reopened = chart::readReliefMesh(cache / "offshore.mesh");
    if (dense.offshoreGrid.width || !reopened || reopened->offshoreGrid.width != intervals + 3 ||
        reopened->offshoreGrid.elevations != sparse.offshoreGrid.elevations) {
        throw std::runtime_error("Cached offshore mesh did not preserve its original elevation grid and halo");
    }
    if (sparse.indices.size() >= dense.indices.size() / 2 || sparse.vertices.size() >= dense.vertices.size() / 2 ||
        sparse.frame != dense.frame || sparse.minimumElevation != dense.minimumElevation ||
        sparse.maximumElevation != dense.maximumElevation || sparse.provenance.empty() ||
        sparse.provenance.front().used != dense.provenance.front().used) {
        throw std::runtime_error("Smooth offshore terrain did not reduce geometry while retaining the source datum and samples");
    }
    // Both surfaces are piecewise planar. Their largest difference is at an
    // original vertex, a new vertex, or a crossing between the two triangulations.
    constexpr double tolerance = 0.2505;
    for (const auto& vertex : dense.vertices) {
        const chart::Point point{vertex.x, vertex.y};
        if (reopened->offshoreGrid.elevationAt(point, tile) != vertex.elevation) {
            throw std::runtime_error("Cached offshore picking lost an original elevation");
        }
        if (point.x < half && point.y > -half && std::fmod(point.x, step * 5) == 0 &&
            std::fmod(point.y, step * 5) == 0) {
            for (const auto fractional : {chart::Point{0.2, 0.3}, chart::Point{0.75, 0.55}}) {
                const chart::Point interior{point.x + step * fractional.x, point.y - step * fractional.y};
                const auto reference = surfaceAt(dense, interior);
                if (!reference || std::abs(reopened->offshoreGrid.elevationAt(interior, tile) - *reference) > 0.0005) {
                    throw std::runtime_error("Cached offshore picking crossed the original triangle diagonal");
                }
            }
        }
        const auto sparseHeight = surfaceAt(sparse, point);
        if (!sparseHeight || std::abs(*sparseHeight - vertex.elevation) > tolerance) {
            throw std::runtime_error("Offshore triangulation lost coverage or a measured seabed height");
        }
        if (std::abs(point.x) != half && std::abs(point.y) != half) continue;
        const auto index = vertexAt(sparse, point);
        if (!index) throw std::runtime_error("Offshore triangulation skipped a tile-edge sample");
        const auto& edge = sparse.vertices[*index];
        if (edge.elevation != vertex.elevation || edge.nx != vertex.nx ||
            edge.ny != vertex.ny || edge.nz != vertex.nz) {
            throw std::runtime_error("Offshore triangulation changed tile-edge height or lighting");
        }
    }
    std::map<std::pair<std::uint32_t, std::uint32_t>, unsigned> edgeUses;
    for (std::size_t face = 0; face < sparse.indices.size(); face += 3) {
        for (std::size_t i = 0; i < 3; ++i) {
            const auto first = sparse.indices[face + i];
            const auto last = sparse.indices[face + (i + 1) % 3];
            ++edgeUses[std::minmax(first, last)];
            const auto& a = sparse.vertices.at(first);
            const auto& b = sparse.vertices.at(last);
            if (a.elevation != sparse.physical.at(first)) throw std::runtime_error("Offshore physical elevation changed");
            if (first > last) continue; // Shared edges need only one check.
            // Dense grid edges lie on integer x, y, and x-y in grid-step units.
            for (const double delta : {double(b.x - a.x), double(b.y - a.y), double((b.x - b.y) - (a.x - a.y))}) {
                const int steps = std::lround(std::abs(delta) / step);
                for (int k = 1; k < steps; ++k) {
                    const auto t = static_cast<double>(k) / steps;
                    const chart::Point point{std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t)};
                    const auto reference = surfaceAt(dense, point);
                    if (!reference || std::abs(std::lerp(a.elevation, b.elevation, t) - *reference) > tolerance) {
                        throw std::runtime_error("Offshore triangle crossed the error bound between regular samples");
                    }
                }
            }
        }
    }
    std::size_t perimeter = 0;
    for (const auto& [edge, uses] : edgeUses) {
        const auto& a = sparse.vertices[edge.first];
        const auto& b = sparse.vertices[edge.second];
        const bool exterior = (a.x == b.x && std::abs(a.x) == half) || (a.y == b.y && std::abs(a.y) == half);
        if (uses != (exterior ? 1U : 2U)) throw std::runtime_error("Offshore mesh contains a crack or overlapping faces");
        if (exterior) {
            ++perimeter;
            if (std::abs(a.x - b.x) + std::abs(a.y - b.y) != step) {
                throw std::runtime_error("Offshore tile edge skipped an original grid interval");
            }
        }
    }
    if (perimeter != 4 * intervals) throw std::runtime_error("Offshore mesh perimeter is incomplete");
    // Stitching a boundary knot must affect exactly the same first row of
    // source triangles as before simplification, including its diagonals.
    const auto perimeterFaces = [half](const chart::ReliefMesh& mesh) {
        using Triangle = std::array<std::pair<float, float>, 3>;
        std::vector<Triangle> result;
        for (std::size_t face = 0; face < mesh.indices.size(); face += 3) {
            Triangle points;
            for (std::size_t i = 0; i < 3; ++i) {
                const auto& vertex = mesh.vertices[mesh.indices[face + i]];
                points[i] = {vertex.x, vertex.y};
            }
            const auto onEdge = [half](const auto& p) { return std::abs(p.first) == half || std::abs(p.second) == half; };
            if (std::ranges::none_of(points, onEdge)) continue;
            std::rotate(points.begin(), std::ranges::min_element(points), points.end());
            result.push_back(points);
        }
        std::ranges::sort(result);
        return result;
    };
    if (perimeterFaces(dense) != perimeterFaces(sparse)) {
        throw std::runtime_error("Offshore stitching collar changed its dense faces");
    }
    const std::array observation{chart::ReliefObservationSource{datum, "survey"}};
    const std::array controls{chart::ReliefControl{{120, -150}, -3511.5F, chart::ReliefControlKind::depth}};
    const auto charted = chart::prepareReliefMesh(tile, {datum, nullptr, observation}, sources, intervals, {}, controls);
    if (physicalAt(charted, controls.front().position) != controls.front().elevation ||
        charted.vertices.size() < dense.vertices.size()) {
        throw std::runtime_error("Offshore simplification suppressed an ENC sounding");
    }
    // Even one shallow sample excludes a regional tile from offshore decimation.
    writeElevationFixture(path, tile, [](double x, double y) { return x == 0 && y == 0 ? -50.0F : -4000.0F; });
    const auto shallow = chart::prepareReliefMesh(tile, frame, sources, intervals);
    if (shallow.indices != dense.indices || physicalAt(shallow, {0, 0}) != -50.0F) {
        throw std::runtime_error("Offshore simplification changed a shallow tile");
    }
    // A no-data patch is a hole in the source bathymetry, even on a flat plain.
    writeElevationFixture(path, tile, [](double x, double y) {
        return std::abs(x) <= step * 2 && std::abs(y) <= step * 2 ? noElevation : -4000.0F;
    });
    const auto hole = chart::prepareReliefMesh(tile, frame, sources, intervals);
    const auto denseHole = chart::prepareReliefMesh(tile, frame, sources, intervals, {}, {}, {}, {}, {}, false);
    if (hole.indices != denseHole.indices || surfaceAt(hole, {0, 0}) || !surfaceAt(hole, {6 * step, 0})) {
        throw std::runtime_error("Offshore triangulation bridged an unsampled part of the seabed");
    }
}

void testChartedLandPriority(const std::filesystem::path& cache) {
    constexpr chart::Bounds tile{-200, -200, 200, 200};
    const auto fine = cache / "fine-chart-depth.tif";
    const auto coarse = cache / "coarse-chart-depth.tif";
    const auto regional = cache / "regional-bathymetry.tif";
    const auto dem = cache / "land-priority-dem.tif";
    writeElevationFixture(fine, tile, [](double x, double) { return x < 0 || (x > 60 && x < 95) ? -8.0F : noElevation; });
    writeElevationFixture(coarse, tile, [](double x, double) { return x < 180 ? -18.0F : noElevation; });
    writeElevationFixture(regional, tile, [](double, double) { return -28.0F; });
    writeElevationFixture(dem, tile, [](double x, double) { return x < 0 ? 9.0F : 0.0F; });
    const auto box = [](double west, double east) {
        return encodePolygon(polygon(std::array{chart::Point{west, -100}, chart::Point{east, -100},
                                                chart::Point{east, 80}, chart::Point{west, 80}}));
    };
    const auto fineLand = box(-110, -30);
    const auto fineWater = box(15, 100);
    const auto coarseLand = box(70, 160);
    const std::array masks{chart::ReliefSurfaceMask{fineLand, fineWater},
                           chart::ReliefSurfaceMask{coarseLand, {}}};
    const std::array sources{
        raster(fine, chart::ReliefRasterKind::encDepth),
        raster(coarse, chart::ReliefRasterKind::encDepth),
        raster(dem, chart::ReliefRasterKind::landDem, true),
        raster(regional)
    };
    const auto mesh = chart::prepareReliefMesh(tile, chartFrame(), sources, 40, {}, {}, {}, masks);
    using Material = chart::ReliefMaterial;
    expectSurface(mesh, {-70, -50}, Material::land, 8.99F, 9.01F);
    expectSurface(mesh, {-150, -50}, {}, -8.01F, -7.99F);
    expectSurface(mesh, {80, -50}, Material::water, -8.01F, -7.99F);
    expectSurface(mesh, {120, -50}, Material::land, -0.01F, 0.01F);
    expectSurface(mesh, {150, 110}, {}, -18.01F, -17.99F);
    expectSurface(mesh, {200, 110}, {}, -28.01F, -27.99F);
}

// Finer charts claim their land and water first. A later chart keeps only
// what no earlier chart claimed, and a chart's own land wins over its water.
void testChartPrecedence() {
    constexpr chart::Bounds tile{-200, -200, 200, 200};
    const auto box = [](double west, double south, double east, double north) {
        return encodePolygon(polygon(std::array{chart::Point{west, south}, chart::Point{east, south},
                                                chart::Point{east, north}, chart::Point{west, north}}));
    };
    // Two fine charts apart, a coarse chart under both, and a last chart.
    const auto westLand = box(-150, -50, -100, 50);
    const auto eastWater = box(50, -50, 150, 80);
    const auto hiddenLand = box(55, -45, 145, 75);
    const auto hiddenWater = box(-145, -45, -105, 45);
    const auto coarseLand = box(-170, -60, -140, 60);
    const auto coarseWater = box(-190, -190, 190, 190);
    const auto lastLand = box(80, 40, 240, 240);
    const std::array masks{chart::ReliefSurfaceMask{westLand, {}}, chart::ReliefSurfaceMask{{}, eastWater},
                           chart::ReliefSurfaceMask{hiddenLand, hiddenWater},
                           chart::ReliefSurfaceMask{coarseLand, coarseWater},
                           chart::ReliefSurfaceMask{lastLand, {}}};
    const chart::ReliefCoast coast(tile, masks, {});
    using Material = chart::ReliefMaterial;
    const std::array<std::pair<chart::Point, Material>, 9> expected{{
        {{-125, 0}, Material::land}, {{-145, 0}, Material::land}, {{-160, 0}, Material::land},
        {{-160, 100}, Material::water}, {{0, 0}, Material::water}, {{100, 60}, Material::water},
        {{100, 120}, Material::water}, {{195, 195}, Material::land}, {{195, -195}, Material::inferred}}};
    for (const auto& [point, material] : expected) {
        if (coast.materialAt(point) != material) {
            throw std::runtime_error("A coarser or later ENC chart overrode an earlier claim");
        }
    }
    if (std::abs(coast.shorelineDistance({-90, 0}, 50) - 10) > 1e-9 ||
        std::abs(coast.shorelineDistance({-180, 0}, 50) - 10) > 1e-9 || coast.shorelineDistance({0, 0}, 50) != 50) {
        throw std::runtime_error("The shoreline between charts is not where their land meets water");
    }
}

void testCoastalClaimHole() {
    constexpr chart::Bounds tile{-200, -200, 200, 200};
    const auto box = [](double west, double south, double east, double north) {
        return polygon(std::array{chart::Point{west, south}, chart::Point{east, south},
                                  chart::Point{east, north}, chart::Point{west, north}});
    };
    auto mainland = box(-120, -120, 120, 120);
    auto hole = box(-8, -12, 8, 12);
    if (mainland.addRing(hole.getExteriorRing()) != OGRERR_NONE || !mainland.IsValid()) {
        throw std::runtime_error("Cannot construct a coastal claim with a coverage hole");
    }
    const auto land = encodePolygon(mainland);
    // The finer claim's bounds contain both squares, but only one square
    // overlaps its polygon. The narrow uncovered patch must stay water.
    const auto inHole = encodePolygon(box(-5, -10, 5, 10));
    const auto underLand = encodePolygon(box(10, -10, 20, 10));
    const auto sea = encodePolygon(box(-180, -180, 180, 180));
    const std::array masks{chart::ReliefSurfaceMask{land, {}}, chart::ReliefSurfaceMask{{}, inHole},
                           chart::ReliefSurfaceMask{{}, underLand}, chart::ReliefSurfaceMask{{}, sea}};
    using Material = chart::ReliefMaterial;
    const chart::ReliefCoast partial(tile, std::span(masks).first<3>(), {});
    if (partial.materialAt({0, 0}) != Material::water ||
        partial.materialAt({15, 0}) != Material::land ||
        partial.materialAt({6, 11}) != Material::inferred) {
        throw std::runtime_error("ENC coastal claim pruning changed the priority inside an incomplete coverage hole");
    }
    const chart::ReliefCoast coast(tile, masks, {});
    if (coast.materialAt({6, 11}) != Material::water ||
        coast.materialAt({160, 40}) != Material::water ||
        std::abs(coast.shorelineDistance({0, 0}, 20) - 8) > 1e-9) {
        throw std::runtime_error("ENC coastal claim pruning changed a shoreline or hid its coverage hole");
    }
}

void testEncCoverageBlocksCoarserMaterial(const std::filesystem::path& cache) {
    using chart::Point;
    using Material = chart::ReliefMaterial;
    constexpr chart::Bounds tile{-200, -200, 200, 200};
    const auto box = [](double west, double south, double east, double north) {
        return polygon(std::array{Point{west, south}, Point{east, south}, Point{east, north}, Point{west, north}});
    };
    auto coverage = box(-120, -120, 120, 120);
    const auto noData = box(-8, -12, 8, 12);
    if (coverage.addRing(noData.getExteriorRing()) != OGRERR_NONE || !coverage.IsValid()) {
        throw std::runtime_error("Cannot prepare fine ENC coverage with a no-data area");
    }
    const auto exactCoverage = encodePolygon(coverage);
    // This island fits within one grid square and contains no terrain knot.
    const auto island = encodePolygon(box(-33, 22, -28, 27));
    const auto dryingWater = encodePolygon(box(30, -80, 70, -20));
    const auto coarseLand = encodePolygon(box(-180, -180, 180, 180));
    const std::array masks{
        chart::ReliefSurfaceMask{{}, {}, exactCoverage, 0},
        chart::ReliefSurfaceMask{island, dryingWater, {}, 0},
        chart::ReliefSurfaceMask{coarseLand, {}, {}, 1}
    };
    const chart::ReliefCoast coast(tile, masks, {});
    if (coast.materialAt({100, 100}) != Material::inferred ||
        coast.materialAt({0, 0}) != Material::land ||
        coast.materialAt({150, 0}) != Material::land ||
        coast.materialAt({-30, 24}) != Material::land ||
        coast.materialAt({43, -43}) != Material::water ||
        !coast.cutCells(8)[3 * 8 + 3]) {
        throw std::runtime_error("Fine coverage, a no-data hole, an island, or charted water lost its precedence");
    }

    const auto sea = cache / "enc-coverage-regional.tif";
    writeElevationFixture(sea, tile, [](double, double) { return -20.0F; });
    const std::array rasters{raster(sea)};
    const std::array observations{
        chart::ReliefControl{{43, -43}, 0.5F, chart::ReliefControlKind::depth},
        chart::ReliefControl{{50, -60}, -2.0F, chart::ReliefControlKind::depthLimit}
    };
    const auto mesh = chart::prepareReliefMesh(tile, chartFrame(), rasters, 16, {}, observations, {}, masks);
    const auto leastDepth = physicalAt(mesh, observations[1].position);
    if (physicalAt(mesh, observations[0].position) != observations[0].elevation ||
        !std::isfinite(leastDepth) || leastDepth < observations[1].elevation) {
        throw std::runtime_error("Exact coverage precedence changed a drying height or least depth");
    }
}

void testEncCoverageUnion() {
    const auto square = [](double west, double south, double east, double north, bool reverse = false) {
        constexpr unsigned intervals = 4096;
        const std::array points{chart::Point{west, south}, chart::Point{east, south},
                                chart::Point{east, north}, chart::Point{west, north}};
        OGRLinearRing ring;
        for (std::size_t edge = 0; edge < points.size(); ++edge) {
            const auto a = points[edge];
            const auto b = points[(edge + 1) % points.size()];
            for (unsigned n = 0; n < intervals; ++n) {
                const auto t = static_cast<double>(n) / intervals;
                ring.addPoint(std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t));
            }
        }
        ring.closeRings();
        if (reverse) ring.reversePoints();
        return ring;
    };
    OGRPolygon west, east;
    auto westernShell = square(-4.0, 0.0, -0.0, 4.0);
    auto easternShell = square(+0.0, 0.0, 4.0, 4.0, true);
    auto hole = square(-3.0, 1.0, -2.0, 2.0);
    west.addRing(&westernShell);
    west.addRing(&hole);
    east.addRing(&easternShell);
    OGRMultiPolygon footprints;
    footprints.addGeometry(&west);
    footprints.addGeometry(&east);
    const auto merged = chart::tryUnionEncReliefCoverage(footprints, {}, nullptr);
    const auto reference = std::unique_ptr<OGRGeometry>(footprints.UnionCascaded());
    if (!merged || !reference || !merged->IsValid()) {
        throw std::runtime_error("A verified edge-matched ENC coverage did not use the faster union");
    }
    const auto difference = std::unique_ptr<OGRGeometry>(merged->SymDifference(reference.get()));
    if (!difference || !difference->IsEmpty()) {
        throw std::runtime_error("The faster ENC coverage union changed the charted footprint");
    }

    OGRMultiPolygon overlap, nested, duplicate;
    OGRPolygon crossing, inside;
    auto crossingShell = square(-1.0, 0.0, 3.0, 4.0);
    auto insideShell = square(1.0, 1.0, 2.0, 2.0);
    crossing.addRing(&crossingShell);
    inside.addRing(&insideShell);
    overlap.addGeometry(&west);
    overlap.addGeometry(&crossing);
    nested.addGeometry(&east);
    nested.addGeometry(&inside);
    duplicate.addGeometry(&east);
    duplicate.addGeometry(&east);
    if (chart::tryUnionEncReliefCoverage(overlap, {}, nullptr) ||
        chart::tryUnionEncReliefCoverage(nested, {}, nullptr) ||
        chart::tryUnionEncReliefCoverage(duplicate, {}, nullptr)) {
        throw std::runtime_error("An unproven ENC coverage bypassed general polygon overlay");
    }
    std::stop_source stopped;
    stopped.request_stop();
    if (chart::tryUnionEncReliefCoverage(footprints, stopped.get_token(), nullptr)) {
        throw std::runtime_error("A canceled ENC coverage still used the faster union");
    }
    chart::ResourceManager resources({.cpuBytes = 1024, .temporaryBytes = 1024});
    if (chart::tryUnionEncReliefCoverage(footprints, {}, &resources) ||
        resources.snapshot().temporaryBytes != 0) {
        throw std::runtime_error("The faster ENC coverage union exceeded its scratch budget");
    }
}

void testDenseCoastalClipping() {
    constexpr chart::Bounds tile{-200, -200, 200, 200};
    constexpr int intervals = 16;
    constexpr double step = (tile.east - tile.west) / intervals;
    using chart::Point;
    std::vector<Point> coast{{-250, -13}};
    for (int i = 0; i <= 5000; ++i) {
        const double x = std::lerp(-140.0, 160.0, i / 5000.0);
        coast.push_back({x, 0.07 * x + std::sin(13 * x) + 0.07 * std::sin(102 * x)});
    }
    coast.push_back({250, 24});
    auto dryOutline = coast;
    dryOutline.insert(dryOutline.end(), {{250, 250}, {-250, 250}});
    coast.insert(coast.end(), {{250, -250}, {-250, -250}});
    const auto dry = polygon(dryOutline), wet = polygon(coast);
    const auto inlet = polygon(std::array{Point{-0.0125, 4.25}, Point{4.2, 4.25},
                                          Point{4.2, 4.4}, Point{-0.0125, 4.4}});
    const OGRGeometryUniquePtr dryWithInlet(dry.Difference(&inlet));
    OGRMultiPolygon water;
    if (!dryWithInlet || water.addGeometry(&wet) != OGRERR_NONE || water.addGeometry(&inlet) != OGRERR_NONE) {
        throw std::runtime_error("Cannot construct the dense shoreline fixture");
    }
    const auto landWkb = encodePolygon(*dryWithInlet), waterWkb = encodePolygon(water);
    const std::array masks{chart::ReliefSurfaceMask{landWkb, waterWkb}};
    const chart::ReliefCoast localized(tile, masks, {}), coarse(tile, masks, {});
    const auto cuts = localized.cutCells(intervals);
    for (int row = 0; row < intervals; ++row) {
        for (int column = 0; column < intervals; ++column) {
            if (!cuts[row * intervals + column]) continue;
            const double x = tile.west + column * step, y = tile.north - row * step;
            const Point nw{x, y}, ne{x + step, y}, sw{x, y - step}, se{x + step, y - step};
            const auto geometry = [&](const std::vector<chart::CoastalFace>& faces) {
                std::array<double, 3> areas{};
                std::vector<std::tuple<long long, long long, chart::ReliefMaterial>> edges;
                for (const auto& [points, material] : faces) {
                    const auto [a, b, c] = points;
                    const auto area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
                    areas[static_cast<std::size_t>(material)] += area * 0.5;
                    for (const auto p : points) {
                        if (std::abs(p.x - x) < 1e-9 || std::abs(p.x - ne.x) < 1e-9 ||
                            std::abs(p.y - y) < 1e-9 || std::abs(p.y - sw.y) < 1e-9) {
                            edges.emplace_back(std::llround(p.x * 1e8), std::llround(p.y * 1e8), material);
                        }
                    }
                }
                std::ranges::sort(edges);
                const auto duplicates = std::ranges::unique(edges);
                edges.erase(duplicates.begin(), duplicates.end());
                return std::pair{areas, edges};
            };
            for (const auto points : {std::array{nw, sw, ne}, std::array{ne, sw, se}}) {
                const auto exact = coarse.split(points, column, row, intervals);
                const auto clipped = localized.split(points, column, row, intervals);
                if (!exact || !clipped) throw std::runtime_error("Dense coastal clipping discarded charted coverage");
                const auto [exactAreas, exactEdges] = geometry(*exact);
                const auto [clippedAreas, clippedEdges] = geometry(*clipped);
                if (exactEdges != clippedEdges || !std::ranges::equal(exactAreas, clippedAreas,
                        [](double a, double b) { return std::abs(a - b) <= 1e-8; })) {
                    throw std::runtime_error("Dense coastal clipping moved a grid edge or changed a material's area");
                }
            }
        }
    }
}

// The shoreline index lists a long diagonal edge only in the cells it
// crosses and still finds it from anywhere; land and water that never meet
// have no shoreline; an edge far shorter than a query's reach is still exact.
void testShorelineIndex() {
    constexpr chart::Bounds tile{-200, -200, 200, 200};
    const auto box = [](double west, double south, double east, double north) {
        return polygon(std::array{chart::Point{west, south}, chart::Point{east, south},
                                  chart::Point{east, north}, chart::Point{west, north}});
    };
    const auto check = [&](const chart::ReliefCoast& coast, const OGRGeometry& shoreline, const char* what) {
        for (double y = -197.3; y < 200; y += 15.1) {
            for (double x = -198.1; x < 200; x += 13.3) {
                for (const double limit : {10.0, 60.0, 400.0}) {
                    const OGRPoint query(x, y);
                    const double expected = std::min(limit, shoreline.Distance(&query));
                    if (std::abs(coast.shorelineDistance({x, y}, limit) - expected) > 1e-9) {
                        throw std::runtime_error(std::string("The indexed shoreline distance differs from GEOS: ") +
                                                 what);
                    }
                }
            }
        }
    };
    {
        // One edge across the whole tile among many short island edges.
        const auto below = polygon(std::array{chart::Point{-250, -250}, chart::Point{250, -250},
                                              chart::Point{250, 250}});
        const auto above = polygon(std::array{chart::Point{-250, -250}, chart::Point{250, 250},
                                              chart::Point{-250, 250}});
        OGRMultiPolygon islands;
        for (int i = 0; i < 8; ++i) {
            for (int j = 0; j < 8; ++j) {
                const double x = -240 + i * 9.0, y = 60 + j * 9.0;
                const auto square = box(x, y, x + 4, y + 4);
                if (y - 6 > x + 6) islands.addGeometry(&square);
            }
        }
        const OGRGeometryUniquePtr sea(above.Difference(&islands));
        OGRMultiPolygon dry, wet;
        dry.addGeometry(&below);
        for (const auto* island : islands) dry.addGeometry(island);
        if (!sea || wet.addGeometry(sea.get()) != OGRERR_NONE) {
            throw std::runtime_error("Cannot construct the diagonal shoreline fixture");
        }
        const auto landWkb = encodePolygon(dry), waterWkb = encodePolygon(wet);
        const std::array masks{chart::ReliefSurfaceMask{landWkb, waterWkb}};
        const chart::ReliefCoast coast(tile, masks, {});
        const OGRGeometryUniquePtr dryEdge(dry.Boundary()), wetEdge(wet.Boundary());
        const OGRGeometryUniquePtr shoreline(dryEdge && wetEdge ? dryEdge->Intersection(wetEdge.get()) : nullptr);
        if (!shoreline) throw std::runtime_error("Cannot build the diagonal reference shoreline");
        check(coast, *shoreline, "a long diagonal edge");
    }
    {
        // Disjoint land and water share no boundary at all.
        const auto landWkb = encodePolygon(box(-150, -50, -100, 50));
        const auto waterWkb = encodePolygon(box(50, -50, 150, 50));
        const std::array masks{chart::ReliefSurfaceMask{landWkb, waterWkb}};
        const chart::ReliefCoast coast(tile, masks, {});
        if (coast.materialAt({-125, 0}) != chart::ReliefMaterial::land ||
            coast.materialAt({100, 0}) != chart::ReliefMaterial::water || coast.shorelineDistance({0, 0}, 50) != 50) {
            throw std::runtime_error("Land and water that do not meet were given a shoreline");
        }
    }
    {
        // A shoreline 1e-7 m long, queried from tens of metres away.
        const auto landWkb = encodePolygon(box(-150, -50, 0, 0));
        const auto waterWkb = encodePolygon(box(-1e-7, 0, 150, 50));
        const std::array masks{chart::ReliefSurfaceMask{landWkb, waterWkb}};
        const chart::ReliefCoast coast(tile, masks, {});
        if (std::abs(coast.shorelineDistance({0, 10}, 50) - 10) > 1e-6 ||
            std::abs(coast.shorelineDistance({-30, 40}, 100) - 50) > 1e-6) {
            throw std::runtime_error("A very short shoreline was not found from a distance");
        }
    }
}

// With a lift, the DEM and the regional grid are in NAVD88, whose zero lies
// that far above the chart datum. Coast, islands and inlets must not move.
chart::ReliefMesh testCoastalSurface(const std::filesystem::path& cache, double lift = 0) {
    constexpr chart::Bounds tile{-200, -200, 200, 200};
    const auto L = static_cast<float>(lift);
    const auto model = constantModel(chart::VerticalDatum::navd88(), chartDatum(), lift);
    const auto land = lift == 0 ? chartDatum() : chart::VerticalDatum::navd88();
    const auto sea = cache / "coastal-enc-depth.tif";
    const auto regional = cache / "coastal-regional.tif";
    const auto dem = cache / "coastal-land-dem.tif";
    writeElevationFixture(sea, tile, [](double x, double y) {
        return x < 0 && y < -60 ? -8.0F : noElevation;
    });
    writeElevationFixture(regional, tile, [](double, double y) { return y > 80 ? -28.0F : 14.0F; });
    writeElevationFixture(dem, tile, [](double x, double) { return x >= 0 ? 12.0F : noElevation; });
    const std::array sources{
        raster(sea, chart::ReliefRasterKind::encDepth),
        raster(dem, chart::ReliefRasterKind::landDem, true, land),
        raster(regional, chart::ReliefRasterKind::regional, false, land)
    };
    const auto frame = chartFrame(&model);
    constexpr chart::Point west{-250, -85.8}, east{250, 89.2};
    const auto mainland = polygon(std::array{west, east, chart::Point{250, 250}, chart::Point{-250, 250}});
    const auto ocean = polygon(std::array{chart::Point{-250, -250}, chart::Point{250, -250}, east, west});
    const auto island = polygon(std::array{chart::Point{62, -116}, chart::Point{68, -116},
                                          chart::Point{68, -112}, chart::Point{62, -112}});
    const auto inlet = polygon(std::array{chart::Point{-69, 114}, chart::Point{-59, 114},
                                         chart::Point{-59, 123}, chart::Point{-69, 123}});
    const OGRGeometryUniquePtr mainlandWithWater(mainland.Difference(&inlet));
    const OGRGeometryUniquePtr oceanWithLand(ocean.Difference(&island));
    OGRMultiPolygon dry, water;
    if (!mainlandWithWater || !oceanWithLand ||
        dry.addGeometry(mainlandWithWater.get()) != OGRERR_NONE || dry.addGeometry(&island) != OGRERR_NONE ||
        water.addGeometry(oceanWithLand.get()) != OGRERR_NONE || water.addGeometry(&inlet) != OGRERR_NONE) {
        throw std::runtime_error("Cannot construct the coastal fixture with separate land and water");
    }
    const auto landWkb = encodePolygon(dry);
    const auto waterWkb = encodePolygon(water);
    const std::array masks{chart::ReliefSurfaceMask{landWkb, waterWkb}};
    if (lift == 0) {
        // The indexed shoreline distance matches GEOS on the charted
        // land/water boundary, islands and inlet included.
        const chart::ReliefCoast coast(tile, masks, {});
        const OGRGeometryUniquePtr dryEdge(dry.Boundary()), wetEdge(water.Boundary());
        const OGRGeometryUniquePtr shoreline(dryEdge && wetEdge ? dryEdge->Intersection(wetEdge.get()) : nullptr);
        if (!shoreline) throw std::runtime_error("Cannot build the reference shoreline");
        for (double y = -197.3; y < 200; y += 3.7) {
            for (double x = -198.1; x < 200; x += 4.3) {
                for (const double limit : {0.5, 10.0, 60.0}) {
                    const OGRPoint query(x, y);
                    const double expected = std::min(limit, shoreline->Distance(&query));
                    if (std::abs(coast.shorelineDistance({x, y}, limit) - expected) > 1e-9) {
                        throw std::runtime_error("The indexed shoreline distance differs from GEOS");
                    }
                }
            }
        }
    }
    const std::array shorelines{chart::ReliefContourSegment{west, east, 0}};
    const std::array controls{
        chart::ReliefControl{{-47.5, -35.75}, -3.25F, chart::ReliefControlKind::depth},
        chart::ReliefControl{{48.125, -149.625}, 0.75F, chart::ReliefControlKind::depth},
        chart::ReliefControl{{80.75, 134.125}, -20.0F, chart::ReliefControlKind::depth}
    };
    const auto mesh = chart::prepareReliefMesh(tile, frame, sources, 40, {}, controls, shorelines, masks);
    using Material = chart::ReliefMaterial;
    // Check both sides of an off-grid boundary. The regional source thinks
    // this part of the harbor is land. Exact coast samples must meet at zero.
    for (int x = -185; x <= 185; x += 5) {
        const double latitude = west.y + (x - west.x) * (east.y - west.y) / (east.x - west.x);
        expectSurface(mesh, {static_cast<double>(x), latitude}, {}, -0.04F, 0.04F);
        expectSurface(mesh, {static_cast<double>(x), latitude + 0.18}, Material::land, -0.001F, 14 + L);
        expectSurface(mesh, {static_cast<double>(x), latitude - 0.18}, Material::water, -12, 0.001F);
    }
    // No regular mesh point falls inside the small island. Its boundaries
    // still prevent adjoining seabed from drawing over it.
    expectSurface(mesh, {64.8, -114.2}, Material::land, -0.001F, 12.01F + L);
    expectSurface(mesh, {64.8, -116.4}, Material::water, -28, 0.001F);
    expectSurface(mesh, {-63.8, 119.1}, Material::water, -28.01F, 0.001F);
    expectSurface(mesh, {-58.8, 119.1}, Material::land, -0.001F, 0.001F);
    expectSurface(mesh, {-140, -130}, Material::water, -8.01F, -7.99F);
    expectSurface(mesh, controls[0].position, Material::water, -3.26F, -3.24F);
    expectSurface(mesh, controls[1].position, Material::water, 0.74F, 0.76F);
    expectSurface(mesh, controls[2].position, Material::land, -0.001F, 12.01F + L);
    // Inland, the drawn and physical elevations are the DEM in the frame.
    if (std::abs(heightAt(mesh, {100, 150}) - (12 + L)) > 0.01F ||
        std::abs(physicalAt(mesh, {100, 150}) - (12 + L)) > 0.01F) {
        throw std::runtime_error("Inland DEM heights were not expressed in the chart datum");
    }
    // The coastline is drawn at nominal zero, but its physical elevations
    // keep the land and seabed values: presentation never flattens them.
    std::size_t coast = 0, raised = 0;
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        const double x = mesh.origin.x + mesh.vertices[i].x, y = mesh.origin.y + mesh.vertices[i].y;
        const double line = west.y + (x - west.x) * (east.y - west.y) / (east.x - west.x);
        if (std::abs(y - line) > 1e-3) continue;
        ++coast;
        if (std::abs(mesh.vertices[i].elevation) > 1e-4F) {
            throw std::runtime_error("A charted coast vertex left nominal zero");
        }
        raised += mesh.physical.at(i) > 1;
    }
    if (coast < 10 || raised == 0) {
        throw std::runtime_error("The coast's physical elevations were replaced by its presentation");
    }

    const std::array partialMasks{chart::ReliefSurfaceMask{{}, waterWkb}};
    const auto partial = chart::prepareReliefMesh(tile, frame, sources, 40, {}, {}, shorelines, partialMasks);
    for (int x = 20; x <= 185; x += 5) {
        const double y = west.y + (x - west.x) * (east.y - west.y) / (east.x - west.x);
        expectSurface(partial, {static_cast<double>(x), y}, {}, -0.04F, 0.04F);
    }
    return mesh;
}

// A datum transformation changes heights only: the coastline, islands,
// inlets and every vertex keep their positions and triangulation.
void testCoastUnmovedByDatum(const std::filesystem::path& cache) {
    const auto identity = testCoastalSurface(cache);
    const auto lifted = testCoastalSurface(cache, 1.5);
    const auto position = [](const chart::ReliefVertex& v) { return std::pair{v.x, v.y}; };
    if (identity.indices != lifted.indices ||
        !std::ranges::equal(identity.vertices, lifted.vertices, {}, position, position) ||
        !std::ranges::equal(identity.shorelines, lifted.shorelines,
                            [](const chart::ReliefVertex& a, const chart::ReliefVertex& b) {
            return a.x == b.x && a.y == b.y && a.elevation == 0 && b.elevation == 0;
        })) {
        throw std::runtime_error("A vertical datum transformation moved the charted coast");
    }
}

void testEnrichedRelief(const std::filesystem::path& cache) {
    const chart::Bounds tile{-200, -200, 200, 200};
    const auto regional = cache / "regional.tif";
    const auto detailedLand = cache / "land-dem.tif";
    const auto shoreline = cache / "land-shoreline.tif";
    const auto chartDepth = cache / "enc-depth.tif";
    writeElevationFixture(regional, tile, [](double, double y) {
        return y < -45 ? -25.0F : y < 0 ? -5.0F : 20.0F;
    });
    writeElevationFixture(detailedLand, tile, [](double x, double y) { return x < 0 && y > 25 ? 42.0F : 30.0F; });
    writeElevationFixture(shoreline, tile, [](double x, double y) {
        return x > 60 && x < 160 && y > -35 && y < -5 ? 12.0F : noElevation;
    });
    writeElevationFixture(chartDepth, tile, [](double x, double y) {
        return x < 50 && y < -25 ? -7.0F : noElevation;
    });
    // Put the regional raster first to verify that provenance, rather than
    // arrival or argument order, protects finer charted observations.
    // The regional grid's EGM2008 zero lies 1.5 m above the chart datum.
    const auto model = constantModel(chart::VerticalDatum::egm2008(), chartDatum(), 1.5);
    const std::array sources{
        raster(regional, chart::ReliefRasterKind::regional, false, chart::VerticalDatum::egm2008()),
        raster(shoreline, chart::ReliefRasterKind::landDem, true),
        raster(detailedLand, chart::ReliefRasterKind::regional, true),
        raster(chartDepth, chart::ReliefRasterKind::encDepth)
    };
    const std::array controls{
        chart::ReliefControl{{132.25, -108.75}, -12.75F, chart::ReliefControlKind::depth},
        chart::ReliefControl{{-43.75, -98.25}, -3.25F, chart::ReliefControlKind::depth},
        chart::ReliefControl{{-85.25, -110.5}, -1.75F, chart::ReliefControlKind::depthLimit},
        chart::ReliefControl{{-110.25, -140.25}, 1.75F, chart::ReliefControlKind::depth}
    };
    const std::array shorelines{chart::ReliefContourSegment{{-160, 110}, {-60, 110}, 0}};
    const auto mesh = chart::prepareReliefMesh(tile, chartFrame(&model), sources, 40, {}, controls, shorelines);
    if (mesh.indices.empty() || std::abs(heightAt(mesh, {-170, -170}) - (-7.0F)) > 0.05F ||
        std::abs(heightAt(mesh, {-150, 150}) - 42.0F) > 0.05F ||
        std::abs(heightAt(mesh, {160, 160}) - 30.0F) > 0.05F) {
        throw std::runtime_error("Relief fusion did not retain charted depths and the DEM's inland elevations");
    }
    if (std::abs(heightAt(mesh, {180, -170}) - (-23.5F)) > 0.05F) {
        throw std::runtime_error("Regional bathymetry did not fill the uncharted water in the chart datum");
    }
    if (std::abs(heightAt(mesh, {100, -20}) - 12.0F) > 0.05F ||
        std::abs(heightAt(mesh, {-100, -20}) - (-3.5F)) > 0.05F) {
        throw std::runtime_error("Only a known finer land DEM should recover dry footprints from coarse regional water");
    }
    for (const auto& control : controls) {
        if (std::abs(heightAt(mesh, control.position) - control.elevation) > 0.01F) {
            throw std::runtime_error("A relief control was rounded to the grid or overwritten by a coarser source");
        }
    }
    if (mesh.shorelines.size() < 2 || mesh.shorelines.size() % 2 != 0 ||
        std::ranges::any_of(mesh.shorelines, [](const chart::ReliefVertex& point) {
            return std::abs(point.y - 110.0F) > 0.01F || std::abs(point.elevation) > 0.01F;
        })) {
        throw std::runtime_error("The shoreline changed position or left the zero metre water datum");
    }
    const std::array<chart::Point, 3> coastPoints{{{-160, 110}, {-110, 110}, {-60, 110}}};
    for (const auto point : coastPoints) {
        if (std::abs(heightAt(mesh, point)) > 0.01F) {
            throw std::runtime_error("The terrain mesh did not meet water level at the charted shoreline");
        }
    }
}

void testSeabedShape(const std::filesystem::path& cache) {
    constexpr chart::Bounds tile{-200, -200, 200, 200};
    const auto chartDepth = cache / "depth-flat.tif";
    const auto regionalDepth = cache / "depth-depression.tif";
    writeElevationFixture(chartDepth, tile, [](double x, double) { return x < 80 ? -8.0F : noElevation; });
    writeElevationFixture(regionalDepth, tile, [](double x, double y) {
        return std::abs(x) < 5 && std::abs(y) < 5 ? -32.0F : -25.0F;
    });
    const std::array controls{
        chart::ReliefControl{{-20.25, 0}, -11.75F, chart::ReliefControlKind::depth},
        chart::ReliefControl{{20.25, 0}, -6.5F, chart::ReliefControlKind::depth}
    };
    float previousDepth = 0;
    for (const double offset : {0.0, 9.0}) {
        const auto model = constantModel(chart::VerticalDatum::egm2008(), chartDatum(), offset);
        const std::array rasters{
            raster(chartDepth, chart::ReliefRasterKind::encDepth),
            raster(regionalDepth, chart::ReliefRasterKind::regional, false, chart::VerticalDatum::egm2008())
        };
        const auto mesh = chart::prepareReliefMesh(tile, chartFrame(&model), rasters, 40, {}, controls);
        for (const auto& control : controls) {
            if (std::abs(heightAt(mesh, control.position) - control.elevation) > 0.01F) {
                throw std::runtime_error("Regional seabed shape displaced an original chart sounding");
            }
        }
        const auto depth = heightAt(mesh, {0, 0});
        if (depth > -8.2F || depth < -10.0F || (offset != 0 && std::abs(depth - previousDepth) > 0.01F) ||
            std::abs(heightAt(mesh, {150, 0}) - (offset - 25)) > 0.05F) {
            throw std::runtime_error("Regional seabed shape was lost or mixed the chart's depth with a second datum");
        }
        previousDepth = depth;
    }

    const auto chartRidge = cache / "depth-enc-ridge.tif";
    const auto regionalFlat = cache / "depth-regional-flat.tif";
    writeElevationFixture(chartRidge, tile, [](double x, double y) {
        return std::abs(x) < 5 && std::abs(y) < 5 ? -3.0F : -8.0F;
    });
    writeElevationFixture(regionalFlat, tile, [](double, double) { return -25.0F; });
    const std::array ridgeSources{raster(chartRidge, chart::ReliefRasterKind::encDepth), raster(regionalFlat)};
    const auto encOnly = chart::prepareReliefMesh(tile, chartFrame(), std::span(ridgeSources).first(1), 40, {},
                                                  controls);
    const auto fused = chart::prepareReliefMesh(tile, chartFrame(), ridgeSources, 40, {}, controls);
    if (std::abs(heightAt(encOnly, {0, 0}) - (-3.0F)) > 0.05F ||
        heightAt(fused, {0, 0}) > -3.2F || heightAt(fused, {0, 0}) < -4.0F ||
        std::abs(heightAt(fused, {40, 0}) - (-8.0F)) > 0.05F) {
        throw std::runtime_error("Supplemental bathymetry did not soften the unobserved ENC ridge without replacing it");
    }
}

void testObservedTileSeam(const std::filesystem::path& cache) {
    const auto path = cache / "charted-seam.tif";
    writeElevationFixture(path, {-100, -100, 100, 100}, [](double, double) { return -8.0F; });
    const std::array sources{raster(path, chart::ReliefRasterKind::encDepth)};
    constexpr chart::Point seam{0, -33.125};
    const std::array controls{
        chart::ReliefControl{seam, -2.0F, chart::ReliefControlKind::depth},
        chart::ReliefControl{seam, -20.0F, chart::ReliefControlKind::depth},
        chart::ReliefControl{seam, -3.0F, chart::ReliefControlKind::depthLimit}
    };
    for (const auto bounds : {chart::Bounds{-100, -100, 0, 0}, chart::Bounds{0, -100, 100, 0}}) {
        const auto mesh = chart::prepareReliefMesh(bounds, chartFrame(), sources, 20, {}, controls);
        const auto usesObservation = std::ranges::any_of(mesh.indices, [&](std::uint32_t index) {
            const auto& vertex = mesh.vertices.at(index);
            return std::abs(mesh.origin.x + vertex.x - seam.x) < 0.01 &&
                   std::abs(mesh.origin.y + vertex.y - seam.y) < 0.01;
        });
        if (!usesObservation || std::abs(heightAt(mesh, seam) - (-2.0F)) > 0.01F) {
            throw std::runtime_error("Adjacent relief tiles lost the finer chart sounding at their shared edge");
        }
    }
}

void testShorelineWithoutDem() {
    constexpr chart::Bounds bounds{-100, -100, 100, 100};
    const std::array shorelines{chart::ReliefContourSegment{{-130, -25}, {160, -25}, 0}};
    const auto coast = chart::prepareReliefMesh(bounds, chartFrame(), {}, 20, {}, {}, shorelines);
    if (!coast.vertices.empty() || !coast.indices.empty() ||
        coast.shorelines.size() < 2 || coast.shorelines.size() % 2 != 0 ||
        std::abs(coast.shorelines.front().x + 100.0F) > 0.01F ||
        std::abs(coast.shorelines.back().x - 100.0F) > 0.01F ||
        std::ranges::any_of(coast.shorelines, [](const chart::ReliefVertex& point) {
            return std::abs(point.y + 25.0F) > 0.01F || std::abs(point.elevation) > 0.01F;
        })) {
        throw std::runtime_error("An encoded shoreline should remain at sea level where no DEM is available");
    }
}

void testObliqueShoreline(const std::filesystem::path& cache) {
    constexpr chart::Bounds bounds{-200, -200, 200, 200};
    const auto path = cache / "oblique-shoreline.tif";
    writeElevationFixture(path, bounds, [](double, double) { return 40.0F; });
    const std::array sources{raster(path)};
    const std::array coast{chart::ReliefContourSegment{{-160.1, 111.7}, {-60.5, 148.9}, 0}};
    const auto mesh = chart::prepareReliefMesh(bounds, chartFrame(), sources, 40, {}, {}, coast);
    const auto cross = [](chart::Point a, chart::Point b) { return a.x * b.y - a.y * b.x; };
    for (int i = 0; i <= 2000; ++i) {
        const double fraction = i / 2000.0;
        const auto& [start, end, elevation] = coast.front();
        const chart::Point point{std::lerp(start.x, end.x, fraction), std::lerp(start.y, end.y, fraction)};
        bool found = false;
        for (std::size_t face = 0; face < mesh.indices.size(); face += 3) {
            const auto& a = mesh.vertices[mesh.indices[face]];
            const auto& b = mesh.vertices[mesh.indices[face + 1]];
            const auto& c = mesh.vertices[mesh.indices[face + 2]];
            const chart::Point ab{static_cast<double>(b.x) - a.x, static_cast<double>(b.y) - a.y};
            const chart::Point ac{static_cast<double>(c.x) - a.x, static_cast<double>(c.y) - a.y};
            const chart::Point ap{point.x - a.x, point.y - a.y};
            const double area = cross(ab, ac);
            if (area <= 0) continue;
            const double wb = cross(ap, ac) / area;
            const double wc = cross(ab, ap) / area;
            const double wa = 1 - wb - wc;
            if (std::min({wa, wb, wc}) < -0.00001) continue;
            const double height = wa * a.elevation + wb * b.elevation + wc * c.elevation;
            if (std::abs(height - elevation) > 0.01) {
                throw std::runtime_error("The relief surface left zero between oblique shoreline observations");
            }
            found = true;
            break;
        }
        if (!found) throw std::runtime_error("The relief surface has a hole along the charted shoreline");
    }
}

void testTileSelection() {
    const chart::ReliefTile tile{fixtureZoom, 310, 378};
    const auto bounds = chart::reliefTileBounds(tile);
    constexpr auto mpp = tileSize / 512;
    const chart::View view{{bounds.east - tileSize * 0.1, bounds.center().y}, mpp, 0, 80};
    const chart::Point viewport{40, 20};
    const auto visibleOnly = chart::selectReliefTiles(view, viewport, 0);
    if (visibleOnly.visible != std::vector{tile} || !visibleOnly.nearby.empty()) {
        throw std::runtime_error("Relief with zero prefetch radius should select only the visible tile");
    }

    const auto prefetched = chart::selectReliefTiles(view, viewport, 200);
    const auto firstDetail = std::ranges::find(prefetched.nearby, fixtureZoom, &chart::ReliefTile::zoom);
    if (prefetched.visible != visibleOnly.visible || firstDetail == prefetched.nearby.end() ||
        *firstDetail != chart::ReliefTile{fixtureZoom, tile.x + 1, tile.y} ||
        std::ranges::none_of(prefetched.nearby, [](auto entry) { return entry.zoom < fixtureZoom; })) {
        throw std::runtime_error("Relief prefetch should prioritize the closest detail tile and cover the wider radius");
    }

    const chart::View wraps{{chart::worldWidth * 0.5 - 50, bounds.center().y}, mpp, 0, 80};
    const auto crossing = chart::selectReliefTiles(wraps, viewport, 0);
    if (crossing.visible.size() != 2 ||
        std::ranges::find(crossing.visible, 0, &chart::ReliefTile::x) == crossing.visible.end() ||
        std::ranges::find(crossing.visible, 1023, &chart::ReliefTile::x) == crossing.visible.end()) {
        throw std::runtime_error("Relief viewport did not wrap across the antimeridian");
    }

    constexpr chart::View newYork{{-8236257.08, 4944362.05}, 16.61608686, 0, 70};
    constexpr chart::Point desktop{1280, 800};
    const auto initial = chart::selectReliefTiles(newYork, desktop, 0);
    if (initial.visible.empty()) throw std::runtime_error("The New York relief viewport is empty");
    const int zoom = initial.visible.front().zoom;
    constexpr std::array centers{newYork.center, chart::Point{newYork.center.x - 1000, newYork.center.y},
                                 chart::Point{newYork.center.x - 3000, newYork.center.y},
                                 chart::Point{chart::worldWidth * 0.5 - 50, newYork.center.y},
                                 chart::Point{newYork.center.x, chart::worldWidth * 0.5 - 50}};
    for (const auto center : centers) {
        auto panned = newYork;
        panned.center = center;
        const auto selection = chart::selectReliefTiles(panned, desktop, 0);
        if (selection.visible.empty() || selection.visible.size() > 24 ||
            std::ranges::any_of(selection.visible, [zoom](auto entry) { return entry.zoom != zoom; })) {
            throw std::runtime_error("Panning changed the relief zoom or exceeded its tile budget");
        }
    }
}

void testHiddenReliefYields(const std::filesystem::path& cache) {
    const chart::ReliefTile tile{fixtureZoom, 309, 378};
    writeReliefTile(cache, tile);
    const auto bounds = chart::reliefTileBounds(tile);
    const chart::View view{bounds.center(), tileSize / 512, 0, 0};
    const chart::Point viewport{40, 20};
    const std::array sources{chart::EncReliefCell{"US5TEST1", bounds, {cache / "absent.zip", {}}}};
    chart::WorkerPool pool(1);
    std::counting_semaphore<64> updated{0};
    chart::ReliefLoader loader(pool, cache, true, false, 0, [&] { updated.release(); });
    {
        using chart::Activity;
        using chart::Priority;
        std::promise<void> release;
        auto busy = pool.submit(Priority::visibleChart, [gate = release.get_future()] { gate.wait(); });
        const auto queued = [&](Priority priority) {
            return pool.snapshot().queued[static_cast<std::size_t>(priority)];
        };
        loader.requestViewport(view, viewport, Activity::visible, true, sources);
        if (queued(Priority::visibleRelief) != 0) {
            throw std::runtime_error("Hidden relief did not yield queued work to visible charts");
        }
        loader.requestViewport(view, viewport, Activity::idle, true, sources);
        if (queued(Priority::visibleRelief) != 1) {
            throw std::runtime_error("Hidden relief did not queue preparation once charts became idle");
        }
        pool.post(Priority::visibleRelief, [] {});
        auto tilted = view;
        tilted.tilt = 75;
        loader.requestViewport(tilted, viewport, Activity::idle, true, sources);
        if (queued(Priority::visibleRelief) != 1 || queued(Priority::shownRelief) != 1) {
            throw std::runtime_error("Showing regional relief reprioritized unrelated relief work");
        }
        loader.requestViewport(view, viewport, Activity::idle, true, sources);
        if (queued(Priority::visibleRelief) != 2 || queued(Priority::shownRelief) != 0) {
            throw std::runtime_error("Hiding regional relief did not demote its queued work");
        }
        loader.requestViewport(view, viewport, Activity::idle, false, sources);
        if (queued(Priority::visibleRelief) != 1) {
            throw std::runtime_error("Disabling regional relief did not preserve unrelated queued work");
        }
        loader.requestViewport(view, viewport, Activity::idle, true, sources);
        release.set_value();
        busy.get();
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (updated.try_acquire_until(deadline)) {
        if (auto update = loader.take(); update && update->ready && !update->meshes.empty()) {
            return;
        }
    }
    throw std::runtime_error("Hidden relief did not resume after visible charts finished");
}

void testRegionalHeightfieldHandoff(const std::filesystem::path& cache) {
    using chart::Activity;
    using chart::RegionalTerrainState;
    using chart::ReliefProvider;
    constexpr chart::ReliefTile tile{fixtureZoom, 309, 378};
    writeReliefTile(cache, tile);
    const auto bounds = chart::reliefTileBounds(tile);
    constexpr chart::Point viewport{40, 20};
    const chart::View view{bounds.center(), tileSize / 512, 0, 75};
    const auto datum = chart::VerticalDatum::egm2008();
    chart::ReliefProviderSelection providers{};
    providers[static_cast<std::size_t>(ReliefProvider::etopo)] = true;
    std::atomic state{RegionalTerrainState::pending};
    chart::WorkerPool pool(1);
    chart::ReliefLoader loader(pool, cache, true, false, 0, {}, {}, {
        .providers = providers,
        .useTerrainHeightfield = [&](chart::ReliefTile id, std::span<const chart::ReliefRaster> rasters) {
            return id == tile && rasters.size() == 1 && rasters.front().datum == datum && !rasters.front().identity.empty()
                ? state.load() : RegionalTerrainState::unsupported;
        },
    });
    loader.requestViewport(view, viewport, Activity::idle, true);
    loader.wait();
    const auto coverage = loader.takeTerrainInputs();
    const auto pending = loader.take();
    if (!coverage || coverage->size() != 1 || coverage->front().tile != tile || coverage->front().charted ||
        coverage->front().rasters.size() != 1 || coverage->front().rasters.front().provider != ReliefProvider::etopo ||
        !pending || !pending->ready || !pending->meshes.empty() || loader.takeTerrainInputs()) {
        throw std::runtime_error("A pending regional heightfield did not publish verified raster inputs without a mesh");
    }

    state = RegionalTerrainState::unsupported;
    loader.terrainPresentationChanged();
    loader.wait();
    const auto fallback = loader.take();
    if (!fallback || !fallback->ready || fallback->meshes.size() != 1) {
        throw std::runtime_error("An unavailable regional heightfield did not restore legacy fallback");
    }
    state = RegionalTerrainState::pending;
    loader.terrainPresentationChanged();
    const auto retained = loader.take();
    if (!retained || retained->meshes != fallback->meshes) {
        throw std::runtime_error("A pending regional heightfield removed a presented legacy mesh");
    }
    state = RegionalTerrainState::presented;
    loader.terrainPresentationChanged();
    if (const auto update = loader.take(); !update || !update->meshes.empty()) {
        throw std::runtime_error("A presented regional heightfield did not retire its legacy mesh");
    }

    const std::array sources{chart::EncReliefCell{"US5TEST1", bounds, {cache / "absent.zip", {}}}};
    loader.requestViewport(view, viewport, Activity::idle, true, sources);
    const auto charted = loader.takeTerrainInputs();
    loader.wait();
    const auto guarded = loader.take();
    if (!charted || charted->size() != 1 || !charted->front().charted || coverage->front().charted ||
        !guarded || !guarded->ready || guarded->meshes.size() != 1) {
        throw std::runtime_error("An applicable ENC source did not retain its separate relief preparation path");
    }
    const auto eastBounds = chart::reliefTileBounds({tile.zoom, tile.x + 1, tile.y});
    auto eastView = view;
    eastView.center = eastBounds.center();
    const std::array eastSources{chart::EncReliefCell{"US5TEST2", eastBounds, {cache / "absent.zip", {}}}};
    loader.requestViewport(eastView, viewport, Activity::idle, true, eastSources);
    const auto excluded = loader.takeTerrainInputs();
    if (!excluded || excluded->size() != 1 || !excluded->front().charted || !excluded->front().rasters.empty()) {
        throw std::runtime_error("A chart exclusion arrived only after discovering a regional raster");
    }
    loader.requestViewport(eastView, viewport, Activity::idle, false);
    const auto cleared = loader.takeTerrainInputs();
    if (!cleared || !cleared->empty()) throw std::runtime_error("Disabling relief did not clear raster coverage");
}

void testOfflineCoarseReliefFromChildren(const std::filesystem::path& cache) {
    const chart::View view{chart::mercator(-74.0060, 40.7128), 500, 0, 70};
    const chart::View wideView{view.center, view.metersPerPixel * 2, view.rotation, view.tilt};
    constexpr chart::Point viewport{1280, 800};
    const auto selected = chart::selectReliefTiles(view, viewport, 0);
    const chart::Bounds center{view.center.x, view.center.y, view.center.x, view.center.y};
    const auto parent = std::ranges::find_if(selected.visible, [&](auto tile) {
        return chart::reliefTileBounds(tile).contains(center);
    });
    if (parent == selected.visible.end() || parent->zoom != 6) {
        throw std::runtime_error("The tilted New York overview fixture must request a zoom-6 tile");
    }
    const chart::ReliefTile west{7, parent->x * 2, parent->y * 2};
    const chart::ReliefTile east{7, west.x + 1, west.y};
    const chart::ReliefTile grandparent{5, parent->x / 2, parent->y / 2};
    writeReliefTile(cache, west, false, 400);
    writeReliefTile(cache, east, false, 1000);

    const auto load = [&](chart::View camera, chart::ReliefTile expected) {
        chart::WorkerPool pool(2);
        chart::ReliefLoader loader(pool, cache, true, false, 0, {});
        loader.requestViewport(camera, viewport, chart::Activity::idle, true);
        loader.wait();
        const auto update = loader.take();
        if (!update || !update->ready) throw std::runtime_error("The offline overview did not finish loading");
        const auto mesh = std::ranges::find(update->meshes, expected, [](const auto& entry) { return entry.first; });
        if (mesh == update->meshes.end()) throw std::runtime_error("The cached rasters did not supply the tilted overview");
        return mesh->second;
    };
    const auto westCenter = chart::reliefTileBounds(west).center();
    const auto eastCenter = chart::reliefTileBounds(east).center();
    const auto first = load(view, *parent);
    const auto westHeight = surfaceAt(*first, westCenter);
    const auto eastHeight = surfaceAt(*first, eastCenter);
    if (!westHeight || !eastHeight || !(*westHeight < 650 && *eastHeight > 750)) {
        throw std::runtime_error("Both cached child footprints must contribute their own elevations");
    }
    const auto wide = load(wideView, grandparent);
    const auto wideWest = surfaceAt(*wide, westCenter);
    const auto wideEast = surfaceAt(*wide, eastCenter);
    if (!wideWest || !wideEast || !(*wideWest < 650 && *wideEast > 750)) {
        throw std::runtime_error("The wider offline view lost relief beyond the direct child level");
    }

    const auto original = reliefPath(cache, east);
    const auto replacement = original.parent_path() / "replacement.tif";
    writeReliefTile(cache, east, false, 1800, replacement);
    std::filesystem::rename(replacement, original);
    const auto revised = load(view, *parent);
    const auto revisedEast = surfaceAt(*revised, eastCenter);
    if (surfaceAt(*revised, westCenter) != westHeight || !revisedEast || *revisedEast < 1500) {
        throw std::runtime_error("Changing one child must rebuild the overview mesh with that child's new data");
    }
    const auto wideRevised = load(wideView, grandparent);
    const auto wideRevisedEast = surfaceAt(*wideRevised, eastCenter);
    if (surfaceAt(*wideRevised, westCenter) != wideWest || !wideRevisedEast || *wideRevisedEast < 1500) {
        throw std::runtime_error("Changing a finer crop must rebuild the wider offline overview mesh");
    }

    const chart::ReliefTile sibling{6, parent->x ^ 1, parent->y};
    const chart::ReliefTile finer{8, west.x * 2, (west.y + 1) * 2};
    writeReliefTile(cache, sibling, false, 2300);
    writeReliefTile(cache, finer, false, 2800);
    const auto mixed = load(wideView, grandparent);
    const auto siblingHeight = surfaceAt(*mixed, chart::reliefTileBounds(sibling).center());
    const auto finerHeight = surfaceAt(*mixed, chart::reliefTileBounds(finer).center());
    const auto mixedEast = surfaceAt(*mixed, eastCenter);
    if (!siblingHeight || *siblingHeight < 2000 || !mixedEast || *mixedEast < 1500 ||
        !finerHeight || *finerHeight < 2500) {
        throw std::runtime_error("The offline overview must combine zoom-6, zoom-7 and zoom-8 raster coverage");
    }

    const auto survey = cache / "survey";
    const auto gmrt = survey / "relief-v1" / chart::reliefProviderCacheKey(chart::ReliefProvider::gmrt);
    const auto marker = gmrt / std::to_string(parent->zoom) / std::to_string(parent->x) /
                        (std::to_string(parent->y) + ".no-coverage");
    std::filesystem::create_directories(marker.parent_path());
    std::ofstream(marker, std::ios::binary).put('\1');
    const auto child = gmrt / std::to_string(west.zoom) / std::to_string(west.x) / (std::to_string(west.y) + ".tif");
    std::filesystem::create_directories(child.parent_path());
    writeElevationFixture(child, chart::reliefTileBounds(west), [](double, double) { return -700; });
    const auto noise = gmrt / "8" / std::to_string(parent->x * 4 + 2);
    std::filesystem::create_directories(noise);
    for (int i = 1024; i < 5121; ++i) std::ofstream(noise / (std::to_string(i) + ".tif"));
    const chart::ReliefTile deep{9, parent->x * 8 + 5, parent->y * 8 + 5};
    const auto deepPath = gmrt / "9" / std::to_string(deep.x) / (std::to_string(deep.y) + ".tif");
    std::filesystem::create_directories(deepPath.parent_path());
    writeElevationFixture(deepPath, chart::reliefTileBounds(deep), [](double, double) { return -900; });
    chart::WorkerPool pool(2);
    for (const bool offline : {true, false}) {
        const auto model = std::make_shared<const chart::VerticalDatumModel>();
        chart::ReliefLoader loader(pool, survey, offline, false, 0, {}, {.fixed = model},
                                   {.providers = chart::parseReliefProviders("gmrt")});
        loader.requestViewport(view, viewport, chart::Activity::idle, true);
        loader.wait();
        const auto update = loader.take();
        if (!update || !update->ready) throw std::runtime_error("The cached survey overview did not finish");
        const auto mesh = std::ranges::find(update->meshes, *parent, [](const auto& entry) { return entry.first; });
        const auto height = mesh == update->meshes.end() ? std::nullopt : surfaceAt(*mesh->second, westCenter);
        const auto deepHeight = mesh == update->meshes.end() ? std::nullopt :
            surfaceAt(*mesh->second, chart::reliefTileBounds(deep).center());
        if (!height || std::abs(*height + 700) > 0.01) {
            throw std::runtime_error("An empty survey overview must keep a usable finer crop visible");
        }
        if (!deepHeight || std::abs(*deepHeight + 900) > 0.01) {
            throw std::runtime_error("Unrelated cached paths hid a deeper survey crop");
        }
    }

    // Retain the same parent in the prefetch set across the move, so the
    // return view reuses its existing loader state and child fallback.
    constexpr chart::Point nearView{128, 80};
    const auto bounds = chart::reliefTileBounds(*parent);
    auto home = view;
    home.center = bounds.center();
    home.metersPerPixel = (bounds.east - bounds.west) / 512;
    auto away = home;
    away.center.x = bounds.east + (bounds.east - bounds.west) * 0.25;
    constexpr unsigned nearbyNm = 500;
    const auto awaySelection = chart::selectReliefTiles(away, nearView, nearbyNm);
    if (std::ranges::find(awaySelection.visible, *parent) != awaySelection.visible.end() ||
        std::ranges::find(awaySelection.nearby, *parent) == awaySelection.nearby.end()) {
        throw std::runtime_error("The survey reentry fixture must keep the hidden parent in its prefetch set");
    }
    const auto fixed = std::make_shared<const chart::VerticalDatumModel>();
    chart::ReliefLoader loader(pool, survey, true, false, nearbyNm, {}, {.fixed = fixed},
                               {.providers = chart::parseReliefProviders("gmrt")});
    const auto read = [&](chart::View camera) {
        loader.requestViewport(camera, nearView, chart::Activity::idle, true);
        loader.wait();
        return loader.take();
    };
    const auto before = read(home);
    if (!before || std::ranges::none_of(before->meshes, [&](const auto& pair) { return pair.first == *parent; })) {
        throw std::runtime_error("The survey reentry fixture did not stage the parent fallback");
    }
    (void)read(away);
    auto exact = marker;
    exact.replace_extension(".tif");
    writeElevationFixture(exact, bounds, [](double, double) { return -1110; });
    const auto after = read(home);
    if (!after || !after->ready) throw std::runtime_error("The returning survey view did not finish");
    const auto mesh = std::ranges::find(after->meshes, *parent, [](const auto& entry) { return entry.first; });
    const auto replacedHeight = mesh == after->meshes.end() ? std::nullopt : surfaceAt(*mesh->second, westCenter);
    if (!replacedHeight || std::abs(*replacedHeight + 1110) > 0.01) {
        throw std::runtime_error("Returning to a survey tile did not reopen its now-available exact crop");
    }
}

void testGmrtNegativeCacheExpiry(const std::filesystem::path& cache) {
    const chart::ReliefTile tile{fixtureZoom, 309, 378};
    const chart::ReliefTile neighbor{fixtureZoom, tile.x + 1, tile.y};
    const chart::ReliefTile parent{fixtureZoom - 1, tile.x / 2, tile.y / 2};
    const auto bounds = chart::reliefTileBounds(tile);
    const auto gmrt = cache / "relief-v1" / chart::reliefProviderCacheKey(chart::ReliefProvider::gmrt);
    const auto path = [&](chart::ReliefTile id, std::string_view extension) {
        return gmrt / std::to_string(id.zoom) / std::to_string(id.x) / (std::to_string(id.y) + std::string(extension));
    };
    const auto marker = path(tile, ".no-coverage");
    const auto exact = path(tile, ".tif");
    for (const auto& file : {marker, path(neighbor, ".no-coverage"), path(parent, ".tif")}) {
        std::filesystem::create_directories(file.parent_path());
    }
    std::ofstream(marker, std::ios::binary).put('\1');
    std::ofstream(path(neighbor, ".no-coverage"), std::ios::binary).put('\1');
    writeElevationFixture(path(parent, ".tif"), chart::reliefTileBounds(parent), [](double, double) { return -900; });
    const auto response = cache / "exact-response.tif";
    writeElevationFixture(response, bounds, [](double, double) { return -1110; });

    constexpr chart::Point viewport{40, 20};
    constexpr unsigned prefetchNm = 200;
    const chart::View home{bounds.center(), tileSize / 512, 0, 80};
    const chart::View away{chart::reliefTileBounds(neighbor).center(), home.metersPerPixel, 0, home.tilt};
    const auto awaySelection = chart::selectReliefTiles(away, viewport, prefetchNm);
    if (chart::selectReliefTiles(home, viewport, prefetchNm).visible != std::vector{tile} ||
        awaySelection.visible != std::vector{neighbor} ||
        std::ranges::find(awaySelection.nearby, tile) == awaySelection.nearby.end()) {
        throw std::runtime_error("The GMRT expiry fixture must retain the requested tile during the pan");
    }
    std::atomic_size_t requests{};
    const auto transport = [&](std::string_view url, const std::filesystem::path& staged, std::stop_token) {
        ++requests;
        if (url.find("GridServer?layer=topo-mask") == std::string_view::npos || staged.filename() != exact.filename()) {
            throw std::runtime_error("Unexpected terrain request in the GMRT expiry fixture");
        }
        std::filesystem::copy_file(response, staged);
    };
    chart::WorkerPool pool(2);
    const auto fixed = std::make_shared<const chart::VerticalDatumModel>();
    chart::ReliefLoader loader(pool, cache, false, false, prefetchNm, {}, {.fixed = fixed},
                               {.download = transport, .providers = chart::parseReliefProviders("gmrt")});
    const auto read = [&](chart::View view) {
        loader.requestViewport(view, viewport, chart::Activity::background, true);
        loader.wait();
        return loader.take();
    };
    const auto depth = [&](const std::optional<chart::ReliefUpdate>& update) {
        if (!update || !update->ready) return std::optional<float>{};
        const auto mesh = std::ranges::find(update->meshes, tile, [](const auto& entry) { return entry.first; });
        return mesh == update->meshes.end() ? std::optional<float>{} : surfaceAt(*mesh->second, bounds.center());
    };
    if (depth(read(home)) != -900.0F || requests != 0 || std::filesystem::exists(exact)) {
        throw std::runtime_error("A fresh GMRT marker must suppress the request while its parent covers the tile");
    }
    (void)read(away);
    std::filesystem::last_write_time(marker, std::filesystem::file_time_type::clock::now() - std::chrono::days(8));
    if (depth(read(home)) != -1110.0F || requests != 1 || !std::filesystem::exists(exact)) {
        throw std::runtime_error("An expired GMRT marker must permit an exact request on reentry");
    }
}

void testPacificReliefFootprint(const std::filesystem::path& cache) {
    constexpr chart::Bounds fiji{177.376, -17.666, 177.391, -17.652};
    constexpr chart::Bounds catalogueHole{132.8, 3.0, 132.81, 3.01};
    if (!chart::pacificBathymetryMayCover(fiji) || chart::pacificBathymetryMayCover(catalogueHole) ||
        !chart::pacificBathymetryMayCover({179.98, -17, -179.98, -16.98}) ||
        !chart::pacificBathymetryMayCover({179.98, -17, 180.02, -16.98}) ||
        chart::pacificBathymetryMayCover({-75, 10, -70, 15})) {
        throw std::runtime_error("Digital Earth Pacific admission must use published tiles on both sides of the date line");
    }

    const auto output = cache / "pacific-crop.tif";
    std::stop_source cancel;
    cancel.request_stop();
    if (chart::downloadPacificBathymetry(fiji, output, cancel.get_token()) ||
        chart::downloadPacificBathymetry(catalogueHole, output, {}) || std::filesystem::exists(output)) {
        throw std::runtime_error("Uncovered or cancelled Pacific requests must leave the cache untouched");
    }
    try {
        (void)chart::downloadPacificBathymetry({177, -18, 179, -17}, output, {});
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error("A broad Pacific request must be rejected before opening any remote raster");
}

void testCachedAustralianRelief(const std::filesystem::path& cache) {
    const auto provider = chart::ReliefProvider::ausBathyTopo;
    const auto options = chart::parseReliefProviders("ausbathytopo");
    const auto& info = chart::reliefProviderInfo(provider);
    if (info.defaultEnabled || info.landOnly || info.surveyOnly || !options[static_cast<std::size_t>(provider)]) {
        throw std::runtime_error("AusBathyTopo must be an optional mixed regional grid");
    }
    const chart::View view{chart::mercator(151.4, -33.85), 18, 0, 70};
    constexpr chart::Point viewport{320, 200};
    const auto tiles = chart::selectReliefTiles(view, viewport, 0).visible;
    const chart::Bounds point{view.center.x, view.center.y, view.center.x, view.center.y};
    const auto tile = std::ranges::find_if(tiles, [&](auto id) { return chart::reliefTileBounds(id).contains(point); });
    if (tile == tiles.end()) throw std::runtime_error("Cannot locate the Australian relief test tile");
    const auto raster = cache / "relief-v1" / chart::reliefProviderCacheKey(provider) /
        std::to_string(tile->zoom) / std::to_string(tile->x) / (std::to_string(tile->y) + ".tif");
    std::filesystem::create_directories(raster.parent_path());
    writeElevationFixture(raster, chart::reliefTileBounds(*tile), [](double, double) { return -900.0F; });
    chart::WorkerPool pool(1);
    chart::ReliefLoader loader(pool, cache, true, false, 0, {}, {}, {.providers = options});
    loader.requestViewport(view, viewport, chart::Activity::idle, true);
    loader.wait();
    const auto result = loader.take();
    if (!result || !result->ready) throw std::runtime_error("Australian relief did not finish offline");
    const auto prepared = std::ranges::find(result->meshes, *tile, [](const auto& entry) { return entry.first; });
    const auto height = prepared != result->meshes.end() ? surfaceAt(*prepared->second, view.center) : std::nullopt;
    if (!height || std::abs(*height + 900) > 0.01F ||
        std::ranges::any_of(prepared->second->physical, [](float z) { return std::isfinite(z); })) {
        throw std::runtime_error("AusBathyTopo should provide offline visual elevations without physical authority");
    }
}

void testOfflineOffshoreMosaic(const std::filesystem::path& cache, bool benchmark = false) {
    constexpr chart::ReliefTile parent{6, 23, 26};
    const auto bounds = chart::reliefTileBounds(parent);
    const auto origin = bounds.center();
    const auto datum = chart::VerticalDatum::egm2008();
    const auto seabed = [origin](double x, double y) {
        return -4020.0F + static_cast<float>((x - origin.x) / 200000 + (y - origin.y) / 300000);
    };
    std::vector<chart::ReliefRaster> sources;
    for (int y = 0; y < 2; ++y) {
        for (int x = 0; x < 2; ++x) {
            const chart::ReliefTile child{parent.zoom + 1, parent.x * 2 + x, parent.y * 2 + y};
            const auto path = reliefPath(cache, child);
            std::filesystem::create_directories(path.parent_path());
            writeElevationFixture(path, chart::reliefTileBounds(child), seabed);
            const std::unique_ptr<GDALDataset, decltype(&GDALClose)> grid(
                static_cast<GDALDataset*>(GDALOpen(path.c_str(), GA_Update)), &GDALClose);
            if (!grid || grid->SetMetadataItem("summary", "ETOPO 2022 test mosaic") != CE_None ||
                grid->SetMetadataItem("description", "Topography; EGM2008 height") != CE_None) {
                throw std::runtime_error("Could not describe a regional coverage fixture");
            }
            sources.push_back(raster(path, chart::ReliefRasterKind::regional, false, datum));
        }
    }

    if (benchmark) {
        constexpr int intervals = 128;
        constexpr std::size_t trials = 9;
        std::array<std::array<double, trials>, 2> timings{};
        for (std::size_t trial = 0; trial < trials; ++trial) {
            for (std::size_t variant = 0; variant < 2; ++variant) {
                const std::size_t adaptive = (trial + variant) % 2;
                const auto start = std::chrono::steady_clock::now();
                const auto mesh = chart::prepareReliefMesh(bounds, {datum}, sources, intervals,
                                                           {}, {}, {}, {}, {}, adaptive != 0);
                timings[adaptive][trial] = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - start).count();
                if (trial != 0) continue;
                const auto file = cache / (adaptive ? "adaptive.mesh" : "dense.mesh");
                chart::writeReliefMesh(file, mesh);
                const auto geometryBytes = mesh.vertices.size() * sizeof(chart::ReliefVertex) +
                                           mesh.indices.size() * sizeof(std::uint32_t);
                std::cout << (adaptive ? "adaptive" : "dense") << " mosaic | " << mesh.indices.size() / 3
                          << " triangles | " << geometryBytes << " geometry bytes | "
                          << std::filesystem::file_size(file) << " cache bytes\n";
            }
        }
        for (auto& batch : timings) std::ranges::sort(batch);
        std::cout << "mosaic preparation median | dense " << timings[0][trials / 2]
                  << " ms | adaptive " << timings[1][trials / 2] << " ms\n";
        return;
    }

    constexpr int intervals = 32;
    const auto dense = chart::prepareReliefMesh(bounds, {datum}, sources, intervals, {}, {}, {}, {}, {}, false);
    const auto readOverview = [&] {
        chart::WorkerPool pool(1);
        chart::ReliefLoader loader(pool, cache, true, false, 0, {});
        loader.requestViewport({origin, 1000, 0, 70}, {320, 200}, chart::Activity::idle, true);
        loader.wait();
        const auto update = loader.take();
        if (!update || !update->ready) throw std::runtime_error("The offshore overview did not finish loading");
        const auto mesh = std::ranges::find_if(update->meshes, [parent](const auto& entry) { return entry.first == parent; });
        if (mesh == update->meshes.end()) throw std::runtime_error("Offline child grids did not supply their parent tile");
        return mesh->second;
    };
    auto adaptive = readOverview();
    if (adaptive->offshoreGrid.width != intervals + 3 || adaptive->indices.size() >= dense.indices.size() / 2 ||
        adaptive->frame != dense.frame || adaptive->provenance.size() != sources.size() ||
        dense.indices.size() != intervals * intervals * 6) {
        throw std::runtime_error("A smooth, compatible regional raster mosaic did not simplify on the offline loader");
    }
    const auto half = static_cast<float>((bounds.east - bounds.west) / 2);
    for (const auto& sample : dense.vertices) {
        const chart::Point local{sample.x, sample.y};
        const auto physical = adaptive->offshoreGrid.elevationAt(local, bounds);
        if (!std::isfinite(physical) || std::abs(physical - sample.elevation) > 0.002) {
            throw std::runtime_error("Adaptive offshore mosaic changed an original physical elevation");
        }
        const auto drawn = surfaceAt(*adaptive, {origin.x + sample.x, origin.y + sample.y});
        if (!drawn || std::abs(*drawn - sample.elevation) > 0.25) {
            throw std::runtime_error("Adaptive offshore mosaic lost coverage or changed seabed relief");
        }
        if (std::abs(sample.x) != half && std::abs(sample.y) != half) continue;
        const auto edge = vertexAt(*adaptive, {origin.x + sample.x, origin.y + sample.y});
        if (!edge || std::abs(adaptive->vertices[*edge].elevation - sample.elevation) > 0.002F) {
            throw std::runtime_error("Adaptive offshore mosaic omitted or moved a shared boundary knot");
        }
    }
    chart::relief_profile::reset();
    const auto reopened = readOverview();
    const auto profile = chart::relief_profile::snapshot();
    using chart::relief_profile::Counter;
    if (reopened->offshoreGrid.elevations != adaptive->offshoreGrid.elevations ||
        profile.counters[static_cast<std::size_t>(Counter::meshCacheHits)] == 0 ||
        profile.counters[static_cast<std::size_t>(Counter::meshesBuilt)] != 0) {
        throw std::runtime_error("The offline loader rebuilt a prepared regional mosaic");
    }

    sources.front().datum = chart::VerticalDatum::navd88();
    if (chart::prepareReliefMesh(bounds, {datum}, sources, intervals).offshoreGrid.width != 0) {
        throw std::runtime_error("The adaptive regional mosaic accepted a different source datum");
    }
}

void testOffscreenReliefReclaim(const std::filesystem::path& cache) {
    constexpr chart::ReliefTile west{fixtureZoom, 309, 378}, east{fixtureZoom, 310, 378};
    for (const auto id : {west, east}) writeReliefTile(cache, id);
    constexpr auto MiB = 1U << 20;
    auto resources = std::make_shared<chart::ResourceManager>(chart::ResourceBudgets{
        .cpuBytes = 32 * MiB, .temporaryBytes = 16 * MiB});
    chart::WorkerPool pool(1);
    std::counting_semaphore<1024> available{0};
    chart::ReliefLoader loader(pool, cache, true, false, 200, [&] { available.release(); }, {}, {}, resources);
    constexpr chart::Point viewport{40, 20};
    const auto receive = [&](const auto& wanted) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        for (;;) {
            if (auto update = loader.take(); update && update->ready && wanted(*update)) return std::move(*update);
            if (!available.try_acquire_until(deadline)) throw std::runtime_error("Relief viewport did not settle");
        }
    };
    const auto rendered = [](const chart::ReliefUpdate& update, chart::ReliefTile id) {
        return update.resourceLimited == 0 && update.meshes.size() == 1 && update.meshes.front().first == id;
    };

    chart::View view{chart::reliefTileBounds(west).center(), tileSize / 512, 0, 80};
    loader.requestViewport(view, viewport, chart::Activity::idle, true);
    auto initial = receive([&](const auto& update) { return rendered(update, west); });
    auto previousFrame = std::move(initial.meshes.front().second);
    const auto relief = static_cast<std::size_t>(chart::ResourceKind::relief);
    const auto meshBytes = resources->snapshot().bytes[relief];
    // Leave less than one mesh under the optional 12 MiB ceiling, but enough
    // room after the previous frame releases its equally sized tile.
    if (meshBytes == 0 || meshBytes > 6 * MiB) throw std::runtime_error("Unexpected relief fixture size");
    const auto blocker = resources->tryReserve(chart::ResourceKind::decodedChart, 12 * MiB - meshBytes * 3 / 2);
    const auto before = resources->snapshot();
    if (!blocker || before.pressured()) throw std::runtime_error("Relief fixture must stay below the high-water mark");

    view.center = chart::reliefTileBounds(east).center();
    loader.requestViewport(view, viewport, chart::Activity::idle, true);
    receive([](const auto& update) { return update.resourceLimited != 0 && update.meshes.empty(); });
    const auto blocked = resources->snapshot();
    if (blocked.evictions != before.evictions + 1 || blocked.bytes[relief] != meshBytes || blocked.pressured()) {
        throw std::runtime_error("The loader did not reclaim the offscreen tile while preserving the previous frame");
    }

    previousFrame.reset();
    loader.requestViewport(view, viewport, chart::Activity::idle, true);
    receive([&](const auto& update) { return rendered(update, east); });
}

chart::ReliefUpdate prepareTilePair(const std::filesystem::path& cache, unsigned workers, bool reenter,
                                  chart::ReliefTile left = {fixtureZoom, 309, 378}) {
    chart::WorkerPool pool(workers);
    std::binary_semaphore available{0};
    chart::ReliefLoader loader(pool, cache, true, true, 0, [&] { available.release(); });
    const auto west = chart::reliefTileBounds(left);
    const auto span = west.east - west.west;
    const chart::View view{{west.east, west.center().y}, span / 512, 0, 80};
    const chart::Point viewport{40, 20};
    loader.requestViewport(view, viewport, chart::Activity::idle, true);
    if (reenter) {
        auto distant = view;
        distant.center.x += span * 3;
        loader.requestViewport(distant, viewport, chart::Activity::visible, true);
        loader.requestViewport(view, viewport, chart::Activity::idle, true);
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (available.try_acquire_until(deadline)) {
        if (auto update = loader.take(); update && update->ready) {
            loader.cancel();
            loader.wait();
            return std::move(*update);
        }
    }
    throw std::runtime_error("Relief preparation did not finish after returning to the viewport");
}

void checkCachedRelief(const std::filesystem::path& cache) {
    chart::relief_profile::reset();
    const auto prepared = prepareTilePair(cache, 2, false);
    const auto profile = chart::relief_profile::snapshot();
    using chart::relief_profile::Counter;
    if (prepared.meshes.size() != 2 || profile.counters[static_cast<std::size_t>(Counter::meshCacheHits)] != 2 ||
        profile.counters[static_cast<std::size_t>(Counter::meshesBuilt)] != 0) {
        throw std::runtime_error("The visible relief loader did not reuse both batch-prepared meshes");
    }
}

void benchmarkRelief(const std::filesystem::path& cache) {
    for (const auto tile : {chart::ReliefTile{6, 19, 23}, chart::ReliefTile{10, 309, 378}}) {
        writeReliefTile(cache, tile);
        writeReliefTile(cache, {tile.zoom, tile.x + 1, tile.y});
        for (const auto label : {"cold", "warm"}) {
            chart::relief_profile::reset();
            const auto start = std::chrono::steady_clock::now();
            const auto result = prepareTilePair(cache, 2, false, tile);
            const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
            if (result.meshes.size() != 2) throw std::runtime_error("Expected both benchmark terrain tiles");
            std::cout << label << " zoom " << tile.zoom << " | " << result.meshes.size() << " tiles | "
                      << elapsed.count() << " ms\n" << chart::relief_profile::report(chart::relief_profile::snapshot())
                      << '\n';
        }
    }
}

void benchmarkCoastalClaims() {
    constexpr chart::Bounds tile{-2500, -2500, 2500, 2500};
    const auto strip = [](double west, bool dry) {
        constexpr int segments = 900;
        const double east = west + 500;
        std::vector<chart::Point> outline;
        outline.reserve(segments + 3);
        for (int i = 0; i <= segments; ++i) {
            const double x = std::lerp(west, east, static_cast<double>(i) / segments);
            outline.push_back({x, 100 * std::sin(x / 300) + 20 * std::sin(x / 5)});
        }
        const double edge = dry ? 1000 : -1000;
        outline.insert(outline.end(), {{east, edge}, {west, edge}});
        return encodePolygon(polygon(outline));
    };
    std::vector<std::vector<unsigned char>> land, water;
    for (int layer = 0; layer < 5; ++layer) {
        for (int part = 0; part < 11; ++part) {
            const double west = -2700 + 500 * part + layer * 0.35;
            land.push_back(strip(west, true));
            water.push_back(strip(west, false));
        }
    }
    std::vector<chart::ReliefSurfaceMask> masks;
    masks.reserve(land.size());
    for (std::size_t i = 0; i < land.size(); ++i) masks.push_back({land[i], water[i]});

    for (int run = 0; run < 3; ++run) {
        const auto start = std::chrono::steady_clock::now();
        const chart::ReliefCoast coast(tile, masks, {});
        const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
        std::uint64_t materialHash = 0;
        for (double x = -2450; x <= 2450; x += 3) {
            for (double y = -1200; y < 1200; y += 31) {
                materialHash = materialHash * 37 + static_cast<unsigned>(coast.materialAt({x, y}));
            }
        }
        std::cout << "Coastal claim overlay " << elapsed.count() << " ms; material hash " << materialHash << '\n';
    }
}

void testParallelPreparation(const std::filesystem::path& cache) {
    const auto serial = prepareTilePair(cache, 1, false);
    const auto parallel = prepareTilePair(cache, 4, true);
    const std::vector<chart::ReliefTile> expected{{fixtureZoom, 309, 378}, {fixtureZoom, 310, 378}};
    if (serial.visible != expected || parallel.visible != expected ||
        serial.meshes.size() != expected.size() || parallel.meshes.size() != expected.size()) {
        throw std::runtime_error("Relief preparation did not return the visible tiles after panning");
    }
    const auto coordinates = [](const chart::ReliefVertex& point) {
        return std::tuple{point.x, point.y, point.elevation, point.nx, point.ny, point.nz};
    };
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& [serialTile, serialMesh] = serial.meshes[i];
        const auto& [parallelTile, parallelMesh] = parallel.meshes[i];
        if (serialTile != parallelTile || serialMesh->indices != parallelMesh->indices ||
            !std::ranges::equal(serialMesh->vertices, parallelMesh->vertices, {}, coordinates, coordinates)) {
            throw std::runtime_error("Parallel relief preparation changed the viewport mesh");
        }
    }
}

void testStitchedSeams(const std::filesystem::path& cache, bool benchmark = false) {
    constexpr chart::Bounds left{-200, -100, 0, 100}, right{0, -100, 200, 100};
    const auto westRaster = cache / "stitch-west.tif";
    const auto eastRaster = cache / "stitch-east.tif";
    writeElevationFixture(westRaster, left, [](double, double) { return -9.0F; });
    writeElevationFixture(eastRaster, right, [](double, double) { return -15.0F; });
    const auto island = polygon(std::array{chart::Point{-55, 23}, chart::Point{20, 30},
        chart::Point{32, 53}, chart::Point{-36, 63}});
    const auto surrounding = polygon(std::array{chart::Point{-245, -143}, chart::Point{245, -143},
        chart::Point{245, 143}, chart::Point{-245, 143}});
    const auto land = encodePolygon(island);
    const auto water = encodePolygon(surrounding);
    const std::array masks{chart::ReliefSurfaceMask{land, water}};
    const auto prepare = [&](chart::Bounds bounds, const chart::ReliefFrame& frame,
                             const std::filesystem::path& path, int intervals,
                             std::span<const chart::ReliefControl> controls = {}) {
        const std::array sources{raster(path, chart::ReliefRasterKind::encDepth, false, frame.datum)};
        return std::make_shared<const chart::ReliefMesh>(
            chart::prepareReliefMesh(bounds, frame, sources, intervals, {}, controls, {}, masks));
    };
    constexpr chart::Point shoal{0, -16};
    constexpr chart::Point drying{0, -62};
    const std::array constraints{
        chart::ReliefControl{shoal, -2.2F, chart::ReliefControlKind::depthLimit},
        chart::ReliefControl{drying, 0.36F, chart::ReliefControlKind::depth}};
    auto leftMesh = prepare(left, chartFrame(), westRaster, 12);
    auto rightMesh = prepare(right, chartFrame(), eastRaster, 25, constraints);
    const std::array input{leftMesh, rightMesh};
    auto resources = std::make_shared<chart::ResourceManager>();
    const auto started = std::chrono::steady_clock::now();
    const auto joined = chart::stitchReliefMeshes(input, {}, resources);
    const auto finished = std::chrono::steady_clock::now();
    if (joined.tiles.size() != 2 || !joined.issues.empty()) {
        throw std::runtime_error("A common-datum shoreline with unlike LODs did not stitch");
    }
    const auto& a = *joined.tiles[0].mesh;
    const auto& b = *joined.tiles[1].mesh;
    const auto edge = [](const chart::ReliefMesh& mesh, double x) {
        using Segment = std::tuple<double, double, float, float, float, float, chart::ReliefMaterial>;
        std::vector<Segment> segments;
        for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
            for (std::size_t j = 0; j < 3; ++j) {
                auto u = mesh.indices[i + j], v = mesh.indices[i + (j + 1) % 3];
                const auto position = [&](auto index) {
                    const auto& vertex = mesh.vertices[index];
                    return chart::Point{mesh.origin.x + vertex.x, mesh.origin.y + vertex.y};
                };
                if (std::abs(position(u).x - x) > 1e-5 || std::abs(position(v).x - x) > 1e-5) continue;
                if (position(u).y > position(v).y) std::swap(u, v);
                if (position(v).y - position(u).y < 1e-5) continue;
                segments.emplace_back(position(u).y, position(v).y, mesh.vertices[u].elevation,
                    mesh.vertices[v].elevation, mesh.physical[u], mesh.physical[v],
                    mesh.vertices[mesh.indices[i]].material);
            }
        }
        std::ranges::sort(segments, {}, [](const Segment& item) { return std::get<0>(item); });
        return segments;
    };
    const auto aa = edge(a, 0);
    const auto bb = edge(b, 0);
    const auto matched = [](const auto& p, const auto& q) {
        const auto equivalent = [](auto x, auto y) {
            return std::abs(x - y) < 0.00005 || (std::isnan(x) && std::isnan(y));
        };
        return equivalent(std::get<0>(p), std::get<0>(q)) && equivalent(std::get<1>(p), std::get<1>(q)) &&
            equivalent(std::get<2>(p), std::get<2>(q)) && equivalent(std::get<3>(p), std::get<3>(q)) &&
            equivalent(std::get<4>(p), std::get<4>(q)) && equivalent(std::get<5>(p), std::get<5>(q)) &&
            std::get<6>(p) == std::get<6>(q);
    };
    if (aa.size() < 30 || !std::ranges::equal(aa, bb, matched)) {
        throw std::runtime_error("Both tiles must use the same boundary topology, elevations and materials");
    }
    if (std::abs(physicalAt(a, shoal) - constraints.front().elevation) > 0.001F ||
        std::abs(physicalAt(a, drying) - constraints.back().elevation) > 0.001F) {
        throw std::runtime_error("A stitched edge lost the charted least depth or drying observation");
    }
    expectSurface(a, {-0.5, 47}, chart::ReliefMaterial::land, 0, 0);
    expectSurface(b, {0.5, 47}, chart::ReliefMaterial::land, 0, 0);
    const auto reused = chart::stitchReliefMeshes(input, joined.tiles);
    if (reused.tiles[0].mesh != joined.tiles[0].mesh || reused.tiles[1].mesh != joined.tiles[1].mesh) {
        throw std::runtime_error("Stable edge inputs rebuilt an already compatible mesh");
    }
    if (benchmark) {
        const auto ms = [](auto span) { return std::chrono::duration<double, std::milli>(span).count(); };
        const auto peak = resources->snapshot().peakCpuBytes;
        std::cout << "Mixed LOD island edge | " << aa.size() << " shared segments | " << ms(finished - started)
                  << " ms to stitch | " << peak << " bytes peak managed CPU across edge preparation\n";
        return;
    }
    const auto south = prepare({0, -100, 100, 0}, chartFrame(), eastRaster, 23, constraints);
    const auto north = prepare({0, 0, 100, 100}, chartFrame(), eastRaster, 21);
    const auto quadtree = chart::stitchReliefMeshes(std::array{leftMesh, south, north});
    if (quadtree.tiles.size() != 3 || !quadtree.issues.empty()) {
        throw std::runtime_error("A coarse tile's edge did not stitch to two fine neighbors");
    }
    auto pieces = edge(*quadtree.tiles[1].mesh, 0);
    const auto northern = edge(*quadtree.tiles[2].mesh, 0);
    pieces.insert(pieces.end(), northern.begin(), northern.end());
    if (!std::ranges::equal(edge(*quadtree.tiles[0].mesh, 0), pieces, matched)) {
        throw std::runtime_error("A coarse tile's edge differs from its two fine neighbors");
    }
    auto conflictingPin = constraints.back();
    conflictingPin.elevation = -3.5F;
    const auto conflicting = prepare(left, chartFrame(), westRaster, 12, std::span(&conflictingPin, 1));
    const auto disagreement = chart::stitchReliefMeshes(std::array{conflicting, rightMesh});
    if (disagreement.tiles[0].mesh != conflicting || disagreement.tiles[1].mesh != rightMesh ||
        std::ranges::none_of(disagreement.issues, [](const auto& edge) {
            return edge.status == chart::ReliefBoundaryStatus::conflictingObservations;
        })) {
        throw std::runtime_error("Independent conflicting survey measurements were modified during stitching");
    }
    const auto unknown = chart::VerticalDatum::unknown("unrelated fixture");
    const auto separate = prepare(right, {unknown}, eastRaster, 25);
    const auto unresolved = chart::stitchReliefMeshes(std::array{leftMesh, separate}, joined.tiles);
    if (unresolved.tiles[0].mesh != leftMesh || unresolved.tiles[1].mesh != separate ||
        unresolved.issues.size() != 1 ||
        unresolved.issues.front().status != chart::ReliefBoundaryStatus::unrelatedDatums) {
        throw std::runtime_error("An unknown datum was treated as a compatible terrain frame");
    }
    const auto restricted = std::make_shared<chart::ResourceManager>(
        chart::ResourceBudgets{.cpuBytes = 1024, .temporaryBytes = 1024});
    const auto deferred = chart::stitchReliefMeshes(input, {}, restricted);
    if (deferred.tiles[0].mesh != leftMesh || deferred.tiles[1].mesh != rightMesh ||
        deferred.issues.size() != 1 ||
        deferred.issues.front().status != chart::ReliefBoundaryStatus::resourceLimited) {
        throw std::runtime_error("Resource pressure displayed a partially stitched boundary");
    }
}

void testUnavailableWater(const std::filesystem::path& cache) {
    constexpr chart::Bounds tile{-200, -200, 200, 200};
    const auto path = cache / "unavailable-water.tif";
    writeElevationFixture(path, tile, [](double, double) { return -6.0F; });
    const std::array sources{raster(path)};
    const auto box = [](double x0, double y0, double x1, double y1) {
        return polygon(std::array{chart::Point{x0, y0}, chart::Point{x1, y0},
                                   chart::Point{x1, y1}, chart::Point{x0, y1}});
    };
    const auto county = encodePolygon(box(-220, -220, 220, 220));
    const auto coveredByFinerChart = encodePolygon(box(-10, -70, 30, -30));
    auto unsupported = box(1, -190, 3, 190);
    auto validHole = box(1.4, 38, 2.6, 63);
    if (unsupported.addRing(validHole.getExteriorRing()) != OGRERR_NONE || !unsupported.IsValid()) {
        throw std::runtime_error("Cannot create exact unresolved datum fixture");
    }
    const auto conflict = encodePolygon(unsupported);
    const std::array surfaces{chart::ReliefSurfaceMask{{}, county}};
    const std::array datumMasks{chart::ReliefSurfaceMask{{}, coveredByFinerChart},
                                chart::ReliefSurfaceMask{conflict, county}};

    const auto mesh = chart::prepareReliefMesh(tile, chartFrame(), sources, 12, {}, {}, {}, surfaces, datumMasks);
    if (surfaceAt(mesh, {2, 188}) || surfaceAt(mesh, {2, 110}) || surfaceAt(mesh, {2, -100}) ||
        surfaceAt(mesh, {1.1, 50})) {
        throw std::runtime_error("A mesh crossed a narrow unresolved datum region");
    }
    for (const auto point : {chart::Point{0, 100}, chart::Point{4, 100}, chart::Point{2, -50},
                             chart::Point{2, 50}}) {
        expectSurface(mesh, point, chart::ReliefMaterial::water, -6.001F, -5.999F);
    }
}

void testOriginalShoreline(const std::filesystem::path& archive,
                           std::span<const chart::ReliefContourSegment> shoreline) {
    const auto files = chart::listEncArchiveCells(archive);
    const char* drivers[]{"S57", nullptr};
    const char* options[]{"UPDATES=APPLY", nullptr};
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> raw(files.empty() ? nullptr : static_cast<GDALDataset*>(
        GDALOpenEx(files.front().c_str(), GDAL_OF_VECTOR, drivers, options, nullptr)), GDALClose);
    if (!raw || shoreline.empty()) throw std::runtime_error("The Boston ENC did not provide a usable shoreline");
    const auto matches = [](const OGRLineString& line, int index, chart::Point point) {
        const auto expected = chart::mercator(line.getX(index), line.getY(index));
        return std::hypot(expected.x - point.x, expected.y - point.y) < 1e-5;
    };
    std::size_t sample = 0;
    const auto checkLine = [&](const OGRLineString& line) {
        for (int i = 1; i < line.getNumPoints(); ++i) {
            if (line.getX(i - 1) == line.getX(i) && line.getY(i - 1) == line.getY(i)) continue;
            if (sample == shoreline.size() || !matches(line, i - 1, shoreline[sample].start) ||
                !matches(line, i, shoreline[sample].end) || shoreline[sample].elevation != 0) {
                throw std::runtime_error("ENC relief altered the original Boston shoreline geometry");
            }
            ++sample;
        }
    };
    for (const auto* layer : {"COALNE", "SLCONS"}) {
        auto* coast = raw->GetLayerByName(layer);
        if (!coast) throw std::runtime_error("The Boston ENC is missing an expected shoreline layer");
        const auto before = sample;
        while (auto* next = coast->GetNextFeature()) {
            const std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)> feature(next, OGRFeature::DestroyFeature);
            if (std::string_view(layer) == "SLCONS") {
                const auto level = feature->GetFieldAsInteger("WATLEV");
                if (level == 3 || level == 4 || level == 5 || level == 7) continue;
            }
            const auto* geometry = feature->GetGeometryRef();
            if (!geometry || geometry->IsEmpty()) continue;
            if (wkbFlatten(geometry->getGeometryType()) == wkbLineString) {
                checkLine(*geometry->toLineString());
            } else if (wkbFlatten(geometry->getGeometryType()) == wkbPolygon) {
                const auto& polygon = *geometry->toPolygon();
                checkLine(*polygon.getExteriorRing());
                for (int i = 0; i < polygon.getNumInteriorRings(); ++i) checkLine(*polygon.getInteriorRing(i));
            }
        }
        if (sample == before) throw std::runtime_error("A Boston ENC shoreline layer contained no segments");
    }
    if (sample != shoreline.size()) throw std::runtime_error("ENC relief added lines to the charted Boston shoreline");
}

void testBusyEncRelief(const std::filesystem::path& cache, const std::filesystem::path& seed) {
    const std::string cell = "US5BOSCD";
    const auto archive = cache / "noaa" / (cell + ".zip");
    std::filesystem::create_directories(archive.parent_path());
    std::filesystem::copy_file(seed / "noaa" / (cell + ".zip"), archive);
    const auto southwest = chart::mercator(-71.025, 42.300);
    const auto northeast = chart::mercator(-70.950, 42.375);
    const std::array sources{chart::EncReliefCell{
        cell, {southwest.x, southwest.y, northeast.x, northeast.y}, chart::EncSource{archive, {}}, 20000, 5
    }};

    // Supply only the ENC archive and leave the ENC download queue busy for
    // the entire viewport request. Cached chart geometry still has to appear.
    chart::WorkerPool pool(2);
    std::counting_semaphore<64> available{0};
    chart::ReliefLoader loader(pool, cache, true, false, 0, [&] { available.release(); });
    const chart::View view{chart::mercator(-71.006, 42.333), 2, 0, 80};
    loader.requestViewport(view, {320, 200}, chart::Activity::visible, true, sources);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (available.try_acquire_until(deadline)) {
        const auto update = loader.take();
        if (!update || !update->ready) continue;
        const auto prepared = chart::prepareEncRelief(cache, cell, sources.front().source);
        if (!prepared || update->meshes.empty()) {
            throw std::runtime_error("A cached ENC did not provide any relief while the chart queue was busy");
        }
        // NOAA ENCs give their soundings in MLLW (DSPM_SDAT 12): the relief
        // frame, while their heights datum (MHW) applies to no sounding.
        if (prepared->datums.soundings.empty() || prepared->datums.soundings.front().id != "S57:12" ||
            prepared->datums.edition.empty() || update->datum.frames != std::vector<std::string>{"MLLW"} ||
            std::ranges::any_of(update->meshes, [](const auto& tile) { return tile.second->frame != "S57:12"; })) {
            throw std::runtime_error("The Boston ENC relief was not in the chart's MLLW sounding datum");
        }
        const auto* detail = &prepared->observations();
        if (detail->landWkb.empty()) throw std::runtime_error("The cached ENC did not retain its LNDARE geometry");
        OGRGeometry* decoded = nullptr;
        if (detail->coverageWkb.empty() || OGRGeometryFactory::createFromWkb(
                detail->coverageWkb.data(), nullptr, &decoded, detail->coverageWkb.size()) != OGRERR_NONE) {
            throw std::runtime_error("The cached ENC did not retain its M_COVR coverage geometry");
        }
        const OGRGeometryUniquePtr coverage(decoded);
        const OGRPoint center(view.center.x, view.center.y);
        if (!coverage || coverage->IsEmpty() || !coverage->IsValid() || !coverage->Intersects(&center)) {
            throw std::runtime_error("The cached ENC coverage did not include its Boston viewport in Web Mercator");
        }
        decoded = nullptr;
        if (detail->waterWkb.empty() || OGRGeometryFactory::createFromWkb(
                detail->waterWkb.data(), nullptr, &decoded, detail->waterWkb.size()) != OGRERR_NONE) {
            throw std::runtime_error("The cached ENC did not retain its DEPARE and DRGARE geometry");
        }
        const OGRGeometryUniquePtr water(decoded);
        if (!water || water->IsEmpty() || !water->IsValid()) {
            throw std::runtime_error("The charted water footprint was invalid");
        }
        const OGRGeometryUniquePtr outside(water->Difference(coverage.get()));
        if (!outside || (!outside->IsEmpty() && OGR_G_Area(OGRGeometry::ToHandle(outside.get())) > 0.001)) {
            throw std::runtime_error("The charted water footprint extended past M_COVR coverage");
        }
        testOriginalShoreline(archive, detail->shorelines);
        if (std::ranges::none_of(update->meshes, [](const auto& tile) { return !tile.second->shorelines.empty(); })) {
            throw std::runtime_error("Offline relief omitted the chart's shoreline from the visible terrain");
        }
        for (const auto& control : detail->controls) {
            if (control.kind != chart::ReliefControlKind::depth || control.elevation >= 0) continue;
            for (const auto& [tile, mesh] : update->meshes) {
                (void)tile;
                const auto point = control.position;
                if (std::ranges::any_of(mesh->indices, [&](std::uint32_t index) {
                    const auto& vertex = mesh->vertices.at(index);
                    return std::abs(mesh->origin.x + vertex.x - point.x) < 0.025 &&
                           std::abs(mesh->origin.y + vertex.y - point.y) < 0.025 &&
                           std::abs(vertex.elevation - control.elevation) < 0.01F &&
                           vertex.material == chart::ReliefMaterial::water;
                })) return;
            }
        }
        throw std::runtime_error("Offline relief omitted the chart's original sounding positions and depths");
    }
    throw std::runtime_error("A busy chart download queue blocked relief from an already available ENC");
}

} // namespace

int main(int argc, char** argv) {
    std::filesystem::path cache;
    int result = 0;
    try {
        GDALAllRegister();
        if (argc == 3 && std::string_view(argv[1]) == "--write-boston-dem") {
            writeBostonRelief(argv[2]);
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--write-cached-relief") {
            writeCachedRelief(argv[2]);
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--check-cached-relief") {
            checkCachedRelief(argv[2]);
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--benchmark-coastal-claims") {
            benchmarkCoastalClaims();
            return 0;
        }
        const bool checkEnc = argc == 3 && std::string_view(argv[1]) == "--check-enc";
        const bool benchmark = argc == 2 && std::string_view(argv[1]) == "--benchmark";
        if (argc != 1 && !checkEnc && !benchmark) {
            std::cerr << "Usage: relief-tests [--write-boston-dem CACHE_DIR | --check-enc SEED_CACHE | "
                         "--write-cached-relief CACHE_DIR | --check-cached-relief CACHE_DIR | "
                         "--benchmark | --benchmark-coastal-claims]\n";
            return 2;
        }
        auto temporary = (std::filesystem::temp_directory_path() / "chart-relief-test-XXXXXX").string();
        if (!mkdtemp(temporary.data())) throw std::runtime_error("Cannot create relief test cache");
        cache = temporary;
        if (checkEnc) {
            testBusyEncRelief(cache, argv[2]);
        } else if (benchmark) {
            benchmarkRelief(cache);
            testStitchedSeams(cache, true);
            testOfflineOffshoreMosaic(cache / "offshore-mosaic", true);
        } else {
            testRawReliefDownload(cache / "raw-download");
            testAuxiliaryReliefTransport(cache / "raw-auxiliary");
            testWorldwideReliefProviderSelection(cache / "raw-worldwide");
            testGebcoTypeIdentifiers(cache / "gebco-types");
            testReliefCacheVerification(cache / "verify-cache");
            testGebcoTypeQualityFeather(cache / "gebco-feather");
            testCoastalSurveyPreview(cache / "coastal-survey");
            testEstimatedCoastalPreview(cache / "coastal-estimates");
            testCoastalCacheWithNoDrawableWater(cache / "shallow-coastal-cache");
            testNominalReliefIsVisual(cache);
            testStitchedVisualPhysicalDepth(cache);
            testResolvedHeightsReplaceNominalPreview(cache / "nominal-and-resolved");
            testCopernicusFallbackCoverage(cache / "copernicus-fallback");
            testSurveyedWaterPreviewHalo(cache);
            testSurveyNormalsAcrossTileEdge(cache / "survey-edge-normal");
            testSurveyPreviewRetainsResolvedDepth(cache / "survey-resolved-depth");
            testRawGridMemo(cache / "raw-grid-memo");
            testNearNoDataCoverage(cache / "near-nodata");
            testMesh(cache);
            testOpenOceanMesh(cache);
            testUnavailableRasterCoverage(cache);
            testChartedLandPriority(cache);
            testChartPrecedence();
            testCoastalClaimHole();
            testEncCoverageBlocksCoarserMaterial(cache);
            testEncCoverageUnion();
            testDenseCoastalClipping();
            testShorelineIndex();
            testCoastUnmovedByDatum(cache);
            testEnrichedRelief(cache);
            testSeabedShape(cache);
            testObservedTileSeam(cache);
            testShorelineWithoutDem();
            testObliqueShoreline(cache);
            testTileSelection();
            testHiddenReliefYields(cache / "hidden");
            testRegionalHeightfieldHandoff(cache / "heightfield-handoff");
            testOfflineCoarseReliefFromChildren(cache / "coarse-offline");
            testGmrtNegativeCacheExpiry(cache / "gmrt-expiry");
            testPacificReliefFootprint(cache);
            testCachedAustralianRelief(cache / "australia-offline");
            testOfflineOffshoreMosaic(cache / "offshore-mosaic");
            testOffscreenReliefReclaim(cache / "offscreen-reclaim");
            testParallelPreparation(cache);
            testStitchedSeams(cache);
            testUnavailableWater(cache);
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    if (!cache.empty()) std::filesystem::remove_all(cache);
    return result;
}
