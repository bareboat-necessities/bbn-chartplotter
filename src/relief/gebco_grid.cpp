/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/gebco_grid.hpp"

#include "relief/raster_sidecars.hpp"
#include "util/gdal_registration.hpp"

#include <gdal_priv.h>
#include <gdal_version.h>

#include <array>
#include <iomanip>
#include <locale>
#include <memory>
#include <numbers>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;

std::string subsetUrl(Bounds geographic, unsigned stride, std::string_view product) {
    if (!geographic.valid() || geographic.west < -180 || geographic.east > 180 ||
        geographic.south < -90 || geographic.north > 90 || stride == 0 || stride > 1024) {
        throw std::invalid_argument("Invalid GEBCO grid subset");
    }
    std::ostringstream url;
    url.imbue(std::locale::classic());
    url << "https://dap.ceda.ac.uk/thredds/ncss/grid/bodc/gebco/global/gebco_2026/" << product
        << std::fixed << std::setprecision(9)
        << "&north=" << geographic.north << "&south=" << geographic.south
        << "&west=" << geographic.west << "&east=" << geographic.east
        << "&horizStride=" << stride << "&accept=netcdf";
    return url.str();
}

Dataset openGrid(const fs::path& path) {
    constexpr std::array<const char*, 2> drivers{"netCDF", nullptr};
    return {static_cast<GDALDataset*>(GDALOpenEx(path.c_str(), GDAL_OF_RASTER | GDAL_OF_READONLY,
                 drivers.data(), nullptr, nullptr)), &GDALClose};
}

bool matchesLattice(GDALDataset& elevation, GDALDataset& identifiers, std::array<double, 6>& affine) {
    constexpr int maximumSide = 2048;
    const int width = identifiers.GetRasterXSize();
    const int height = identifiers.GetRasterYSize();
    if (width < 1 || height < 1 || width > maximumSide || height > maximumSide ||
        width != elevation.GetRasterXSize() || height != elevation.GetRasterYSize() ||
        elevation.GetRasterCount() != 1 || identifiers.GetRasterCount() != 1) return false;
    auto* band = identifiers.GetRasterBand(1);
    const auto* field = band->GetMetadataItem("NETCDF_VARNAME");
    const auto type = band->GetRasterDataType();
    bool byteBand = type == GDT_Byte;
#if GDAL_VERSION_NUM >= GDAL_COMPUTE_VERSION(3, 7, 0)
    byteBand |= type == GDT_Int8;
#endif
    if (!field || std::string_view(field) != "tid" || !byteBand) return false;
    const auto* heightRef = elevation.GetSpatialRef();
    const auto* typeRef = identifiers.GetSpatialRef();
    std::array<double, 6> heights{};
    if (!typeRef || !heightRef || !typeRef->IsGeographic() || !typeRef->IsSame(heightRef) ||
        elevation.GetGeoTransform(heights.data()) != CE_None ||
        identifiers.GetGeoTransform(affine.data()) != CE_None ||
        affine[1] <= 0 || affine[5] >= 0 || affine[2] != 0 || affine[4] != 0) return false;
    for (std::size_t field = 0; field < affine.size(); ++field) {
        if (!std::isfinite(affine[field]) || !std::isfinite(heights[field]) ||
            std::abs(affine[field] - heights[field]) > 1e-8) return false;
    }
    return true;
}

struct IdentifierCells {
    int width{}, height{};
    std::array<double, 6> affine{};
    std::vector<std::uint8_t> types;
};

IdentifierCells readIdentifiers(const fs::path& elevation, const fs::path& identifiers, std::stop_token stop) {
    if (stop.stop_requested()) return {};
    registerGdalDrivers();
    const CPLErrorHandlerPusher quiet(CPLQuietErrorHandler);
    const auto heights = openGrid(elevation);
    const auto types = openGrid(identifiers);
    IdentifierCells crop;
    if (!heights || !types || !matchesLattice(*heights, *types, crop.affine)) return {};
    crop.width = types->GetRasterXSize();
    crop.height = types->GetRasterYSize();
    crop.types.resize(static_cast<std::size_t>(crop.width) * crop.height);
    auto* band = types->GetRasterBand(1);
    // GDAL 3.6 exposes signed bytes as GDT_Byte. Reading into Byte
    // preserves every documented direct-source class (10 through 17).
    for (int row = 0; row < crop.height; row += 16) {
        if (stop.stop_requested()) return {};
        const auto rows = std::min(16, crop.height - row);
        if (band->RasterIO(GF_Read, 0, row, crop.width, rows,
                crop.types.data() + static_cast<std::size_t>(row) * crop.width, crop.width, rows,
                GDT_Byte, 0, 0, nullptr) != CE_None) return {};
    }
    return crop;
}

} // namespace

std::string gebcoSubsetUrl(Bounds geographic, unsigned stride) {
    return subsetUrl(geographic, stride, "ice_surface_elevation/netcdf/GEBCO_2026.nc?var=elevation");
}

std::string gebcoTypeIdentifierSubsetUrl(Bounds geographic, unsigned stride) {
    return subsetUrl(geographic, stride, "type_identifier_grid/netcdf/gebco_2026_tid.nc?var=tid");
}

fs::path gebcoTypeIdentifierPath(const fs::path& elevation) {
    auto result = elevation;
    result.replace_extension(".tid.nc");
    return result;
}

std::string gebcoTypeIdentifierIdentity(const fs::path& identifiers) {
    struct stat info{};
    if (::lstat(identifiers.c_str(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 4 ||
        info.st_size > (8U << 20)) return {};
    return relief_detail::fileIdentity(info) + relief_detail::rasterSidecarIdentity(identifiers, true);
}

bool validGebcoTypeIdentifiers(const fs::path& elevation, const fs::path& identifiers, std::stop_token stop) {
    if (gebcoTypeIdentifierIdentity(identifiers).empty()) return false;
    return !readIdentifiers(elevation, identifiers, stop).types.empty();
}

std::vector<std::uint8_t> sampleGebcoDirectCells(const fs::path& elevation, const GebcoTypeIdentifiers& identifiers,
    Point northwest, double step, int width, std::stop_token stop) {
    if (width < 1 || width > 2048 || !std::isfinite(northwest.x) || !std::isfinite(northwest.y) ||
        !std::isfinite(step) || step <= 0 || identifiers.identity.empty() ||
        gebcoTypeIdentifierIdentity(identifiers.path) != identifiers.identity) return {};
    const auto crop = readIdentifiers(elevation, identifiers.path, stop);
    if (crop.types.empty() || gebcoTypeIdentifierIdentity(identifiers.path) != identifiers.identity) return {};

    const auto& affine = crop.affine;
    const auto center = affine[0] + affine[1] * crop.width * 0.5;
    std::vector<int> columns(static_cast<std::size_t>(width), -1);
    for (int x = 0; x < width; ++x) {
        const auto longitude = (northwest.x + x * step) / metersPerDegree;
        const auto local = center + std::remainder(longitude - center, 360);
        const auto column = (local - affine[0]) / affine[1];
        if (column >= 0 && column < crop.width) columns[x] = static_cast<int>(column);
    }

    constexpr double radians = std::numbers::pi / 180.0;
    std::vector<std::uint8_t> classes(static_cast<std::size_t>(width) * width);
    for (int y = 0; y < width; ++y) {
        if (stop.stop_requested()) return {};
        const auto latitude = std::atan(std::sinh((northwest.y - y * step) * radians / metersPerDegree)) / radians;
        const auto row = (latitude - affine[3]) / affine[5];
        if (row < 0 || row >= crop.height) continue;
        const auto start = static_cast<std::size_t>(row) * crop.width;
        for (int x = 0; x < width; ++x) {
            if (columns[x] < 0) continue;
            const auto type = crop.types[start + columns[x]];
            classes[static_cast<std::size_t>(y) * width + x] = type >= 10 && type <= 17;
        }
    }
    return classes;
}

} // namespace chart
