/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/navigation.hpp"
#include "relief_fixtures.hpp"
#include "relief/pacific_relief.hpp"
#include "relief/relief_cache.hpp"
#include "relief/relief_loader.hpp"
#include "relief/loading/detail.hpp"
#include "relief/loading/pack_gebco.hpp"
#include <limits>
#include "scheduler/resource_manager.hpp"
#include "util/gdal_cancellation.hpp"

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
#include <iostream>
#include <iterator>
#include <memory>
#include <numbers>
#include <span>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

namespace {

constexpr int fixtureZoom = 10;
constexpr auto tileSize = chart::worldWidth / (1 << fixtureZoom);
using namespace relief_fixtures;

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
            // Content digests of the rasters are memos, not prepared artifacts.
            if (entry.path().filename() != "relief-v1" && entry.path().filename() != "fingerprints") {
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
                       std::array<double, 6> affine, int side, Sample sample, int rows = 0) {
    if (!rows) rows = side;
    auto* memory = GetGDALDriverManager()->GetDriverByName("MEM");
    auto* netcdf = GetGDALDriverManager()->GetDriverByName("netCDF");
    if (!memory || !netcdf) throw std::runtime_error("GEBCO fixture drivers are unavailable");
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> raster(
        memory->Create("", side, rows, 1, type, nullptr), GDALClose);
    OGRSpatialReference reference;
    if (!raster || reference.importFromEPSG(4326) != OGRERR_NONE ||
        raster->SetSpatialRef(&reference) != CE_None || raster->SetGeoTransform(affine.data()) != CE_None) {
        throw std::runtime_error("Creating a GEBCO source type fixture failed");
    }
    std::vector<float> samples(static_cast<std::size_t>(side) * rows);
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < side; ++column) samples[row * side + column] = sample(column, row);
    }
    auto* band = raster->GetRasterBand(1);
    if (band->SetMetadataItem("NETCDF_VARNAME", name) != CE_None ||
        band->RasterIO(GF_Write, 0, 0, side, rows, samples.data(), side, rows, GDT_Float32, 0, 0, nullptr) != CE_None) {
        throw std::runtime_error("Writing a GEBCO source type fixture failed");
    }
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> output(
        netcdf->CreateCopy(path.c_str(), raster.get(), true, nullptr, nullptr, nullptr), GDALClose);
    if (!output) throw std::runtime_error("Publishing a GEBCO source type fixture failed");
}

void testNativeGebco(const std::filesystem::path& cache) {
    using namespace chart::relief_loader_detail;
    fs::create_directories(cache);
    const auto input = cache / "northwest.nc";
    writeGebcoFixture(input, "elevation", GDT_Int16, {-180,1./240,0,90,0,-1./240}, 64,
                      [](int x, int y) { return x + 64*y - 2048; });
    std::unique_ptr<GDALDataset, decltype(&GDALClose)> grid(
        static_cast<GDALDataset*>(GDALOpen(input.c_str(), GA_ReadOnly)), GDALClose);
    const char* arguments[]{"-of","MEM","-srcwin","3","2","55","50",nullptr};
    const std::unique_ptr<GDALTranslateOptions, decltype(&GDALTranslateOptionsFree)> options(
        GDALTranslateOptionsNew(const_cast<char**>(arguments), nullptr), &GDALTranslateOptionsFree);
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> window(
        static_cast<GDALDataset*>(GDALTranslate("", grid.get(), options.get(), nullptr)), GDALClose);
    for (unsigned stride : {1u,2u,3u,4u,7u}) {
        const GebcoWindow tile{{-180+9.5/240,90-(8.5+5*stride)/240,
                                -180+(9.5+6*stride)/240,90-8.5/240},stride};
        const auto output = cache / "subset.nc";
        // The complete grid, then a window of it that starts elsewhere.
        for (const auto& [source, left, top] : {std::tuple{grid.get(), 0, 0}, std::tuple{window.get(), 3, 2}}) {
            if (!source || !PackGebco::extract(*source, tile, output, left, top))
                throw std::runtime_error("Cannot crop native GEBCO fixture");
            std::unique_ptr<GDALDataset, decltype(&GDALClose)> cropped(
                static_cast<GDALDataset*>(GDALOpen(output.c_str(), GA_ReadOnly)), GDALClose);
            std::array<int,42> samples{};
            if (!cropped || cropped->GetRasterBand(1)->RasterIO(GF_Read,0,0,7,6,samples.data(),7,6,
                                                                GDT_Int32,0,0) != CE_None)
                throw std::runtime_error("Cannot read native GEBCO subset");
            for (int i = 0; i < 42; ++i)
                if (samples[i] != 9 + i%7*int(stride) + 64*(8 + i/7*int(stride)) - 2048)
                    throw std::runtime_error("Native GEBCO stride shifted a sample");
        }
        if (window && PackGebco::extract(*window, tile, output, 20, 2))
            throw std::runtime_error("Cropped GEBCO outside of the loaded window");
    }
}

void testPackGebco(const std::filesystem::path& cache) {
    using namespace chart::relief_loader_detail;
    int transfers = 0;
    auto fetch = [&](std::string_view url, const fs::path& path, std::stop_token) {
        ++transfers;
        const auto field = [&](std::string_view key) {
            const auto at = url.find(key);
            if (at == url.npos) throw std::runtime_error("Missing grid request field");
            return std::stod(std::string(url.substr(at+key.size())));
        };
        const double x = field("&west="), y = field("&north="), step = field("&horizStride=")/240;
        const int width = 1 + std::lround((field("&east=")-x)/step);
        const int height = 1 + std::lround((y-field("&south="))/step);
        const bool types = url.find("var=tid") != url.npos;
        const std::array<double,6> geo{x-step/2,step,0,y+step/2,0,-step};
        writeGebcoFixture(path, types ? "tid" : "elevation", types ? GDT_Byte : GDT_Int16,
            geo, width, [&](int i, int j) {
                return types ? 11 : -1000 + int(std::lround((x+i*step+y-j*step)*240))%500;
            }, height);
    };
    fs::create_directories(cache / chart::worldReliefCacheDirectory);
    std::ofstream(cache / chart::worldReliefCacheDirectory / "full.grid") << "unverified";
    PackGebco group(cache, fetch, 10000);
    if (group.select({10,0,301}) || group.select({10,1023,301}))
        throw std::runtime_error("Wrapped GEBCO window crossed the date line");
    for (int z : {10,9,8}) {
        const auto start = transfers;
        for (int i : {0,1}) {
            const chart::ReliefTile tile{z,(529>>(10-z))+i,301>>(10-z)};
            const auto box = geographicRequest(requestBounds(tile));
            const auto request = gebcoWindow(box);
            const auto transfer = group.select(tile);
            const auto path = cache / "test.nc";
            const auto tid = chart::gebcoTypeIdentifierPath(path);
            transfer(request.url(false), path, {});
            transfer(request.url(true), tid, {});
            if (!chart::validGebcoTypeIdentifiers(path,tid))
                throw std::runtime_error("Cropped GEBCO identifiers lost alignment");
            std::unique_ptr<GDALDataset, decltype(&GDALClose)> raster(
                static_cast<GDALDataset*>(GDALOpen(path.string().c_str(),GA_ReadOnly)), GDALClose);
            int sample{};
            if (!raster || raster->GetRasterBand(1)->RasterIO(GF_Read,0,0,1,1,&sample,1,1,GDT_Int32,0,0)!=CE_None ||
                sample != -1000 + int(std::lround((request.bounds.west+request.bounds.north)*240))%500)
                throw std::runtime_error("GEBCO crop changed an elevation");
        }
        if (transfers-start != 2) throw std::runtime_error("Did not reuse both GEBCO products");
    }
}

void testGdalCancellationDiagnostics() {
    std::vector<CPLErrorNum> seen;
    const CPLErrorHandlerPusher capture([](CPLErr, CPLErrorNum code, const char*) {
        static_cast<std::vector<CPLErrorNum>*>(CPLGetErrorHandlerUserData())->push_back(code);
    }, &seen);
    std::stop_source operation;
    {
        const chart::GdalCancellationScope scope(operation.get_token());
        CPLError(CE_Failure, CPLE_UserInterrupt, "Unexpected interruption");
        operation.request_stop();
        CPLError(CE_Failure, CPLE_UserInterrupt, "User terminated");
        CPLError(CE_Failure, CPLE_HttpResponse, "HTTP 502");
    }
    CPLError(CE_Failure, CPLE_UserInterrupt, "Outside cancellation scope");
    CPLErrorReset();
    if (seen != std::vector<CPLErrorNum>{CPLE_UserInterrupt, CPLE_HttpResponse, CPLE_UserInterrupt}) {
        throw std::runtime_error("GDAL must only suppress interruptions from intentionally cancelled work");
    }
}

void testPackReliefPlanning() {
    const chart::Bounds east{179.5,51.0,180.0,51.5}, west{-180.0,51.0,-179.5,51.5};
    const chart::Bounds coast{-74,40,-71,43};
    const auto single = chart::planPackRelief(std::array{coast});
    const auto repeated = chart::planPackRelief(std::array{coast,coast});
    if (single.windows<=1 || !single.unique || repeated.requests!=2*single.requests ||
        repeated.unique!=single.unique || repeated.tiles!=single.tiles)
        throw std::runtime_error("Capped relief windows must split and share provider requests");
    const auto left = chart::planPackRelief(std::array{east});
    const auto right = chart::planPackRelief(std::array{west});
    const auto both = chart::planPackRelief(std::array{west,east,east});
    for (std::size_t i=0; i<both.tiles.size(); ++i) {
        std::vector<chart::ReliefTile> expected;
        std::ranges::set_union(left.tiles[i],right.tiles[i],std::back_inserter(expected));
        if (expected!=both.tiles[i]) throw std::runtime_error("Lost or duplicate date line terrain");
    }

    constexpr auto gebco = static_cast<std::size_t>(chart::ReliefProvider::gebco);
    constexpr auto land = static_cast<std::size_t>(chart::ReliefProvider::copernicus30);
    auto small = single;
    if (!chart::splitPackGebco(small, 4).empty() || small.tiles != single.tiles)
        throw std::runtime_error("A small plan must stay in one process");
    chart::PackReliefPlan large;
    for (int y = 300; y < 500; ++y)
        for (int x = 200; x < 450; ++x) large.tiles[gebco].push_back({10, x, y});
    large.tiles[land] = {{11, 5, 6}};
    const auto wanted = large.tiles[gebco];
    const auto shares = chart::splitPackGebco(large, 4);
    if (shares.size() != 3 || !large.tiles[gebco].empty() || large.tiles[land].size() != 1)
        throw std::runtime_error("A large plan must move its GEBCO tiles to other processes");
    std::vector<chart::ReliefTile> joined;
    std::set<std::pair<int, int>> blocks;
    for (const auto& share : shares) {
        std::set<std::pair<int, int>> own;
        for (const auto tile : share.tiles[gebco]) own.emplace(tile.x / 16, tile.y / 16);
        for (const auto block : own)
            if (!blocks.insert(block).second) throw std::runtime_error("Two processes share a GEBCO window");
        if (share.tiles[gebco].size() < 8192) throw std::runtime_error("A GEBCO share is too small");
        joined.insert(joined.end(), share.tiles[gebco].begin(), share.tiles[gebco].end());
    }
    std::ranges::sort(joined);
    if (!std::ranges::is_permutation(joined, wanted)) throw std::runtime_error("Lost or duplicate GEBCO tiles");
}

void testWorldwideReliefProviderSelection(const std::filesystem::path& cache) {
    const auto index = [](chart::ReliefProvider provider) { return static_cast<std::size_t>(provider); };
    const auto defaults = chart::defaultReliefProviders();
    if (!defaults[index(chart::ReliefProvider::gebco)] || defaults[index(chart::ReliefProvider::etopo)]) {
        throw std::runtime_error("Global relief providers should not download duplicate defaults");
    }
    if (!defaults[index(chart::ReliefProvider::noaaCrm)] || defaults[index(chart::ReliefProvider::usgs)] ||
        defaults[index(chart::ReliefProvider::bluetopo)]) {
        throw std::runtime_error("Coastal views should acquire NOAA CRM without raw-only USGS and BlueTopo requests");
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

void testEmptyCopernicusCrop(const std::filesystem::path& cache) {
    using namespace chart::relief_loader_detail;
    std::filesystem::create_directories(cache);
    const auto path = cache / "crop.tif";
    const auto bounds = chart::reliefTileBounds({11, 927, 845});
    const auto read = [&](Source source) {
        return readableRawGrid(path, source, false, std::filesystem::file_size(path), false, {});
    };
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    writeElevationFixture(path, bounds, [=](double, double) { return nan; }, nan);
    for (auto source : {Source::copernicus30, Source::copernicus90}) {
        const auto empty = read(source);
        if (!empty || !empty->empty) throw std::runtime_error("Empty Copernicus crop rejected");
    }
    if (read(Source::mapzen)) throw std::runtime_error("Unexpected empty raster accepted");
    writeElevationFixture(path, bounds, [=](double x, double) { return x < bounds.center().x ? nan : 0.0f; }, nan);
    const auto coast = read(Source::copernicus30);
    if (!coast || coast->empty) throw std::runtime_error("Valid sea-level samples lost");
    writeElevationFixture(path, bounds, [=](double, double) { return nan; });
    if (read(Source::copernicus30)) throw std::runtime_error("Undeclared NaN accepted");
    writeElevationFixture(path, bounds, [](double, double) { return std::numeric_limits<float>::infinity(); }, nan);
    if (read(Source::copernicus90)) throw std::runtime_error("Invalid infinity accepted");
    std::filesystem::resize_file(path, 3);
    if (read(Source::copernicus90)) throw std::runtime_error("Truncated crop accepted");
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
        if (argc != 1) {
            std::cerr << "Usage: relief-tests [--write-boston-dem CACHE_DIR | --write-cached-relief CACHE_DIR]\n";
            return 2;
        }
        auto temporary = (std::filesystem::temp_directory_path() / "chart-relief-test-XXXXXX").string();
        if (!mkdtemp(temporary.data())) throw std::runtime_error("Cannot create relief test cache");
        cache = temporary;
        testRawReliefDownload(cache / "raw-download");
        testAuxiliaryReliefTransport(cache / "raw-auxiliary");
        testGdalCancellationDiagnostics();
        testPackReliefPlanning();
        testNativeGebco(cache / "native-gebco");
        testPackGebco(cache / "pack-gebco");
        testWorldwideReliefProviderSelection(cache / "raw-worldwide");
        testGebcoTypeIdentifiers(cache / "gebco-types");
        testReliefCacheVerification(cache / "verify-cache");
        testEmptyCopernicusCrop(cache / "empty-crop");
        testCopernicusFallbackCoverage(cache / "copernicus-fallback");
        testTileSelection();
        testPacificReliefFootprint(cache);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    if (!cache.empty()) std::filesystem::remove_all(cache);
    return result;
}
