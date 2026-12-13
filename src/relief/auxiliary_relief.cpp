/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/auxiliary_relief.hpp"

#include "downloader/http_fetch.hpp"
#include "util/cache_file.hpp"
#include "util/gdal_registration.hpp"

#include <cpl_conv.h>
#include <cpl_error.h>
#include <cpl_json.h>
#include <cpl_string.h>
#include <cpl_vsi.h>
#include <gdal_priv.h>
#include <gdal_utils.h>
#include <gdal_version.h>
#include <ogr_spatialref.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <utility>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;

constexpr double halfWorld = worldWidth / 2;
constexpr int mapzenTileSize = 512;
constexpr int cropLimit = 256;
constexpr std::string_view mapzenHost = "https://s3.amazonaws.com/elevation-tiles-prod/geotiff/";
constexpr std::string_view srtmHost = "https://oceania.generic-mapping-tools.org/server/earth/earth_relief/";
constexpr std::string_view nasademHost = "https://opentopography.s3.sdsc.edu/raster/NASADEM/NASADEM_be/";
constexpr std::string_view alosCollection = "JAXA.EORC_ALOS.PRISM_AW3D30.v3.2_global";
constexpr std::string_view alosHost = "https://s3.ap-northeast-1.wasabisys.com/je-pds/cog/v1/"
    "JAXA.EORC_ALOS.PRISM_AW3D30.v3.2_global/2021-02/3/";

enum class TerrainProduct { mapzen, srtm90, srtm30, nasadem, aw3d30 };

struct NativeTile {
    std::string url;
    Bounds bounds;
};

void validateRequest(Bounds bounds, int zoom) {
    if (!bounds.valid() || bounds.west < -180 || bounds.east > 180 || bounds.south < -90 || bounds.north > 90 ||
        bounds.west == bounds.east || bounds.south == bounds.north || zoom < 0 || zoom > 18) {
        throw std::invalid_argument("Invalid geographic bounds or zoom for an elevation crop");
    }
}

bool fetchTile(std::string_view url, const fs::path& path, std::stop_token stop, std::uint64_t limit) {
    HttpFetchOptions options;
    options.timeoutSeconds = 30;
    options.lowSpeedSeconds = 10;
    HttpFetchResult result;
    try {
        fetchHttps(std::string(url), path, limit, stop, options, result);
        return true;
    } catch (const std::exception&) {
        if (result.status == 404 || stop.stop_requested()) return false;
        throw;
    }
}

struct NativeRaster {
    std::unique_ptr<StagedFile> file;
    Dataset data{nullptr, GDALClose};
};

bool sameExtent(GDALDataset& raster, const NativeTile& tile, TerrainProduct product, double& dx, double& dy) {
    const bool mapzen = product == TerrainProduct::mapzen;
    const bool alos = product == TerrainProduct::aw3d30;
    const auto expectedY = mapzen ? mapzenTileSize : alos ? 3600 : product == TerrainProduct::srtm90 ? 1201 : 3601;
    const auto columns = raster.GetRasterXSize(), rows = raster.GetRasterYSize();
    const bool halfColumns = product == TerrainProduct::srtm90 || product == TerrainProduct::srtm30;
    if (rows != expectedY || (columns != expectedY && (!halfColumns || columns != (expectedY + 1) / 2))) return false;

    const auto* reference = raster.GetSpatialRef();
    OGRSpatialReference expected;
    constexpr std::array criteria{"CRITERION=EQUIVALENT_EXCEPT_AXIS_ORDER_GEOGCRS", static_cast<const char*>(nullptr)};
    if (!reference || expected.importFromEPSG(mapzen ? 3857 : 4326) != OGRERR_NONE) return false;
    expected.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    if (!reference->IsSame(&expected, criteria.data())) return false;

    std::array<double, 6> transform{};
    if (raster.GetGeoTransform(transform.data()) != CE_None) return false;
    const auto [left, eastStep, yRotation, top, xRotation, southStep] = transform;
    if (!(eastStep > 0 && southStep < 0) || xRotation != 0 || yRotation != 0) return false;

    // SRTM and NASADEM tiles contain the boundary grid nodes. Their half-pixel
    // outer extents differ from the geographic degrees in the filenames.
    const auto offset = mapzen || alos ? 0.0 : 0.5;
    const auto match = [](double a, double b, double spacing) { return std::abs(a - b) <= spacing * 0.02; };
    if (!match(left + eastStep * offset, tile.bounds.west, eastStep) ||
        !match(left + eastStep * (columns - offset), tile.bounds.east, eastStep) ||
        !match(top + southStep * offset, tile.bounds.north, -southStep) ||
        !match(top + southStep * (rows - offset), tile.bounds.south, -southStep)) return false;
    dx = std::max(dx, eastStep);
    dy = std::max(dy, -southStep);
    return true;
}

bool hasElevation(GDALRasterBand& band, GDALRasterBand* mask, std::stop_token stop) {
    std::array<float, cropLimit> samples{};
    std::array<std::uint8_t, cropLimit> flags{};
    const int width = band.GetXSize();
    bool found = false;
    for (int y = 0; y < band.GetYSize(); ++y) {
        if (stop.stop_requested()) return false;
        if (band.RasterIO(GF_Read, 0, y, width, 1, samples.data(), width, 1, GDT_Float32, 0, 0, nullptr) != CE_None) {
            throw std::runtime_error("Cannot verify the cropped elevation raster");
        }
        if (mask && mask->RasterIO(GF_Read, 0, y, width, 1, flags.data(), width, 1, GDT_Byte, 0, 0, nullptr) != CE_None) {
            throw std::runtime_error("Cannot read the cropped JAXA land mask");
        }
        bool changed = false;
        for (int x = 0; x < width; ++x) {
            auto& height = samples[x];
            if (std::isnan(height)) continue;
            // AW3D30 marks invalid cloud/snow and sea in the low bits.
            // Keep dry zero elevations and signed terrain below sea level.
            if (mask && (flags[x] & 1U) != 0) {
                height = std::numeric_limits<float>::quiet_NaN();
                changed = true;
                continue;
            }
            if (!(std::abs(height) <= 12'000)) throw std::runtime_error("Elevation source returned an invalid height");
            found = true;
        }
        if (changed && band.RasterIO(GF_Write, 0, y, width, 1, samples.data(), width, 1, GDT_Float32,
                                     0, 0, nullptr) != CE_None) {
            throw std::runtime_error("Cannot apply the JAXA land mask");
        }
    }
    return found;
}

Dataset warpInputs(std::vector<GDALDatasetH>& sources, TerrainProduct product, Bounds extent, Point size,
                   const fs::path& path, bool mask, std::stop_token stop) {
    const bool mapzen = product == TerrainProduct::mapzen;
    const bool alos = product == TerrainProduct::aw3d30;
    CPLStringList arguments;
    for (const auto* value : {"-of", mask ? "MEM" : "GTiff", "-t_srs", mapzen ? "EPSG:3857" : "EPSG:4326",
                              "-novshift", "-r", alos ? "near" : "bilinear", "-ot", mask ? "Byte" : "Float32",
                              "-dstnodata", mask ? "255" : "nan", "-wm", "4"}) arguments.AddString(value);
    if (!mask) {
        for (const auto* value : {"-co", "COMPRESS=DEFLATE", "-co", "PREDICTOR=3"}) arguments.AddString(value);
    }
    if (!mapzen) {
        arguments.AddString("-s_srs");
        arguments.AddString("EPSG:4326");
    }
    if (!mapzen && !alos) {
        arguments.AddString("-srcnodata");
        arguments.AddString("-32768");
    }
    arguments.AddString("-te");
    for (const auto coord : {extent.west, extent.south, extent.east, extent.north}) {
        std::array<char, 32> value{};
        std::snprintf(value.data(), value.size(), "%.12f", coord);
        arguments.AddString(value.data());
    }
    arguments.AddString("-ts");
    arguments.AddString(std::to_string(static_cast<int>(size.x)).c_str());
    arguments.AddString(std::to_string(static_cast<int>(size.y)).c_str());
    const std::unique_ptr<GDALWarpAppOptions, decltype(&GDALWarpAppOptionsFree)> options(
        GDALWarpAppOptionsNew(arguments.List(), nullptr), GDALWarpAppOptionsFree);
    if (!options) throw std::runtime_error("Cannot configure the elevation crop");
    GDALWarpAppOptionsSetProgress(options.get(), [](double, const char*, void* token) {
        return static_cast<int>(!static_cast<std::stop_token*>(token)->stop_requested());
    }, &stop);

    int badOptions{};
    Dataset result(static_cast<GDALDataset*>(GDALWarp(path.c_str(), nullptr, static_cast<int>(sources.size()),
        sources.data(), options.get(), &badOptions)), GDALClose);
    if (stop.stop_requested()) return Dataset(nullptr, GDALClose);
    if (!result || badOptions) throw std::runtime_error("Cannot normalize the elevation crop");
    return result;
}

bool publishCrop(std::vector<GDALDatasetH>& sources, std::vector<GDALDatasetH> masks, TerrainProduct product,
                 Point spacing, Bounds extent, const fs::path& destination, std::stop_token stop) {
    if (sources.empty() || stop.stop_requested()) return false;
    // Reduce image size to the mesh sampling budget. A crop smaller than
    // one native grid interval still keeps at most one row or column.
    const auto dimension = [](double samples) { return std::clamp(static_cast<int>(std::floor(samples + 1e-7)), 1, cropLimit); };
    const Point size{static_cast<double>(dimension((extent.east - extent.west) / spacing.x)),
                     static_cast<double>(dimension((extent.north - extent.south) / spacing.y))};
    const bool mapzen = product == TerrainProduct::mapzen;
    const char* attribution{};
    switch (product) {
        case TerrainProduct::mapzen:
            attribution = "Mapzen Terrain Tiles contributors; see https://github.com/tilezen/joerd/blob/master/docs/attribution.md";
            break;
        case TerrainProduct::aw3d30:
            attribution = "AW3D30 v3.2 (JAXA), published by JAXA Earth API";
            break;
        case TerrainProduct::nasadem:
            attribution = "NASA JPL NASADEM HGT v001, NASA EOSDIS LP DAAC (doi:10.5067/MEaSUREs/NASADEM/NASADEM_HGT.001); "
                          "distributed by OpenTopography (doi:10.5069/G93T9FD9)";
            break;
        default:
            attribution = "NASA JPL SRTM version 3, courtesy NASA and USGS; lossless JP2 from Generic Mapping Tools";
            break;
    }

    StagedFile output(destination);
    auto result = warpInputs(sources, product, extent, size, output.path(), false, stop);
    if (!result) return false;
    auto mask = masks.empty() ? Dataset(nullptr, GDALClose) : warpInputs(masks, product, extent, size, {}, true, stop);
    if (stop.stop_requested()) return false;
    auto* band = result->GetRasterBand(1);
    if (!hasElevation(*band, mask ? mask->GetRasterBand(1) : nullptr, stop)) return false;
    if (band->SetUnitType("m") != CE_None || result->SetMetadataItem("RELIEF_ATTRIBUTION", attribution) != CE_None ||
        result->SetMetadataItem("RELIEF_VERTICAL_DATUM", mapzen ? "Mixed or unverified native references" : "EGM96") != CE_None) {
        throw std::runtime_error("Cannot store elevation source metadata");
    }
    CPLErrorReset();
    result.reset();
    if (CPLGetLastErrorType() >= CE_Failure) throw std::runtime_error("Cannot write the elevation crop");
    if (stop.stop_requested()) return false;
    output.publish();
    return true;
}

bool writeCrop(const std::vector<NativeTile>& tiles, TerrainProduct product, Bounds extent, const fs::path& destination,
               std::stop_token stop, const AuxiliaryReliefFetch& transport) {
    const bool mapzen = product == TerrainProduct::mapzen;
    const std::array drivers{mapzen ? "GTiff" : "JP2OpenJPEG", static_cast<const char*>(nullptr)};
    registerGdalDrivers();
    std::vector<NativeRaster> inputs;
    std::vector<GDALDatasetH> sources;
    Point spacing{};
    for (const auto& tile : tiles) {
        if (stop.stop_requested()) return false;
        auto file = std::make_unique<StagedFile>(destination);
        const auto available = transport ? transport(tile.url, file->path(), stop) :
            fetchTile(tile.url, file->path(), stop, mapzen ? 4U << 20 : 32U << 20);
        if (stop.stop_requested()) return false;
        if (!available) continue;
        Dataset data(static_cast<GDALDataset*>(GDALOpenEx(file->path().c_str(), GDAL_OF_RASTER | GDAL_OF_READONLY,
            drivers.data(), nullptr, nullptr)), GDALClose);
        const auto elevationType = data && data->GetRasterCount() == 1 ?
            data->GetRasterBand(1)->GetRasterDataType() : GDT_Unknown;
        if ((elevationType != GDT_Int16 && (!mapzen || elevationType != GDT_Float32)) ||
            !sameExtent(*data, tile, product, spacing.x, spacing.y)) {
            throw std::runtime_error("Unexpected elevation data for " + tile.url);
        }
        sources.push_back(data.get());
        inputs.push_back({std::move(file), std::move(data)});
    }
    return publishCrop(sources, {}, product, spacing, extent, destination, stop);
}

struct SlippyRange {
    int west, south, east, north;

    [[nodiscard]] std::size_t count() const {
        return static_cast<std::size_t>(east - west + 1) * (south - north + 1);
    }
};

SlippyRange mapzenRange(Bounds extent, int zoom) {
    const auto side = 1 << zoom;
    const auto span = worldWidth / side;
    const auto first = [&](double offset) { return std::clamp(static_cast<int>(std::floor(offset / span)), 0, side - 1); };
    const auto last = [&](double offset) { return std::clamp(static_cast<int>(std::ceil(offset / span)) - 1, 0, side - 1); };
    return {first(extent.west + halfWorld), last(halfWorld - extent.south),
            last(extent.east + halfWorld), first(halfWorld - extent.north)};
}

std::vector<NativeTile> mapzenTiles(SlippyRange range, int zoom) {
    const auto span = worldWidth / (1 << zoom);
    std::vector<NativeTile> tiles;
    for (int y = range.north; y <= range.south; ++y) {
        for (int x = range.west; x <= range.east; ++x) {
            const auto west = x * span - halfWorld;
            const auto north = halfWorld - y * span;
            tiles.push_back({std::string(mapzenHost) + std::to_string(zoom) + '/' + std::to_string(x) + '/' +
                             std::to_string(y) + ".tif", {west, north - span, west + span, north}});
        }
    }
    return tiles;
}

std::string degreeLabel(int value, bool longitude) {
    std::array<char, 24> label{};
    const char cardinal = longitude ? (value < 0 ? 'W' : 'E') : (value < 0 ? 'S' : 'N');
    std::snprintf(label.data(), label.size(), "%c%0*d.00", cardinal, longitude ? 3 : 2, std::abs(value));
    return label.data();
}

class CogNetworkOptions {
public:
    CogNetworkOptions() : previous_(CPLGetThreadLocalConfigOptions()) {
        CPLSetThreadLocalConfigOption("GDAL_DISABLE_READDIR_ON_OPEN", "EMPTY_DIR");
        CPLSetThreadLocalConfigOption("GDAL_HTTP_CONNECTTIMEOUT", "10");
        CPLSetThreadLocalConfigOption("GDAL_HTTP_TIMEOUT", "15");
        CPLSetThreadLocalConfigOption("GDAL_HTTP_MAX_RETRY", "0");
        CPLSetThreadLocalConfigOption("GDAL_INGESTED_BYTES_AT_OPEN", "65536");
    }
    ~CogNetworkOptions() { CPLSetThreadLocalConfigOptions(previous_.List()); }

    CogNetworkOptions(const CogNetworkOptions&) = delete;
    CogNetworkOptions& operator=(const CogNetworkOptions&) = delete;

private:
    CPLStringList previous_;
};

NativeRaster openNativeCog(const NativeTile& tile, TerrainProduct product, GDALDataType type, Point& spacing,
                            const fs::path& destination, std::stop_token stop, const AuxiliaryReliefFetch& fetch) {
    NativeRaster result;
    std::string path = "/vsicurl/" + tile.url;
    if (fetch) {
        result.file = std::make_unique<StagedFile>(destination);
        if (!fetch(tile.url, result.file->path(), stop)) return {};
        path = result.file->path().string();
    }
    if (stop.stop_requested()) return {};
    constexpr std::array drivers{"GTiff", static_cast<const char*>(nullptr)};
    const CPLErrorStateBackuper previousError;
    const CPLErrorHandlerPusher quietErrors(CPLQuietErrorHandler);
    CPLErrorReset();
    result.data.reset(static_cast<GDALDataset*>(GDALOpenEx(path.c_str(),
        GDAL_OF_RASTER | GDAL_OF_READONLY | GDAL_OF_VERBOSE_ERROR, drivers.data(), nullptr, nullptr)));
    const bool nasadem = product == TerrainProduct::nasadem;
    if (!result.data) {
        const std::string_view error = CPLGetLastErrorMsg();
        // NASADEM's public bucket uses 404 for missing land granules.
        if (nasadem && !fetch && CPLGetLastErrorNo() == CPLE_HttpResponse &&
            (error == "HTTP response code: 404" || error.starts_with("HTTP response code: 404 - "))) {
            // Older GDAL releases cache absence without its HTTP status.
            if (GDAL_VERSION_NUM < GDAL_COMPUTE_VERSION(3, 10, 0)) VSICurlPartialClearCache(path.c_str());
            return {};
        }
        const auto message = "Cannot open elevation COG " + tile.url + ": " + std::string(error);
        // /vsicurl/ also caches temporary HTTP failures. The next scheduled
        // attempt must be able to contact the origin again.
        if (!fetch) VSICurlPartialClearCache(path.c_str());
        if (stop.stop_requested()) return {};
        throw std::runtime_error(message);
    }
    if (stop.stop_requested()) return {};
    if (result.data->GetRasterCount() != 1 || result.data->GetRasterBand(1)->GetRasterDataType() != type ||
        !sameExtent(*result.data, tile, product, spacing.x, spacing.y)) {
        throw std::runtime_error("Unexpected elevation COG " + tile.url);
    }
    if (nasadem) {
        int hasNoData{};
        const auto noData = result.data->GetRasterBand(1)->GetNoDataValue(&hasNoData);
        if (!hasNoData || noData != -32768) throw std::runtime_error("Unexpected NASADEM NoData value in " + tile.url);
    }
    return result;
}

} // namespace

bool downloadMapzenRelief(Bounds bounds, int chartZoom, const fs::path& destination, std::stop_token stop,
                          const AuxiliaryReliefFetch& fetch) {
    validateRequest(bounds, chartZoom);
    if (bounds.south >= maximumLatitude || bounds.north <= -maximumLatitude || stop.stop_requested()) return false;
    const auto southwest = mercator(bounds.west, bounds.south);
    const auto northeast = mercator(bounds.east, bounds.north);
    const Bounds extent{southwest.x, southwest.y, northeast.x, northeast.y};
    auto zoom = std::clamp(chartZoom - 1, 0, 14);
    auto range = mapzenRange(extent, zoom);
    while (range.count() > 4 && zoom > 0) range = mapzenRange(extent, --zoom);
    if (writeCrop(mapzenTiles(range, zoom), TerrainProduct::mapzen, extent, destination, stop, fetch)) return true;
    if (zoom <= 4 || stop.stop_requested()) return false;

    // Higher S3 levels have missing tiles. A coarse complete-area crop can
    // still be useful, at its own pixel spacing and without stretching it.
    zoom = std::min(7, zoom - 1);
    return writeCrop(mapzenTiles(mapzenRange(extent, zoom), zoom), TerrainProduct::mapzen, extent, destination, stop, fetch);
}

bool downloadSrtmRelief(Bounds bounds, int chartZoom, const fs::path& destination, std::stop_token stop,
                        const AuxiliaryReliefFetch& fetch) {
    validateRequest(bounds, chartZoom);
    if (stop.stop_requested() || bounds.south >= 60 || bounds.north <= -56) return false;
    if (bounds.east - bounds.west > 2 || bounds.north - bounds.south > 2) {
        throw std::invalid_argument("SRTM crops are limited to two degrees per axis");
    }
    const bool fine = chartZoom >= 11;
    const auto product = fine ? TerrainProduct::srtm30 : TerrainProduct::srtm90;
    const auto directory = fine ? "earth_relief_01s_g/" : "earth_relief_03s_g/";
    std::vector<NativeTile> tiles;
    for (int lat = std::max(-56, static_cast<int>(std::floor(bounds.south))); lat < std::min(60.0, bounds.north); ++lat) {
        for (int lon = static_cast<int>(std::floor(bounds.west)); lon < bounds.east; ++lon) {
            std::array<char, 48> name{};
            std::snprintf(name.data(), name.size(), "%c%02d%c%03d.SRTMGL%d.jp2", lat < 0 ? 'S' : 'N', std::abs(lat),
                          lon < 0 ? 'W' : 'E', std::abs(lon), fine ? 1 : 3);
            tiles.push_back({std::string(srtmHost) + directory + name.data(),
                             {static_cast<double>(lon), static_cast<double>(lat), lon + 1.0, lat + 1.0}});
        }
    }
    return writeCrop(tiles, product, bounds, destination, stop, fetch);
}

bool downloadNasademRelief(Bounds bounds, const fs::path& destination, std::stop_token stop,
                           const AuxiliaryReliefFetch& fetch) {
    validateRequest(bounds, 0);
    if (stop.stop_requested() || bounds.south >= 61 || bounds.north <= -56) return false;
    if (bounds.east - bounds.west > 2 || bounds.north - bounds.south > 2) {
        throw std::invalid_argument("NASADEM crops are limited to two degrees per axis");
    }
    constexpr auto product = TerrainProduct::nasadem;
    registerGdalDrivers();
    const CogNetworkOptions network;
    std::vector<NativeRaster> inputs;
    std::vector<GDALDatasetH> heights;
    Point spacing{};
    for (int lat = std::max(-56, static_cast<int>(std::floor(bounds.south))); lat < std::min(61.0, bounds.north); ++lat) {
        for (int lon = static_cast<int>(std::floor(bounds.west)); lon < bounds.east; ++lon) {
            if (stop.stop_requested()) return false;
            std::array<char, 48> name{};
            std::snprintf(name.data(), name.size(), "NASADEM_HGT_%c%02d%c%03d.tif", lat < 0 ? 's' : 'n',
                          std::abs(lat), lon < 0 ? 'w' : 'e', std::abs(lon));
            const NativeTile tile{std::string(nasademHost) + name.data(),
                                  {static_cast<double>(lon), static_cast<double>(lat), lon + 1.0, lat + 1.0}};
            auto height = openNativeCog(tile, product, GDT_Int16, spacing, destination, stop, fetch);
            if (!height.data) continue;
            heights.push_back(height.data.get());
            inputs.push_back(std::move(height));
        }
    }
    return publishCrop(heights, {}, product, spacing, bounds, destination, stop);
}

bool downloadAw3d30Relief(Bounds bounds, const fs::path& destination, std::stop_token stop,
                         const AuxiliaryReliefFetch& fetch) {
    validateRequest(bounds, 0);
    if (bounds.east - bounds.west > 2 || bounds.north - bounds.south > 2) {
        throw std::invalid_argument("AW3D30 crops are limited to two degrees per axis");
    }
    if (stop.stop_requested()) return false;
    registerGdalDrivers();
    const CogNetworkOptions network;
    std::vector<NativeRaster> inputs;
    std::vector<GDALDatasetH> heights, masks;
    Point spacing{};
    for (int lon = static_cast<int>(std::floor(bounds.west)); lon < bounds.east; ++lon) {
        const auto west = degreeLabel(lon, true), east = degreeLabel(lon + 1, true);
        const auto folder = std::string(alosHost) + west + '-' + east + '/';
        for (int lat = static_cast<int>(std::floor(bounds.south)); lat < bounds.north; ++lat) {
            if (stop.stop_requested()) return false;
            const auto south = degreeLabel(lat, false), north = degreeLabel(lat + 1, false);
            const auto itemUrl = folder + south + '-' + north + ".json";
            const auto name = west + '-' + south + '-' + east + '-' + north;
            const auto heightName = name + "-DSM.tiff", maskName = name + "-MSK.tiff";
            const Bounds tile{static_cast<double>(lon), static_cast<double>(lat), lon + 1.0, lat + 1.0};

            StagedFile item(destination);
            const auto available = fetch ? fetch(itemUrl, item.path(), stop) :
                fetchTile(itemUrl, item.path(), stop, 64U << 10);
            if (stop.stop_requested()) return false;
            if (!available) continue;
            CPLJSONDocument document;
            if (fs::file_size(item.path()) > 64U << 10 || !document.Load(item.path().string())) {
                throw std::runtime_error("Invalid JAXA AW3D30 granule metadata");
            }
            const auto granule = document.GetRoot();
            const auto extent = granule.GetArray("bbox");
            const auto assets = granule.GetObj("assets");
            if (granule.GetString("collection") != alosCollection || extent.Size() != 4 ||
                extent[0].ToDouble() != tile.west || extent[1].ToDouble() != tile.south ||
                extent[2].ToDouble() != tile.east || extent[3].ToDouble() != tile.north ||
                assets.GetObj("DSM").GetString("href") != "./" + heightName ||
                assets.GetObj("MSK").GetString("href") != "./" + maskName) {
                throw std::runtime_error("Unexpected coverage or assets in JAXA AW3D30 granule metadata");
            }

            auto height = openNativeCog({folder + heightName, tile}, TerrainProduct::aw3d30, GDT_Int16,
                                        spacing, destination, stop, fetch);
            auto mask = openNativeCog({folder + maskName, tile}, TerrainProduct::aw3d30, GDT_Byte, spacing,
                                      destination, stop, fetch);
            if (stop.stop_requested()) return false;
            if (!height.data || !mask.data) throw std::runtime_error("Missing raster in a published JAXA AW3D30 granule");
            heights.push_back(height.data.get());
            masks.push_back(mask.data.get());
            inputs.push_back(std::move(height));
            inputs.push_back(std::move(mask));
        }
    }
    return publishCrop(heights, std::move(masks), TerrainProduct::aw3d30, spacing, bounds, destination, stop);
}

} // namespace chart
