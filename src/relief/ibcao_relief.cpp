/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "relief/ibcao_relief.hpp"

#include "relief/ibcao_range.hpp"
#include "util/gdal_registration.hpp"
#include "util/gdal_write.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

#include <cpl_string.h>
#include <cpl_vsi.h>

namespace chart {
namespace {

constexpr int polarEpsg = 3996;
constexpr int gridEdge = 58'200;
constexpr int tileEdge = gridEdge / 4;
constexpr int maxCropEdge = 160;
constexpr double west = -2'910'000.;
constexpr double north = 2'910'000.;
constexpr double pitch = 100.;
constexpr double coverageSouth = 64.;
constexpr float missing = std::numeric_limits<float>::quiet_NaN();
constexpr std::string_view sourceRoot = "/vsicurl/https://dap.ceda.ac.uk/bodc/gebco/ibcao/ibcao_v5.2/";
constexpr std::string_view depthFolder = "no_greenland_ice_sheet_elevation_data/100mx100m_grid_cell_spacing/16_tiles/";
constexpr std::string_view typePath = "100mx100m_data_type_identifier_grid/ibcao_v5_2_2026_tid_100m.tiff";

using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;

struct Window {
    int x, y, width, height;

    auto transform() const { return std::array{west + x * pitch, pitch, 0., north - y * pitch, 0., -pitch}; }
};

Window intersect(Window a, Window b) {
    const int x = std::max(a.x, b.x), y = std::max(a.y, b.y);
    return {x, y, std::min(a.x + a.width, b.x + b.width) - x,
                  std::min(a.y + a.height, b.y + b.height) - y};
}

class ReadConfig {
public:
    ReadConfig() : saved_(CPLGetThreadLocalConfigOptions()) {
        CPLSetThreadLocalConfigOption("GDAL_DISABLE_READDIR_ON_OPEN", "EMPTY_DIR");
        CPLSetThreadLocalConfigOption("GDAL_PAM_ENABLED", "NO");
        CPLSetThreadLocalConfigOption("GDAL_HTTP_CONNECTTIMEOUT", "6");
        CPLSetThreadLocalConfigOption("GDAL_HTTP_TIMEOUT", "12");
        CPLSetThreadLocalConfigOption("GDAL_HTTP_MAX_RETRY", "0");
    }
    ~ReadConfig() { CPLSetThreadLocalConfigOptions(saved_.List()); }

private:
    CPLStringList saved_;
};

Window cropWindow(Bounds geographic, OGRSpatialReference& polar) {
    OGRSpatialReference wgs84;
    wgs84.SetWellKnownGeogCS("WGS84");
    wgs84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    const std::unique_ptr<OGRCoordinateTransformation, decltype(&OCTDestroyCoordinateTransformation)> project(
        OGRCreateCoordinateTransformation(&wgs84, &polar), OCTDestroyCoordinateTransformation);
    Bounds bounds{};
    if (!project || !project->TransformBounds(geographic.west, geographic.south, geographic.east, geographic.north,
            &bounds.west, &bounds.south, &bounds.east, &bounds.north, 21)) {
        throw std::runtime_error("Cannot project the IBCAO crop");
    }
    const auto first = [](double index) { return static_cast<int>(std::floor(index)) - 1; };
    const auto last = [](double index) { return static_cast<int>(std::ceil(index)) + 1; };
    const int x = first((bounds.west - west) / pitch), y = first((north - bounds.north) / pitch);
    return intersect({x, y, last((bounds.east - west) / pitch) - x, last((north - bounds.south) / pitch) - y},
                     {0, 0, gridEdge, gridEdge});
}

bool isSounding(std::uint8_t code) {
    // 16 is optical bathymetry. Keep it out of the measured sounding layer.
    return (code >= 10 && code <= 15) || code == 17;
}

bool readWindow(const std::string& path, Window grid, Window crop, const OGRSpatialReference& polar,
                GDALDataType dataType, void* data, const std::filesystem::path& destination, std::stop_token stop) {
    if (stop.stop_requested()) return false;
    const char* drivers[]{"GTiff", nullptr};
    const Dataset source(static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(path).c_str(), GDAL_OF_RASTER, drivers, nullptr, nullptr)),
                         &GDALClose);
    const auto* srs = source ? source->GetSpatialRef() : nullptr;
    std::array<double, 6> affine{};
    auto* band = source && source->GetRasterCount() == 1 ? source->GetRasterBand(1) : nullptr;
    int columns = 0, rows = 0;
    if (band) band->GetBlockSize(&columns, &rows);
    if (!band || !srs || !polar.IsSame(srs) || source->GetRasterXSize() != grid.width ||
        source->GetRasterYSize() != grid.height || source->GetGeoTransform(affine.data()) != CE_None ||
        affine != grid.transform() || band->GetRasterDataType() != dataType || columns != grid.width || rows != 1) {
        if (stop.stop_requested()) return false;
        throw std::runtime_error("IBCAO TIFF does not have the published strip grid");
    }
    const int x = crop.x - grid.x, y = crop.y - grid.y;
    if (ibcao_detail::readExactRows(*band, path, {x, y, crop.width, crop.height}, data, destination, stop)) return true;
    if (stop.stop_requested()) return false;

    GDALRasterIOExtraArg args;
    INIT_RASTERIO_EXTRA_ARG(args);
    args.pProgressData = &stop;
    args.pfnProgress = [](double, const char*, void* user) {
        return !static_cast<std::stop_token*>(user)->stop_requested() ? 1 : 0;
    };
    const auto status = band->RasterIO(GF_Read, x, y, crop.width, crop.height, data, crop.width, crop.height,
                                       dataType, 0, 0, &args);
    if (stop.stop_requested()) return false;
    if (status != CE_None) {
        if (path.starts_with("/vsicurl/")) VSICurlPartialClearCache(path.c_str() + std::string_view("/vsicurl/").size());
        throw std::runtime_error("Cannot read the IBCAO raster window");
    }
    return true;
}

void writeCrop(const std::filesystem::path& path, Window crop, const OGRSpatialReference& polar,
               std::vector<float>& depths) {
    auto* tiff = GetGDALDriverManager()->GetDriverByName("GTiff");
    CPLStringList options;
    options.SetNameValue("COMPRESS", "DEFLATE");
    Dataset output(tiff ? tiff->Create(chart::platform::narrow(path).c_str(), crop.width, crop.height, 1, GDT_Float32, options.List()) : nullptr,
                   &GDALClose);
    if (!output) throw std::runtime_error("Cannot create the IBCAO relief crop");
    auto transform = crop.transform();
    auto* band = output->GetRasterBand(1);
    if (output->SetGeoTransform(transform.data()) != CE_None || output->SetSpatialRef(&polar) != CE_None ||
        output->SetMetadataItem("SOURCE", "IBCAO v5.2 (2026), DOI: 10.17043/ibcao-5.2") != CE_None ||
        output->SetMetadataItem("VERTICAL_DATUM", "IBCAO v5.2 approximate mean sea level") != CE_None ||
        band->SetNoDataValue(missing) != CE_None || band->SetUnitType("m") != CE_None ||
        band->RasterIO(GF_Write, 0, 0, crop.width, crop.height, depths.data(), crop.width, crop.height,
                       GDT_Float32, 0, 0, nullptr) != CE_None || !finalizeGdalWrite(output)) {
        throw std::runtime_error("Cannot store the IBCAO relief crop");
    }
}

} // namespace

bool ibcaoMayCover(Bounds geographic) { return geographic.north > coverageSouth; }

bool ibcao_detail::writeSurveyWindow(Bounds geographic, const std::filesystem::path& destination,
                                    std::stop_token stop, const std::string& root) {
    if (!ibcaoMayCover(geographic) || stop.stop_requested()) return false;
    if (!(geographic.west >= -180 && geographic.east <= 180 && geographic.west < geographic.east &&
          geographic.south < geographic.north && geographic.north <= 90.)) {
        throw std::invalid_argument("IBCAO relief needs non-wrapping geographic bounds");
    }
    geographic.south = std::max(geographic.south, coverageSouth);
    registerGdalDrivers();
    const ReadConfig config;
    OGRSpatialReference polar;
    if (polar.importFromEPSG(polarEpsg) != OGRERR_NONE) throw std::runtime_error("Unknown IBCAO polar CRS");
    polar.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    const auto crop = cropWindow(geographic, polar);
    if (crop.width <= 0 || crop.height <= 0) return false;
    // These are full-width uncompressed strips. Limit the number of rows
    // requested even though only a fraction of each row enters the output.
    if (crop.width > maxCropEdge || crop.height > maxCropEdge) {
        throw std::invalid_argument("IBCAO relief crop exceeds the bounded native window");
    }
    std::vector<std::uint8_t> types(static_cast<std::size_t>(crop.width) * crop.height);
    if (!readWindow(root + std::string(typePath), {0, 0, gridEdge, gridEdge}, crop, polar,
                    GDT_Byte, types.data(), destination, stop) || !std::ranges::any_of(types, isSounding)) return false;

    std::vector<float> depths(types.size(), missing);
    bool any = false;
    for (int row = crop.y / tileEdge; row <= (crop.y + crop.height - 1) / tileEdge; ++row) {
        for (int column = crop.x / tileEdge; column <= (crop.x + crop.width - 1) / tileEdge; ++column) {
            const Window tile{column * tileEdge, row * tileEdge, tileEdge, tileEdge};
            const auto part = intersect(tile, crop);
            const auto output = [&](int x, int y) {
                return static_cast<std::size_t>(part.y + y - crop.y) * crop.width + part.x + x - crop.x;
            };
            bool hasSoundings = false;
            for (int y = 0; y < part.height && !hasSoundings; ++y) {
                hasSoundings = std::ranges::any_of(std::span(types).subspan(output(0, y), part.width), isSounding);
            }
            if (!hasSoundings) continue;
            const auto path = root + std::string(depthFolder) + "ibcao_v5_2_2026_depth_part_" +
                              std::to_string(column) + '_' + std::to_string(3 - row) + ".tiff";
            std::vector<float> samples(static_cast<std::size_t>(part.width) * part.height);
            if (!readWindow(path, tile, part, polar, GDT_Float32, samples.data(), destination, stop)) return false;
            for (int y = 0; y < part.height; ++y) {
                for (int x = 0; x < part.width; ++x) {
                    const auto index = output(x, y);
                    const auto sample = samples[static_cast<std::size_t>(y) * part.width + x];
                    if (isSounding(types[index]) && sample < 0 && sample >= -12'000.F) {
                        depths[index] = sample;
                        any = true;
                    }
                }
            }
        }
    }
    if (!any || stop.stop_requested()) return false;
    writeCrop(destination, crop, polar, depths);
    return !stop.stop_requested();
}

bool downloadIbcaoRelief(Bounds geographic, const std::filesystem::path& destination, std::stop_token stop) {
    return ibcao_detail::writeSurveyWindow(geographic, destination, stop, std::string(sourceRoot));
}

} // namespace chart
