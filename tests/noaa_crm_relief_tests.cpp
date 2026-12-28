/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/noaa_crm_relief.hpp"

#include <gdal_priv.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>

namespace {

using namespace chart;
namespace fs = std::filesystem;
using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;

enum class Fixture { good, empty, wrongAxis, wrongCount, truncated };

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void word(std::ofstream& output, std::uint32_t value) {
    for (int shift : {24, 16, 8, 0}) output.put(static_cast<char>((value >> shift) & 255));
}

void counter(std::ofstream& output, std::uint32_t count) {
    word(output, count);
    word(output, count);
}

void coordinate(std::ofstream& output, double value) {
    const auto bits = std::bit_cast<std::uint64_t>(value);
    word(output, static_cast<std::uint32_t>(bits >> 32));
    word(output, static_cast<std::uint32_t>(bits));
}

void fixture(std::string_view url, const fs::path& response, Fixture kind) {
    const auto pos = url.find("?z");
    const auto product = url.rfind("crm_vol");
    check(product != url.npos && pos != url.npos, "Unexpected NOAA endpoint");
    constexpr std::string_view suffix = ".nc.dods";
    check(url.substr(0, pos).ends_with(suffix), "Unexpected NOAA CRM response format");
    const auto name = std::string(url.substr(product, pos - product - suffix.size()));
    const auto query = std::string(url.substr(pos));
    int south, north, west, east, strideY, strideX;
    check(std::sscanf(query.c_str(), "?z%%5B%d:%d:%d%%5D%%5B%d:%d:%d%%5D",
                      &south, &strideY, &north, &west, &strideX, &east) == 6,
          "Unexpected NOAA CRM constrained request");
    const int height = 1 + (north - south) / strideY;
    const int width = 1 + (east - west) / strideX;
    double latitude = 37., longitude = -127.;
    float depth = -125;
    if (name == "crm_vol1_2023") {
        latitude = 39.;
        longitude = -77.;
    } else if (name == "crm_vol8_2025") {
        latitude = 44.;
        depth = -250;
    } else if (name == "crm_vol9_2023") {
        latitude = 17.;
        longitude = -68.;
    }
    std::ofstream output(response, std::ios::binary);
    output << "Dataset { Grid { ARRAY: Float32 z[lat = " << height << "][lon = " << width
           << "]; MAPS: Float64 lat[lat = " << height << "]; Float64 lon[lon = " << width
           << "]; } z; } crm/cudem/" << name << ".nc;\n\nData:\n";
    counter(output, static_cast<std::uint32_t>(width * height + (kind == Fixture::wrongCount ? 1 : 0)));
    for (int i = 0; i < width * height; ++i) {
        word(output, std::bit_cast<std::uint32_t>(kind == Fixture::empty || i == 0 ? -99999.F : depth));
    }
    counter(output, height);
    for (int i = 0; i < height; ++i) coordinate(output, latitude + (south + i * strideY + 0.5) / 3600.);
    counter(output, width);
    for (int i = 0; i < width - (kind == Fixture::truncated ? 1 : 0); ++i) {
        coordinate(output, longitude + (west + i * strideX + 0.5) / 3600. +
                   (kind == Fixture::wrongAxis ? 0.01 : 0.));
    }
    check(static_cast<bool>(output), "Cannot write NOAA CRM test response");
}

Dataset openCrop(const fs::path& file) {
    Dataset result(static_cast<GDALDataset*>(GDALOpen(file.c_str(), GA_ReadOnly)), &GDALClose);
    check(static_cast<bool>(result), "NOAA CRM adapter did not write a readable raster");
    return result;
}

void coversNortheastHarbors(const fs::path& directory) {
    const Bounds boston{-71.03, 42.30, -70.94, 42.36};
    check(noaaCrmMayCover(boston) && noaaCrmMayCover({-74.07, 40.55, -73.99, 40.62}) &&
          noaaCrmMayCover({-68.24, 44.36, -68.16, 44.42}) && noaaCrmMayCover({-74.02, 41.36, -73.92, 41.44}) &&
          !noaaCrmMayCover({-71., 46., -70., 46.1}), "Incorrect Northeast CRM coverage");
    const auto file = directory / "boston.tif";
    check(noaa_crm_detail::downloadCrop(boston, file, {}, [](std::string_view url, const auto& response, auto) {
        check(url.find("/crm_vol1_2023.nc.dods?z") != url.npos, "Wrong NOAA volume for Boston");
        fixture(url, response, Fixture::good);
    }), "Missing Boston CRM crop");
    auto raster = openCrop(file);
    const auto* datum = raster->GetMetadataItem("VERTICAL_DATUM");
    check(datum && std::string_view(datum) == "EGM2008", "Wrong Northeast CRM datum");
    double transform[6]{};
    check(raster->GetGeoTransform(transform) == CE_None && transform[0] <= boston.west &&
          transform[0] + transform[1] * raster->GetRasterXSize() >= boston.east &&
          transform[3] >= boston.north && transform[3] + transform[5] * raster->GetRasterYSize() <= boston.south,
          "Northeast CRM crop missed part of Boston Harbor");
}

void testPackArchive(const fs::path& directory) {
    auto* driver = GetGDALDriverManager()->GetDriverByName("GTiff");
    check(driver, "Missing GeoTIFF driver");
    // Only the sampled area has physical blocks in this fixture.
    const char* options[]{"TILED=YES", "SPARSE_OK=YES", "COMPRESS=DEFLATE", nullptr};
    const auto archive = directory / "crm_vol1_2023.tif";
    Dataset input(driver->Create(archive.c_str(),43200,25200,1,GDT_Float32,
                                 const_cast<char**>(options)),GDALClose);
    OGRSpatialReference ref;
    double transform[]{-77.,1./3600,0.,46.,0.,-1./3600};
    check(input && ref.importFromEPSG(4326)==OGRERR_NONE && input->SetSpatialRef(&ref)==CE_None &&
          input->SetGeoTransform(transform)==CE_None, "Cannot create CRM archive");
    auto* band = input->GetRasterBand(1);
    std::vector<float> data(512 * 512);
    for (int y=0; y<512; ++y) for (int x=0; x<512; ++x)
        data[y*512+x] = float(y-x);
    check(band->SetNoDataValue(-99999)==CE_None &&
          band->RasterIO(GF_Write,21400,14200,512,512,data.data(),512,512,GDT_Float32,0,0,nullptr)==CE_None,
          "Cannot write CRM archive");
    input.reset();
    const auto out = directory / "pack.tif";
    const Bounds window{-71.,42.,-70.93,42.04};
    check(noaa_crm_detail::packCrop(window,out,{},directory), "Missing pack archive crop");
    auto result = openCrop(out);
    check(result->GetGeoTransform(transform)==CE_None,"Missing CRM grid");
    const int width=result->GetRasterXSize(),height=result->GetRasterYSize();
    std::vector<float> samples(width*height);
    check(result->GetRasterBand(1)->RasterIO(GF_Read,0,0,width,height,samples.data(),width,height,
                                              GDT_Float32,0,0,nullptr)==CE_None,"Cannot read CRM crop");
    for (int y=0; y<height; ++y) for (int x=0; x<width; ++x) {
        const int column=std::lround((77+transform[0]+(x+.5)*transform[1])*3600-.5)-21400;
        const int row=std::lround((46-transform[3]-(y+.5)*transform[5])*3600-.5)-14200;
        check(samples[y*width+x]==float(row-column),"Changed CRM sample or coordinate");
    }
}

void validatesAndJoinsMainlandVolumes(const fs::path& directory) {
    const Bounds bounds{-124.58, 43.998, -124.576, 44.002};
    const auto file = directory / "mainland.tif";
    int requests = 0;
    check(noaa_crm_detail::downloadCrop(bounds, file, {}, [&](auto url, const auto& response, auto) {
        ++requests;
        fixture(url, response, Fixture::good);
    }), "NOAA CRM overlapping regional crop is missing");
    check(requests == 2, "NOAA CRM did not fetch the adjacent Pacific volumes");
    auto raster = openCrop(file);
    const auto* datum = raster->GetMetadataItem("VERTICAL_DATUM");
    check(datum && std::string_view(datum) == "EGM2008", "Wrong NOAA CRM mainland datum");
    const auto width = raster->GetRasterXSize(), height = raster->GetRasterYSize();
    std::vector<float> elevations(static_cast<std::size_t>(width) * height);
    check(raster->GetRasterBand(1)->RasterIO(GF_Read, 0, 0, width, height, elevations.data(),
                                           width, height, GDT_Float32, 0, 0, nullptr) == CE_None,
          "Cannot read NOAA CRM output fixture");
    check(elevations.front() == -250 && elevations.back() == -125,
          "NOAA CRM misplaced a depth while joining south-to-north source rows");
    check(std::ranges::any_of(elevations, [](float z) { return std::isnan(z); }),
          "NOAA CRM source NoData was treated as real elevation");
}

void clipsIslandCoverageAndChecksResponse(const fs::path& directory) {
    const Bounds boundary{-68.05, 17.0001, -67.999, 17.001};
    const auto destination = directory / "island.tif";
    check(noaaCrmMayCover(boundary) && !noaaCrmMayCover({-68.05,17,-68.00001,18}),
          "NOAA CRM provider selection ignored the published island edge");
    check(noaaCrmMayCover({179., 18., 209., 23.}) && !noaaCrmMayCover({179., 30., 209., 34.}),
          "NOAA CRM failed to resolve a world-wrapped Hawaii planning extent");
    const auto attempt = [&](Fixture kind) {
        return noaa_crm_detail::downloadCrop(boundary, destination, {}, [&](auto url, const auto& response, auto) {
            fixture(url, response, kind);
        });
    };
    for (const auto kind : {Fixture::wrongAxis, Fixture::wrongCount, Fixture::truncated}) {
        bool failed = false;
        try { (void)attempt(kind); } catch (const std::runtime_error&) { failed = true; }
        check(failed && !fs::exists(destination), "Invalid NOAA CRM response was accepted");
    }
    check(!attempt(Fixture::empty) && !fs::exists(destination), "NoData-only NOAA CRM crop was published");
    check(attempt(Fixture::good), "Valid NOAA CRM coastal crop was rejected");
    auto raster = openCrop(destination);
    const auto* datum = raster->GetMetadataItem("VERTICAL_DATUM");
    check(datum && std::string_view(datum) == "NOAA_CRM_PUERTO_RICO_MSL", "Wrong NOAA CRM island datum");
    double transform[6]{};
    check(raster->GetGeoTransform(transform) == CE_None && std::abs(transform[0] + 68.) < 1e-8,
          "NOAA CRM did not clip its padded crop to the island grid edge");
}

} // namespace

int main() {
    const auto directory = fs::temp_directory_path() / ("chart_api-noaa-crm-tests-" + std::to_string(getpid()));
    try {
        fs::create_directories(directory);
        coversNortheastHarbors(directory);
        testPackArchive(directory);
        validatesAndJoinsMainlandVolumes(directory);
        clipsIslandCoverageAndChecksResponse(directory);
        fs::remove_all(directory);
    } catch (const std::exception& error) {
        fs::remove_all(directory);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
