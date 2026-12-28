/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/auxiliary_relief.hpp"
#include "util/gdal_registration.hpp"

#include <cpl_string.h>
#include <gdal_priv.h>
#include <ogr_spatialref.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace chart;
namespace fs = std::filesystem;
using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class Workspace {
public:
    Workspace() {
        auto name = (fs::temp_directory_path() / "chart_api-auxiliary-relief-XXXXXX").string();
        if (!::mkdtemp(name.data())) throw std::runtime_error("Cannot create the terrain fixture directory");
        path = name;
    }

    ~Workspace() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }

    fs::path path;
};

void georeference(GDALDataset& data, int epsg, double (&affine)[6]) {
    OGRSpatialReference reference;
    check(reference.importFromEPSG(epsg) == OGRERR_NONE, "Cannot load the fixture coordinate system");
    reference.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    check(data.SetSpatialRef(&reference) == CE_None &&
          data.SetGeoTransform(affine) == CE_None, "Cannot set fixture coordinate system");
}

void writeMapzen(const fs::path& path, int z, int x, int y, int elevation) {
    constexpr int side = 512;
    const auto span = worldWidth / (1 << z);
    const auto step = span / side;
    double affine[] = {span * x - worldWidth / 2, step, 0, worldWidth / 2 - span * y, 0, -step};
    auto* tiff = GetGDALDriverManager()->GetDriverByName("GTiff");
    check(tiff != nullptr, "GeoTIFF fixture driver is unavailable");
    Dataset data(tiff->Create(path.c_str(), side, side, 1, GDT_Int16, nullptr), GDALClose);
    check(data != nullptr, "Cannot create a Mapzen fixture tile");
    georeference(*data, 3857, affine);
    check(data->GetRasterBand(1)->SetNoDataValue(-32768) == CE_None &&
          data->GetRasterBand(1)->Fill(elevation) == CE_None, "Cannot write Mapzen fixture elevations");
}

void writeSrtm(const fs::path& path, double west, double south) {
    constexpr int side = 1201;
    constexpr auto step = 1.0 / (side - 1);
    auto* tiff = GetGDALDriverManager()->GetDriverByName("GTiff");
    auto* jp2 = GetGDALDriverManager()->GetDriverByName("JP2OpenJPEG");
    check(tiff && jp2, "JPEG2000 fixture requires GDAL's TIFF and OpenJPEG drivers");
    const auto source = path.string() + "-source.tif";
    Dataset pixels(tiff->Create(source.c_str(), side, side, 1, GDT_Int16, nullptr), GDALClose);
    check(pixels != nullptr, "Cannot allocate SRTM fixture elevations");
    double affine[] = {west - step / 2, step, 0, south + 1 + step / 2, 0, -step};
    georeference(*pixels, 4326, affine);
    check(pixels->GetRasterBand(1)->Fill(75) == CE_None, "Cannot write SRTM fixture elevations");
    pixels.reset();
    pixels.reset(static_cast<GDALDataset*>(GDALOpen(source.c_str(), GA_ReadOnly)));
    check(pixels != nullptr, "Cannot reopen the SRTM fixture source");
    CPLStringList options;
    options.AddString("REVERSIBLE=YES");
    options.AddString("QUALITY=100");
    Dataset data(jp2->CreateCopy(path.c_str(), pixels.get(), true, options.List(), nullptr, nullptr), GDALClose);
    check(data != nullptr, "Cannot create a SRTM fixture tile");
    data.reset();
    pixels.reset();
    fs::remove(source);
}

Dataset readOutput(const fs::path& path) {
    Dataset data(static_cast<GDALDataset*>(GDALOpen(path.c_str(), GA_ReadOnly)), GDALClose);
    check(data && data->GetRasterCount() == 1 && data->GetRasterBand(1)->GetRasterDataType() == GDT_Float32,
          "Expected a single-band Float32 elevation crop");
    check(std::string_view(data->GetRasterBand(1)->GetUnitType()) == "m", "Crop did not store its elevation units");
    return data;
}

std::vector<float> values(GDALDataset& data) {
    const auto width = data.GetRasterXSize();
    const auto height = data.GetRasterYSize();
    std::vector<float> output(static_cast<std::size_t>(width) * height);
    check(width <= 256 && height <= 256 && data.GetRasterBand(1)->RasterIO(GF_Read, 0, 0, width, height,
          output.data(), width, height, GDT_Float32, 0, 0, nullptr) == CE_None, "Cannot read the bounded elevation crop");
    return output;
}

void testMapzen(const fs::path& output) {
    unsigned requests = 0;
    const auto fetch = [&](std::string_view url, const fs::path& path, std::stop_token) {
        ++requests;
        constexpr std::string_view prefix = "https://s3.amazonaws.com/elevation-tiles-prod/geotiff/";
        check(url.starts_with(prefix), "Got a non-native Mapzen URL");
        int z{}, x{}, y{};
        const auto coords = std::string(url.substr(prefix.size()));
        check(std::sscanf(coords.c_str(), "%d/%d/%d", &z, &x, &y) == 3 && z == 3 && x >= 3 && x <= 4 &&
              y >= 3 && y <= 4, "Mapzen crop selected a nonintersecting XYZ tile");
        if (x == 3 && y == 3) return false;
        writeMapzen(path, z, x, y, x == 3 ? -4000 : 100);
        return true;
    };
    check(downloadMapzenRelief({-2, -2, 2, 2}, 4, output, {}, fetch) && requests == 4,
          "Expected a bounded four-tile Mapzen crop");
    const auto data = readOutput(output);
    check(data->GetSpatialRef() && data->GetSpatialRef()->IsProjected(), "Mapzen crop lost its native projection");
    const auto samples = values(*data);
    bool land = false, seabed = false, missing = false;
    for (float sample : samples) {
        land |= sample == 100;
        seabed |= sample == -4000;
        missing |= std::isnan(sample);
    }
    check(land && seabed && missing, "Mapzen crop lost signed terrain or filled an absent tile with invented elevations");
}

void testMapzenFallback(const fs::path& output, const fs::path& cancelled) {
    unsigned requests = 0;
    constexpr Bounds point{-74.0062, 40.7126, -74.0058, 40.713};
    const auto fetch = [&](std::string_view url, const fs::path& path, std::stop_token) {
        ++requests;
        if (url.ends_with("/14/4823/6160.tif")) return false;
        check(url.ends_with("/7/37/48.tif"), "Mapzen fallback requested an unexpected coverage tile");
        writeMapzen(path, 7, 37, 48, 20);
        return true;
    };
    check(downloadMapzenRelief(point, 17, output, {}, fetch) && requests == 2,
          "An absent fine Mapzen tile did not fall back to the coarse tile");
    const auto data = readOutput(output);
    check(data->GetRasterXSize() == 1 && data->GetRasterYSize() == 1,
          "Mapzen fallback upsampled the coarse source");

    std::stop_source stop;
    const auto cancel = [&](std::string_view, const fs::path&, std::stop_token) { stop.request_stop(); return false; };
    check(!downloadMapzenRelief(point, 17, cancelled, stop.get_token(), cancel) && !fs::exists(cancelled),
          "Cancellation published an incomplete Mapzen crop");
}

void testSrtm(const fs::path& output, const fs::path& absent) {
    std::vector<std::string> requests;
    const auto fetch = [&](std::string_view url, const fs::path& path, std::stop_token) {
        requests.emplace_back(url);
        if (url.ends_with("/earth_relief_03s_g/S35E151.SRTMGL3.jp2")) return false;
        check(url.ends_with("/earth_relief_03s_g/S35E150.SRTMGL3.jp2"), "SRTM selected a nonintersecting granule");
        writeSrtm(path, 150, -35);
        return true;
    };
    check(downloadSrtmRelief({150.98, -34.04, 151.02, -34.02}, 10, output, {}, fetch) && requests.size() == 2,
          "Expected a two-granule SRTM crop");
    const auto data = readOutput(output);
    const auto* datum = data->GetMetadataItem("RELIEF_VERTICAL_DATUM");
    check(datum && std::string_view(datum) == "EGM96", "SRTM crop did not preserve its vertical reference");
    const auto samples = values(*data);
    check(std::ranges::find(samples, 75.0F) != samples.end() && std::ranges::any_of(samples, [](float sample) {
        return std::isnan(sample);
    }), "SRTM crop filled a missing granule or changed the native elevation");

    requests.clear();
    check(!downloadSrtmRelief({13, 62, 13.2, 62.2}, 11, absent, {}, fetch) && requests.empty() && !fs::exists(absent),
          "SRTM requested data beyond its latitude coverage");
    const auto missing = [&](std::string_view url, const fs::path&, std::stop_token) {
        check(url.ends_with("/earth_relief_01s_g/S35E150.SRTMGL1.jp2"), "SRTM detail did not use the 1 arc-second tile");
        return false;
    };
    check(!downloadSrtmRelief({150.98, -34.04, 150.99, -34.02}, 11, absent, {}, missing) && !fs::exists(absent),
          "The absent 1 arc-second granule published a file");
}

void writeNasadem(const fs::path& path, bool displaced) {
    constexpr int side = 3601;
    constexpr double step = 1.0 / (side - 1);
    auto* tiff = GetGDALDriverManager()->GetDriverByName("GTiff");
    CPLStringList options;
    options.AddString("TILED=YES");
    options.AddString("SPARSE_OK=YES");
    Dataset data(tiff->Create(path.c_str(), side, side, 1, GDT_Int16, options.List()), GDALClose);
    check(data != nullptr, "Cannot create a NASADEM fixture raster");
    double affine[] = {-75 - step / 2 + (displaced ? step : 0), step, 0, 41 + step / 2, 0, -step};
    georeference(*data, 4326, affine);
    check(data->SetMetadataItem("AREA_OR_POINT", "Point") == CE_None, "Cannot mark the NASADEM grid registration");
    auto* band = data->GetRasterBand(1);
    check(band->SetNoDataValue(-32768) == CE_None, "Cannot mark the NASADEM NoData sentinel");
    constexpr int width = 100, height = 36;
    std::vector<short> strip(width * height);
    std::ranges::fill(std::span(strip).last(width * height / 2), -12);
    check(band->RasterIO(GF_Write, 3500, 1782, width, height, strip.data(), width, height, GDT_Int16, 0, 0, nullptr) ==
          CE_None, "Cannot write signed NASADEM fixture heights");
}

void testNasadem(const fs::path& output, const fs::path& absent) {
    constexpr std::string_view root = "https://opentopography.s3.sdsc.edu/raster/NASADEM/NASADEM_be/";
    constexpr Bounds crop{-74.035, 40.495, -73.978, 40.505};
    unsigned requests = 0;
    bool displaced = false;
    const auto fetch = [&](std::string_view url, const fs::path& path, std::stop_token) {
        ++requests;
        check(url.starts_with(root), "Expected the OpenTopography NASADEM public bucket");
        const auto name = url.substr(root.size());
        if (name == "NASADEM_HGT_n40w074.tif") return false;
        check(name == "NASADEM_HGT_n40w075.tif", "NASADEM requested a nonintersecting COG");
        writeNasadem(path, displaced);
        return true;
    };
    check(downloadNasademRelief(crop, output, {}, fetch) && requests == 2,
          "Expected a bounded NASADEM crop spanning two granules");
    auto data = readOutput(output);
    const auto* datum = data->GetMetadataItem("RELIEF_VERTICAL_DATUM");
    const auto* attribution = data->GetMetadataItem("RELIEF_ATTRIBUTION");
    check(datum && std::string_view(datum) == "EGM96" && attribution &&
          std::string_view(attribution).find("OpenTopography (doi:10.5069/G93T9FD9)") != std::string_view::npos,
          "NASADEM crop lost source attribution or its vertical reference");
    const auto samples = values(*data);
    const auto width = data->GetRasterXSize();
    check(width <= (crop.east - crop.west) * 3600 && data->GetRasterYSize() <= (crop.north - crop.south) * 3600 + 1e-7,
          "NASADEM crop exceeds its native resolution");
    for (int row = 0; row < data->GetRasterYSize(); ++row) {
        check(std::isnan(samples[row * width]) && std::isnan(samples[(row + 1) * width - 1]),
              "NASADEM crop filled a NoData sample or an absent neighbour");
    }
    check(std::ranges::find(samples, 0.0F) != samples.end() && std::ranges::find(samples, -12.0F) != samples.end(),
          "NASADEM discarded valid zero or negative elevations");
    data.reset();

    requests = 0;
    check(!downloadNasademRelief({0, 61, 1, 62}, absent, {}, fetch) && requests == 0 && !fs::exists(absent),
          "NASADEM requested a granule outside its latitude coverage");
    std::stop_source stop;
    const auto cancel = [&](std::string_view, const fs::path&, std::stop_token) {
        ++requests;
        stop.request_stop();
        return false;
    };
    check(!downloadNasademRelief(crop, absent, stop.get_token(), cancel) && requests == 1 && !fs::exists(absent),
          "Cancellation published an incomplete NASADEM crop or attempted another request");

    displaced = true;
    bool rejected = false;
    try {
        static_cast<void>(downloadNasademRelief(crop, output, {}, fetch));
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    check(rejected && readOutput(output) != nullptr, "A misregistered NASADEM crop replaced a valid cache entry");
}

void writeAw3d30Raster(const fs::path& path, bool mask) {
    constexpr int edge = 3600;
    constexpr double spacing = 1.0 / edge;
    auto* tiff = GetGDALDriverManager()->GetDriverByName("GTiff");
    CPLStringList options;
    options.AddString("TILED=YES");
    options.AddString("SPARSE_OK=YES");
    Dataset data(tiff->Create(path.c_str(), edge, edge, 1, mask ? GDT_Byte : GDT_Int16, options.List()), GDALClose);
    check(data != nullptr, "Cannot create a JAXA fixture raster");
    double affine[] = {-74, spacing, 0, 41, 0, -spacing};
    georeference(*data, 4326, affine);
    auto* band = data->GetRasterBand(1);
    if (mask) {
        std::vector<std::uint8_t> ocean(edge / 2 * edge, 3);
        check(band->RasterIO(GF_Write, 0, 0, edge / 2, edge, ocean.data(), edge / 2, edge, GDT_Byte, 0, 0, nullptr) == CE_None,
              "Cannot write the JAXA sea mask");
    } else {
        check(band->SetNoDataValue(-9999) == CE_None && band->Fill(0) == CE_None, "Cannot initialise the JAXA signed DSM");
        std::vector<short> land(edge / 2 * edge, -12);
        check(band->RasterIO(GF_Write, 0, edge / 2, edge, edge / 2, land.data(), edge, edge / 2, GDT_Int16, 0, 0, nullptr) == CE_None,
              "Cannot write the JAXA DSM elevations");
    }
}

void testAw3d30(const fs::path& output, const fs::path& absent) {
    unsigned requests = 0;
    const auto fetch = [&](std::string_view url, const fs::path& path, std::stop_token) {
        ++requests;
        check(url.find("/JAXA.EORC_ALOS.PRISM_AW3D30.v3.2_global/2021-02/3/W074.00-W073.00/") != std::string_view::npos,
              "AW3D30 selected an unexpected native longitude catalogue");
        if (url.ends_with("/N40.00-N41.00.json")) {
            std::ofstream data(path);
            data << R"({"collection":"JAXA.EORC_ALOS.PRISM_AW3D30.v3.2_global","bbox":[-74,40,-73,41],"assets":{)"
                 << R"("DSM":{"href":"./W074.00-N40.00-W073.00-N41.00-DSM.tiff"},)"
                 << R"("MSK":{"href":"./W074.00-N40.00-W073.00-N41.00-MSK.tiff"}}})";
            return data.good();
        }
        const bool mask = url.ends_with("/W074.00-N40.00-W073.00-N41.00-MSK.tiff");
        check(mask || url.ends_with("/W074.00-N40.00-W073.00-N41.00-DSM.tiff"), "Unexpected native JAXA COG href");
        writeAw3d30Raster(path, mask);
        return true;
    };
    constexpr Bounds crop{-73.502, 40.498, -73.498, 40.502};
    check(downloadAw3d30Relief(crop, output, {}, fetch) && requests == 3, "AW3D30 did not request both DSM and mask");
    const auto data = readOutput(output);
    const auto samples = values(*data);
    check(std::ranges::find(samples, -12.0F) != samples.end() && std::ranges::find(samples, 0.0F) != samples.end() &&
          std::ranges::any_of(samples, [](float sample) { return std::isnan(sample); }),
          "AW3D30 did not distinguish ocean mask from valid zero or negative land elevations");

    const auto missing = [](std::string_view url, const fs::path&, std::stop_token) {
        check(url.ends_with("/W145.00-W144.00/N01.00-N02.00.json"), "Out-of-coverage AW3D30 request tried a raster asset");
        return false;
    };
    check(!downloadAw3d30Relief({-144.9, 1.1, -144.8, 1.2}, absent, {}, missing) && !fs::exists(absent),
          "AW3D30 published an absent STAC granule");
}

} // namespace

int main() {
    try {
        registerGdalDrivers();
        const Workspace workspace;
        testMapzen(workspace.path / "mapzen.tif");
        testMapzenFallback(workspace.path / "coarse.tif", workspace.path / "cancelled.tif");
        testSrtm(workspace.path / "srtm.tif", workspace.path / "absent.tif");
        testNasadem(workspace.path / "nasadem.tif", workspace.path / "absent-nasadem.tif");
        testAw3d30(workspace.path / "aw3d30.tif", workspace.path / "absent-aw3d30.tif");
        std::cout << "Auxiliary relief tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
