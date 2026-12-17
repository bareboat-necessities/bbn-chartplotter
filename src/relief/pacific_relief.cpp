/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "relief/pacific_relief.hpp"

#include "util/gdal_registration.hpp"
#include "util/gdal_write.hpp"

#include <cpl_string.h>
#include <cpl_vsi.h>
#include <gdal_priv.h>
#include <ogr_spatialref.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace chart {
namespace {

using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;

constexpr int projection = 3832;
constexpr int nativeSpacing = 10;
constexpr int tilePixels = 9600;
constexpr int tileSpan = tilePixels * nativeSpacing;
constexpr int maxCropSide = 384;
constexpr int firstColumn = 9;
constexpr int firstRow = 8;
constexpr int lastRow = 69;
constexpr int originX = -3'000'000;
constexpr int originY = -4'000'000;
constexpr float missing = std::numeric_limits<float>::quiet_NaN();

// Digital Earth Pacific 0-0-1 S3 object footprints. A bit represents one
// published 96 km square. Coverage within the square comes from the COGs.
constexpr std::array<std::uint64_t, 122> footprint{
#include "relief/pacific_relief_inventory.inc"
};

struct PacificTile {
    int column, row;

    [[nodiscard]] int west() const { return originX + column * tileSpan; }
    [[nodiscard]] int south() const { return originY + row * tileSpan; }
    [[nodiscard]] int east() const { return west() + tileSpan; }
    [[nodiscard]] int north() const { return south() + tileSpan; }
};

Bounds project(Bounds bounds) {
    if (!std::isfinite(bounds.west) || !std::isfinite(bounds.east) || !std::isfinite(bounds.south) ||
        !std::isfinite(bounds.north) || bounds.south >= 35 || bounds.north <= -35) return {};
    double span = bounds.east - bounds.west;
    if (span < 0) span += 360;
    if (!(span > 0 && bounds.north > bounds.south)) return {};

    // EPSG:3832 is WGS 84 ellipsoidal Mercator centred on 150 E. Keep the
    // window continuous through the antimeridian, including a wrapped input.
    const auto northing = [](double latitude) {
        constexpr double eccentricity = 0.08181919084262149;
        const double phi = std::clamp(latitude, -35., 35.) * std::numbers::pi / 180;
        return 6'378'137 * (std::asinh(std::tan(phi)) - eccentricity * std::atanh(eccentricity * std::sin(phi)));
    };
    const double west = std::remainder(bounds.west - 150, 360) * worldWidth / 360;
    return {west, northing(bounds.south), west + std::min(span, 360.) * worldWidth / 360, northing(bounds.north)};
}

template<class Visit>
bool visitTiles(Bounds projected, Visit visit) {
    const auto indices = [](double lower, double upper, int origin) {
        return std::array{static_cast<int>(std::floor((lower - origin) / tileSpan)),
                          static_cast<int>(std::ceil((upper - origin) / tileSpan)) - 1};
    };
    const auto [south, north] = indices(projected.south, projected.north, originY);
    const auto [west, east] = indices(projected.west, projected.east, originX);
    constexpr int lastColumn = firstColumn + static_cast<int>(footprint.size()) - 1;
    for (int column = std::max(west, firstColumn); column <= std::min(east, lastColumn); ++column) {
        const auto bits = footprint[column - firstColumn];
        for (int row = std::max(south, firstRow); row <= std::min(north, lastRow); ++row) {
            if ((bits & (std::uint64_t{1} << (row - firstRow))) && visit(PacificTile{column, row})) return true;
        }
    }
    return false;
}

std::optional<Bounds> coveredProjection(Bounds geographic) {
    auto projected = project(geographic);
    if (!projected.valid()) return {};
    for (const int copy : {0, -1, 1}) {
        const double shift = copy * worldWidth;
        const Bounds window{projected.west + shift, projected.south, projected.east + shift, projected.north};
        if (visitTiles(window, [](PacificTile) { return true; })) return window;
    }
    return {};
}

class ThreadConfig {
public:
    ThreadConfig() : saved_(CPLGetThreadLocalConfigOptions()) {
        CPLSetThreadLocalConfigOption("GDAL_DISABLE_READDIR_ON_OPEN", "EMPTY_DIR");
        CPLSetThreadLocalConfigOption("GDAL_PAM_ENABLED", "NO");
        CPLSetThreadLocalConfigOption("GDAL_HTTP_CONNECTTIMEOUT", "8");
        CPLSetThreadLocalConfigOption("GDAL_HTTP_TIMEOUT", "12");
        CPLSetThreadLocalConfigOption("GDAL_HTTP_MAX_RETRY", "0");
    }
    ~ThreadConfig() { CPLSetThreadLocalConfigOptions(saved_.List()); }
    ThreadConfig(const ThreadConfig&) = delete;
    ThreadConfig& operator=(const ThreadConfig&) = delete;

private:
    CPLStringList saved_;
};

std::string tileUrl(PacificTile tile, std::string_view band) {
    const auto pad = [](int value) { return std::to_string(1000 + value).substr(1); };
    const auto column = pad(tile.column);
    const auto row = pad(tile.row);
    return "/vsicurl/https://dep-public-data.s3.us-west-2.amazonaws.com/dep_s2_sdb/0-0-1/" + column + '/' + row +
           "/2024-07/2024-12/dep_s2_sdb_" + column + '_' + row + "_2024-07/2024-12_" + std::string(band) + ".tif";
}

struct Crop {
    int west, south, east, north;

    [[nodiscard]] int width() const { return (east - west) / nativeSpacing; }
    [[nodiscard]] int height() const { return (north - south) / nativeSpacing; }
    [[nodiscard]] std::size_t size() const { return static_cast<std::size_t>(width()) * height(); }
};

bool readBand(PacificTile tile, Crop crop, std::string_view name, GDALDataType type, void* values,
              const OGRSpatialReference& projection, std::stop_token stop) {
    if (stop.stop_requested()) return false;
    const auto url = tileUrl(tile, name);
    const char* drivers[]{"GTiff", nullptr};
    const Dataset source(static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(url).c_str(), GDAL_OF_RASTER | GDAL_OF_READONLY,
                                                             drivers, nullptr, nullptr)), &GDALClose);
    if (stop.stop_requested()) return false;
    if (!source) {
        VSICurlPartialClearCache(url.c_str());
        throw std::runtime_error("Cannot open Digital Earth Pacific " + std::string(name) + " COG");
    }
    const auto* reference = source->GetSpatialRef();
    const auto* layout = source->GetMetadataItem("LAYOUT", "IMAGE_STRUCTURE");
    const std::array expected{static_cast<double>(tile.west()), static_cast<double>(nativeSpacing), 0.,
                              static_cast<double>(tile.north()), 0., -static_cast<double>(nativeSpacing)};
    std::array<double, 6> transform{};
    if (source->GetRasterXSize() != tilePixels || source->GetRasterYSize() != tilePixels ||
        source->GetRasterCount() != 1 || !reference || !reference->IsSame(&projection) ||
        source->GetGeoTransform(transform.data()) != CE_None || transform != expected ||
        !layout || std::string_view(layout) != "COG") {
        throw std::runtime_error("Digital Earth Pacific COG differs from the 0-0-1 tile lattice");
    }
    auto* band = source->GetRasterBand(1);
    int hasNoData = 0;
    const double noData = band->GetNoDataValue(&hasNoData);
    const bool validNoData = type == GDT_Byte ? noData == 255 : std::isnan(noData);
    if (band->GetRasterDataType() != type || !hasNoData || !validNoData || band->GetScale() != 1 ||
        band->GetOffset() != 0) {
        throw std::runtime_error("Invalid Digital Earth Pacific " + std::string(name) + " band");
    }
    GDALRasterIOExtraArg request;
    INIT_RASTERIO_EXTRA_ARG(request);
    request.pfnProgress = [](double, const char*, void* token) {
        return static_cast<int>(!static_cast<const std::stop_token*>(token)->stop_requested());
    };
    request.pProgressData = &stop;
    const int x = (crop.west - tile.west()) / nativeSpacing;
    const int y = (tile.north() - crop.north) / nativeSpacing;
    const auto result = band->RasterIO(GF_Read, x, y, crop.width(), crop.height(), values,
                                      crop.width(), crop.height(), type, 0, 0, &request);
    if (stop.stop_requested()) return false;
    if (result != CE_None) {
        VSICurlPartialClearCache(url.c_str());
        throw std::runtime_error("Cannot decode Digital Earth Pacific " + std::string(name) + " window");
    }
    return true;
}

bool validDepth(float height) { return height < 0 && height >= -30; }

bool copyTile(PacificTile tile, Crop output, const OGRSpatialReference& reference, std::vector<float>& result,
              std::stop_token stop) {
    const Crop crop{std::max(tile.west(), output.west), std::max(tile.south(), output.south),
                    std::min(tile.east(), output.east), std::min(tile.north(), output.north)};
    if (crop.width() <= 0 || crop.height() <= 0) return false;
    std::vector<float> depth(crop.size());
    if (!readBand(tile, crop, "depth", GDT_Float32, depth.data(), reference, stop) ||
        !std::ranges::any_of(depth, validDepth)) return false;
    std::vector<std::uint8_t> count(crop.size());
    std::vector<float> dispersion(crop.size());
    if (!readBand(tile, crop, "count", GDT_Byte, count.data(), reference, stop) ||
        !readBand(tile, crop, "stdev", GDT_Float32, dispersion.data(), reference, stop)) return false;

    bool covered = false;
    const int dx = (crop.west - output.west) / nativeSpacing;
    const int dy = (output.north - crop.north) / nativeSpacing;
    for (int y = 0; y < crop.height(); ++y) {
        if (stop.stop_requested()) return false;
        for (int x = 0; x < crop.width(); ++x) {
            const auto i = static_cast<std::size_t>(y) * crop.width() + x;
            // Observation repeatability is a filter, not survey uncertainty.
            if (validDepth(depth[i]) && count[i] >= 3 && count[i] != 255 &&
                dispersion[i] >= 0 && dispersion[i] <= 3) {
                result[static_cast<std::size_t>(dy + y) * output.width() + dx + x] = depth[i];
                covered = true;
            }
        }
    }
    return covered;
}

void writeCrop(const std::filesystem::path& path, Crop crop, const OGRSpatialReference& reference,
               std::vector<float>& samples) {
    CPLStringList options;
    options.SetNameValue("COMPRESS", "DEFLATE");
    options.SetNameValue("PREDICTOR", "3");
    auto* driver = GetGDALDriverManager()->GetDriverByName("GTiff");
    Dataset target(driver ? driver->Create(chart::platform::narrow(path).c_str(), crop.width(), crop.height(), 1, GDT_Float32,
                                           options.List()) : nullptr, &GDALClose);
    std::array transform{static_cast<double>(crop.west), static_cast<double>(nativeSpacing), 0.,
                         static_cast<double>(crop.north), 0., -static_cast<double>(nativeSpacing)};
    if (!target || target->SetGeoTransform(transform.data()) != CE_None || target->SetSpatialRef(&reference) != CE_None ||
        target->SetMetadataItem("SOURCE", "Digital Earth Pacific / Pacific Community, CC BY 4.0") != CE_None ||
        target->SetMetadataItem("SOURCE_VERSION", "dep_s2_sdb 0-0-1 (2024)") != CE_None ||
        target->SetMetadataItem("VERTICAL_DATUM", "Unspecified") != CE_None ||
        target->SetMetadataItem("SOURCE_QUALITY", "Optical estimates; published depth mask; count >= 3; stdev <= 3 m") != CE_None) {
        throw std::runtime_error("Cannot create Digital Earth Pacific relief crop");
    }
    auto* band = target->GetRasterBand(1);
    if (band->SetNoDataValue(missing) != CE_None || band->SetUnitType("m") != CE_None ||
        band->RasterIO(GF_Write, 0, 0, crop.width(), crop.height(), samples.data(), crop.width(), crop.height(),
                       GDT_Float32, 0, 0, nullptr) != CE_None) {
        throw std::runtime_error("Cannot write Digital Earth Pacific relief elevations");
    }
    if (!finalizeGdalWrite(target)) throw std::runtime_error("Cannot finalize Digital Earth Pacific relief crop");
}

} // namespace

bool pacificBathymetryMayCover(Bounds geographicBounds) {
    return coveredProjection(geographicBounds).has_value();
}

bool downloadPacificBathymetry(Bounds geographicBounds, const std::filesystem::path& destination,
                               std::stop_token stop) {
    if (stop.stop_requested()) return false;
    const auto projected = coveredProjection(geographicBounds);
    if (!projected) return false;
    const auto lower = [](double coordinate) {
        return (static_cast<int>(std::floor(coordinate / nativeSpacing)) - 1) * nativeSpacing;
    };
    const auto upper = [](double coordinate) {
        return (static_cast<int>(std::ceil(coordinate / nativeSpacing)) + 1) * nativeSpacing;
    };
    const Crop crop{lower(projected->west), lower(projected->south), upper(projected->east), upper(projected->north)};
    if (crop.width() > maxCropSide || crop.height() > maxCropSide) {
        throw std::invalid_argument("Digital Earth Pacific relief needs a window at most 384 native cells wide or high");
    }

    registerGdalDrivers();
    const ThreadConfig threadConfig;
    OGRSpatialReference reference;
    reference.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    if (reference.importFromEPSG(projection) != OGRERR_NONE) throw std::runtime_error("Unknown Digital Earth Pacific CRS");
    std::vector<float> samples(crop.size(), missing);
    bool covered = false;
    const Bounds bounds{static_cast<double>(crop.west), static_cast<double>(crop.south),
                        static_cast<double>(crop.east), static_cast<double>(crop.north)};
    visitTiles(bounds, [&](PacificTile tile) {
        covered |= copyTile(tile, crop, reference, samples, stop);
        return stop.stop_requested();
    });
    if (!covered || stop.stop_requested()) return false;
    writeCrop(destination, crop, reference, samples);
    return !stop.stop_requested();
}

} // namespace chart
