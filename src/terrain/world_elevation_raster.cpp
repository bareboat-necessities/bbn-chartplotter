/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/world_elevation_raster.hpp"

#include "downloader/http_fetch.hpp"
#include "terrain/terrain_trace.hpp"
#include "util/gdal_registration.hpp"

#include <ogr_spatialref.h>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <numbers>
#include <span>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace chart::terrain {
namespace {

namespace fs = std::filesystem;

constexpr float missing = std::numeric_limits<float>::quiet_NaN();

int modulo(int value, int modulus) {
    const int remainder = value % modulus;
    return remainder < 0 ? remainder + modulus : remainder;
}

} // namespace

WorldElevationRaster::WorldElevationRaster(const fs::path& path) {
    constexpr unsigned flags = GDAL_OF_RASTER | GDAL_OF_READONLY;
    std::error_code error;
    if (!fs::is_regular_file(path, error)) throw std::runtime_error("World relief grid is unavailable");
    {
        const terrain_trace::Scope registration("gdal_initialization");
        registerGdalDrivers();
    }
    const terrain_trace::Scope opening("world_raster_open_and_metadata");
    const char* tiffDriver[] = {"GTiff", nullptr};
    const char* netcdfDriver[] = {"netCDF", nullptr};
    const bool tiff = GDALIdentifyDriverEx(path.c_str(), flags, tiffDriver, nullptr) != nullptr;
    std::string name = path.string();
    if (!tiff) {
        // Installed grids use a .grid suffix. Supply the explicit driver
        // name so GDAL treats NetCDF4's HDF5 container as NetCDF.
        std::ostringstream source;
        source << "NETCDF:" << std::quoted(name);
        name = source.str();
    }
    data.reset(static_cast<GDALDataset*>(GDALOpenEx(name.c_str(), flags, tiff ? tiffDriver : netcdfDriver,
                 nullptr, nullptr)));
    if (data && !tiff) data->SetDescription(path.c_str());
    if (!data || data->GetRasterCount() != 1 || data->GetGeoTransform(projection.data()) != CE_None) {
        throw std::runtime_error("Expected a single-band geographic GeoTIFF or NetCDF world relief grid");
    }
    // Drivers may recognize local datasets with an external georeference.
    // Only self-contained rasters are safe to rename and reuse offline.
    char** files = data->GetFileList();
    const auto selfContained = CSLCount(files) == 1;
    CSLDestroy(files);
    if (!selfContained) throw std::runtime_error("World relief grid requires external files");
    const auto* srs = data->GetSpatialRef();
    auto* band = data->GetRasterBand(1);
    columns = data->GetRasterXSize();
    rows = data->GetRasterYSize();
    const auto [west, dx, ry, north, rx, dy] = projection;
    const auto south = north + rows * dy;
    if (!srs || !srs->IsGeographic() || std::abs(srs->GetSemiMajor() - 6378137) > 0.01 ||
        std::abs(srs->GetInvFlattening() - 298.257223563) > 0.000001 ||
        std::abs(srs->GetPrimeMeridian()) > 1e-8 ||
        std::abs(srs->GetAngularUnits() - std::numbers::pi / 180.0) > 1e-10 ||
        !std::ranges::all_of(projection, [](double v) { return std::isfinite(v); }) ||
        columns < 4 || columns > 172800 || rows < 2 || rows > 86400 ||
        dx <= 0 || dy >= 0 || ry != 0 || rx != 0 || std::abs(west) > 360 ||
        std::abs(dx * columns - 360) > dx * 0.01 ||
        std::abs(north - 90) > -dy || std::abs(south + 90) > -dy ||
        !GDALDataTypeIsSigned(band->GetRasterDataType()) || GDALDataTypeIsComplex(band->GetRasterDataType())) {
        throw std::runtime_error("World relief needs a regular, north-up WGS84 longitude/latitude grid");
    }
    int marked{};
    const auto nodata = band->GetNoDataValue(&marked);
    if (marked) noData = nodata;
    const std::string_view unit = band->GetUnitType();
    const auto scale = band->GetScale(&marked);
    const bool scaled = marked && scale != 1;
    const auto offset = band->GetOffset(&marked);
    if ((!unit.empty() && unit != "m" && unit != "metre" && unit != "metres" && unit != "meters") ||
        scaled || (marked && offset != 0)) {
        throw std::runtime_error("World relief grid must store signed elevations in metres");
    }
}

// Longitude sample indices are unwrapped so the same four samples are
// used on either side of the antimeridian.
double WorldElevationRaster::column(double longitude) const {
    return (longitude - projection[0]) / projection[1] - 0.5;
}

double WorldElevationRaster::row(double latitude) const {
    return std::clamp((latitude - projection[3]) / projection[5] - 0.5, 0.0, rows - 1.0);
}

void WorldElevationRaster::read(int column, int row, int width, int height, float* output, int pitch) const {
    auto* band = data->GetRasterBand(1);
    auto* mask = (band->GetMaskFlags() & (GMF_ALL_VALID | GMF_NODATA)) ? nullptr : band->GetMaskBand();
    std::vector<std::uint8_t> validity;
    for (int copied = 0; copied < width;) {
        const auto x = modulo(column + copied, columns);
        const auto count = std::min(columns - x, width - copied);
        if (band->RasterIO(GF_Read, x, row, count, height, output + copied, count, height, GDT_Float32,
                           sizeof(float), static_cast<GSpacing>(pitch) * sizeof(float), nullptr) != CE_None) {
            throw std::runtime_error("Cannot read a block of world relief elevations");
        }
        if (mask) {
            validity.resize(static_cast<std::size_t>(count) * height);
            if (mask->RasterIO(GF_Read, x, row, count, height, validity.data(), count, height,
                               GDT_Byte, 0, 0, nullptr) != CE_None) {
                throw std::runtime_error("Cannot read a block of world relief coverage");
            }
            for (int y = 0; y < height; ++y) {
                for (int i = 0; i < count; ++i) {
                    if (!validity[static_cast<std::size_t>(y) * count + i]) {
                        output[static_cast<std::size_t>(y) * pitch + copied + i] = missing;
                    }
                }
            }
        }
        copied += count;
    }
}

bool WorldElevationRaster::valid(float value) const {
    return std::isfinite(value) && (!noData || value != static_cast<float>(*noData)) &&
        value >= -12000 && value <= 10000;
}

void WorldElevationRaster::verify(std::stop_token stop) const {
    // Verify compressed blocks by reading them, in strips bounded to
    // roughly one MiB even for a native global grid.
    const auto height = std::max(1, 262144 / columns);
    std::vector<float> values(static_cast<std::size_t>(columns) * height);
    bool found = false;
    for (int y = 0; y < rows; y += height) {
        if (stop.stop_requested()) throw DownloadCanceled();
        const auto lines = std::min(height, rows - y);
        read(0, y, columns, lines, values.data(), columns);
        if (stop.stop_requested()) throw DownloadCanceled();
        for (const float value : std::span(values).first(static_cast<std::size_t>(columns) * lines)) {
            if (valid(value)) found = true;
            else if (!std::isnan(value) && (!noData || value != static_cast<float>(*noData))) {
                throw std::runtime_error("Invalid signed elevation in world relief grid");
            }
        }
    }
    if (!found) throw std::runtime_error("World relief grid has no valid elevations");
}

} // namespace chart::terrain
