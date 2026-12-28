/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/ibcao_relief.hpp"
#include "relief/ibcao_range.hpp"
#include "relief/relief_providers.hpp"
#include "util/gdal_registration.hpp"
#include "util/gdal_write.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <ranges>
#include <stdexcept>
#include <vector>

#include <cpl_string.h>
#include <unistd.h>

namespace {

namespace fs = std::filesystem;
using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void multipartRangesMustMatchBeforeCopying() {
    using chart::ibcao_detail::range_detail::copyRows;
    const std::array ranges{std::string("20-21"), std::string("32-33")};
    constexpr std::string_view contentType = "multipart/byteranges; boundary=window";
    constexpr std::string_view body = "--window\r\ncontent-range: bytes 20-21/40\r\n\r\nab\r\n"
                                      "--window\r\nContent-Range: bytes 32-33/40\r\n\r\ncd\r\n--window--\r\n";
    std::array<char, 4> output{};
    check(copyRows(body, contentType, ranges, 40, 2, output.data(), {}) &&
          output == std::array{'a', 'b', 'c', 'd'}, "IBCAO multipart rows were not assembled in order");
    output.fill(0);
    auto wrongRange = std::string(body);
    wrongRange.replace(wrongRange.find("32-33"), 5, "30-31");
    check(!copyRows(wrongRange, contentType, ranges, 40, 2, output.data(), {}) &&
          !copyRows(body.substr(0, body.size() - 4), contentType, ranges, 40, 2, output.data(), {}) &&
          output == std::array<char, 4>{}, "IBCAO accepted a shifted or incomplete multipart response");
    std::stop_source cancelled;
    cancelled.request_stop();
    check(!copyRows(body, contentType, ranges, 40, 2, output.data(), cancelled.get_token()),
          "IBCAO accepted data after its request was cancelled");
}

class Fixture {
public:
    Fixture() {
        auto path = (fs::temp_directory_path() / "chart_api-ibcao-test-XXXXXX").string();
        const auto* created = mkdtemp(path.data());
        if (!created) throw std::runtime_error("Cannot stage IBCAO test files");
        directory = created;
    }
    ~Fixture() {
        std::error_code ignored;
        fs::remove_all(directory, ignored);
    }
    fs::path directory;
};

void writeStripFixture(const fs::path& path, int size, double west, double north, GDALDataType type,
                       int x, int y, std::initializer_list<float> samples, const OGRSpatialReference& polar) {
    fs::create_directories(path.parent_path());
    CPLStringList options;
    options.SetNameValue("BLOCKYSIZE", "1");
    options.SetNameValue("SPARSE_OK", "YES");
    auto* driver = GetGDALDriverManager()->GetDriverByName("GTiff");
    const auto width = static_cast<int>(samples.size());
    Dataset output(driver->Create(path.c_str(), size, size, 1, type, options.List()), &GDALClose);
    std::array transform{west, 100., 0., north, 0., -100.};
    std::vector<float> row(samples);
    check(output && output->SetSpatialRef(&polar) == CE_None && output->SetGeoTransform(transform.data()) == CE_None &&
          output->GetRasterBand(1)->RasterIO(GF_Write, x, y, width, 1, row.data(), width, 1, GDT_Float32,
                                             0, 0, nullptr) == CE_None && chart::finalizeGdalWrite(output),
          "Cannot create IBCAO strip fixture");
}

void measuredCropAcrossNativeTileEdge() {
    chart::registerGdalDrivers();
    Fixture fixture;
    OGRSpatialReference polar, geographic;
    check(polar.importFromEPSG(3996) == OGRERR_NONE && geographic.importFromEPSG(4326) == OGRERR_NONE,
          "Cannot read test coordinates");
    polar.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    geographic.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    const std::unique_ptr<OGRCoordinateTransformation, decltype(&OCTDestroyCoordinateTransformation)> inverse(
        OGRCreateCoordinateTransformation(&polar, &geographic), OCTDestroyCoordinateTransformation);
    double lon = 0, lat = -1'300'000.;
    check(inverse && inverse->Transform(1, &lon, &lat), "Cannot locate native tile seam");
    const chart::Bounds bounds{lon - 0.03, lat - 0.01, lon + 0.03, lat + 0.01};
    const auto& root = fixture.directory;
    const auto types = root / "100mx100m_data_type_identifier_grid/ibcao_v5_2_2026_tid_100m.tiff";
    const auto depth = root / "no_greenland_ice_sheet_elevation_data/100mx100m_grid_cell_spacing/16_tiles";
    writeStripFixture(types, 58'200, -2'910'000., 2'910'000., GDT_Byte, 29'098, 42'100,
                      {11, 16, 17, 41, 100, 10}, polar);
    writeStripFixture(depth / "ibcao_v5_2_2026_depth_part_1_1.tiff", 14'550, -1'455'000., 0., GDT_Float32,
                      14'548, 13'000, {-175, -20}, polar);
    writeStripFixture(depth / "ibcao_v5_2_2026_depth_part_2_1.tiff", 14'550, 0., 0., GDT_Float32,
                      0, 13'000, {-200, -65, -1, 10}, polar);

    const auto crop = root / "crop.tif";
    const auto source = root.string() + '/';
    check(chart::ibcao_detail::writeSurveyWindow(bounds, crop, {}, source), "IBCAO crop did not cross the tile seam");
    const Dataset output(static_cast<GDALDataset*>(GDALOpen(crop.c_str(), GA_ReadOnly)), &GDALClose);
    check(output != nullptr, "IBCAO crop is unreadable");
    std::array<double, 6> transform{};
    check(output->GetGeoTransform(transform.data()) == CE_None && transform[1] == 100 && transform[5] == -100 &&
          polar.IsSame(output->GetSpatialRef()), "IBCAO crop lost native polar alignment");
    const auto width = output->GetRasterXSize(), height = output->GetRasterYSize();
    std::vector<float> samples(static_cast<std::size_t>(width) * height);
    check(output->GetRasterBand(1)->RasterIO(GF_Read, 0, 0, width, height, samples.data(), width, height,
                                             GDT_Float32, 0, 0, nullptr) == CE_None, "IBCAO crop read failed");
    const auto x = static_cast<std::size_t>((-200. - transform[0]) / 100.);
    const auto y = static_cast<std::size_t>((transform[3] + 1'300'000.) / 100.);
    check(x + 5 < static_cast<std::size_t>(width) && y < static_cast<std::size_t>(height),
          "IBCAO crop does not include the test soundings");
    check(samples[y * width + x] == -175 && samples[y * width + x + 2] == -200 &&
          std::ranges::count_if(samples, [](float sample) { return std::isfinite(sample); }) == 2,
          "IBCAO did not preserve measured depths and mask optical, inferred, unknown and dry cells");

    const auto empty = root / "empty.tif";
    check(!chart::ibcao_detail::writeSurveyWindow({-0.01, lat + 0.03, 0.01, lat + 0.04}, empty, {}, source) &&
          !fs::exists(empty), "IBCAO published a crop with no measured observations");
    std::stop_source cancelled;
    cancelled.request_stop();
    check(!chart::ibcao_detail::writeSurveyWindow(bounds, empty, cancelled.get_token(), "bad/"),
          "A cancelled IBCAO request accessed its source");
}

} // namespace

int main() {
    try {
        const auto provider = chart::findReliefProvider("ibcao");
        check(provider && !chart::reliefProviderInfo(*provider).defaultEnabled, "IBCAO must be opt-in");
        check(!chart::ibcaoMayCover({0, 50, 1, 63.99}), "IBCAO requested a temperate crop");
        multipartRangesMustMatchBeforeCopying();
        measuredCropAcrossNativeTileEdge();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
