/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/regional_relief.hpp"

#include "downloader/http_fetch.hpp"
#include "relief/regional_relief_grid.hpp"
#include "util/gdal_registration.hpp"

#include <cpl_error.h>
#include <cpl_json.h>
#include <cpl_minixml.h>
#include <cpl_string.h>
#include <cpl_vsi.h>
#include <gdal_priv.h>
#include <gdalwarper.h>
#include <ogrsf_frmts.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;
using Xml = std::unique_ptr<CPLXMLNode, decltype(&CPLDestroyXMLNode)>;

constexpr std::string_view blueTopoHost = "https://noaa-ocs-nationalbathymetry-pds.s3.amazonaws.com/";
constexpr std::string_view blueTopoKey = "BlueTopo/_BlueTopo_Tile_Scheme/BlueTopo_Tile_Scheme";
constexpr float missing = std::numeric_limits<float>::quiet_NaN();
constexpr std::size_t maxSourceTiles = 64;

struct Tile {
    std::string raster;
    std::string catalogue;
    int resolution;
};

template<class Index>
struct ProviderCatalogue {
    Index index;
    bool stale{};
};

bool missingSurveyCoverage(bool stale, std::string_view provider, std::stop_token stop) {
    if (stale && !stop.stop_requested()) {
        throw RetryableDownloadError(std::string(provider) + " catalogue refresh is needed to confirm missing coverage");
    }
    return false;
}

class ThreadConfig {
public:
    ThreadConfig() : saved_(CPLGetThreadLocalConfigOptions()) {
        CPLSetThreadLocalConfigOption("GDAL_DISABLE_READDIR_ON_OPEN", "EMPTY_DIR");
        CPLSetThreadLocalConfigOption("GDAL_PAM_ENABLED", "NO");
        CPLSetThreadLocalConfigOption("GDAL_HTTP_CONNECTTIMEOUT", "8");
        CPLSetThreadLocalConfigOption("GDAL_HTTP_TIMEOUT", "20");
        CPLSetThreadLocalConfigOption("GDAL_HTTP_MAX_RETRY", "0");
    }
    ~ThreadConfig() { CPLSetThreadLocalConfigOptions(saved_.List()); }
    ThreadConfig(const ThreadConfig&) = delete;
    ThreadConfig& operator=(const ThreadConfig&) = delete;

private:
    CPLStringList saved_;
};

bool safeKey(std::string_view key) {
    constexpr std::string_view alphabet =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/_.-";
    return !key.empty() && key.find("..") == key.npos && key.find_first_not_of(alphabet) == key.npos;
}

bool safeTileUrl(std::string_view url, std::string_view suffix) {
    return url.starts_with(blueTopoHost) && url.substr(blueTopoHost.size()).starts_with("BlueTopo/") &&
           safeKey(url.substr(blueTopoHost.size())) && url.ends_with(suffix);
}

bool geographicCrop(Bounds bounds) {
    return bounds.west >= -180 && bounds.east <= 180 && bounds.south >= -90 && bounds.north <= 90 &&
           bounds.west < bounds.east && bounds.south < bounds.north;
}

template<class Integer>
bool parseInteger(std::string_view value, Integer& parsed) {
    if (value.empty()) return false;
    Integer exact{};
    const auto last = value.data() + value.size();
    const auto [end, error] = std::from_chars(value.data(), last, exact);
    if (error != std::errc{} || end != last) return false;
    parsed = exact;
    return true;
}

Dataset openCatalogue(const fs::path& file) {
    const char* drivers[]{"GPKG", nullptr};
    return {static_cast<GDALDataset*>(GDALOpenEx(file.c_str(), GDAL_OF_VECTOR, drivers, nullptr, nullptr)), &GDALClose};
}

bool validCatalogue(GDALDataset* catalogue) {
    if (!catalogue || catalogue->GetLayerCount() != 1) return false;
    auto* layer = catalogue->GetLayer(0);
    if (!layer || !layer->GetSpatialRef()) return false;
    OGRSpatialReference wgs84;
    wgs84.SetWellKnownGeogCS("WGS84");
    wgs84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    const auto* schema = layer->GetLayerDefn();
    return schema && layer->GetSpatialRef()->IsSame(&wgs84) &&
           schema->GetFieldIndex("GeoTIFF_Link") >= 0 && schema->GetFieldIndex("RAT_Link") >= 0 &&
           schema->GetFieldIndex("Resolution") >= 0;
}

std::string latestCatalogueKey(const fs::path& listing) {
    const Xml document(CPLParseXMLFile(listing.c_str()), &CPLDestroyXMLNode);
    const auto* list = CPLGetXMLNode(document.get(), "=ListBucketResult");
    if (!list || std::string_view(CPLGetXMLValue(list, "IsTruncated", "")) != "false") {
        throw std::runtime_error("BlueTopo returned an incomplete tile index listing");
    }
    std::string key, timestamp;
    for (const auto* item = list->psChild; item; item = item->psNext) {
        if (item->eType != CXT_Element || std::string_view(item->pszValue) != "Contents") continue;
        const std::string_view candidate = CPLGetXMLValue(item, "Key", "");
        const std::string_view modified = CPLGetXMLValue(item, "LastModified", "");
        if (candidate.starts_with(blueTopoKey) && candidate.ends_with(".gpkg") && safeKey(candidate) &&
            modified > timestamp) {
            key = candidate;
            timestamp = modified;
        }
    }
    if (key.empty()) throw std::runtime_error("BlueTopo tile index was not found");
    return key;
}

ProviderCatalogue<Dataset> loadCatalogue(const fs::path& cache, const fs::path& staging, std::stop_token stop) {
    const auto file = cache / "relief-v1" / "provider-index" / "bluetopo.gpkg";
    std::error_code error;
    const auto lastWrite = fs::last_write_time(file, error);
    Dataset previous(nullptr, &GDALClose);
    if (!error) {
        previous = openCatalogue(file);
        if (!validCatalogue(previous.get())) previous.reset();
        else if (fs::file_time_type::clock::now() - lastWrite < std::chrono::hours(24)) return {std::move(previous)};
    }
    try {
        const auto listing = staging / "bluetopo-list.xml";
        fetchHttps(std::string(blueTopoHost) + "?list-type=2&prefix=" + std::string(blueTopoKey) + "&max-keys=32",
                   listing, 64 * 1024, stop, 30);
        const auto pending = staging / "bluetopo-index.gpkg";
        fetchHttps(std::string(blueTopoHost) + latestCatalogueKey(listing), pending, 32 * 1024 * 1024, stop, 90);
        auto downloaded = openCatalogue(pending);
        if (!validCatalogue(downloaded.get())) throw std::runtime_error("Invalid BlueTopo tile index");
        downloaded.reset();
        if (stop.stop_requested()) return {std::move(previous)};
        fs::create_directories(file.parent_path());
        fs::rename(pending, file);
        return {openCatalogue(file)};
    } catch (const std::exception&) {
        if (stop.stop_requested()) return {std::move(previous)};
        if (previous) return {std::move(previous), true};
        throw;
    }
}

std::optional<std::vector<Tile>> intersectingTiles(GDALDataset& catalogue, Bounds bounds, std::stop_token stop) {
    auto* layer = catalogue.GetLayer(0);
    layer->SetSpatialFilterRect(bounds.west, bounds.south, bounds.east, bounds.north);
    layer->ResetReading();
    const auto* schema = layer->GetLayerDefn();
    const auto link = schema->GetFieldIndex("GeoTIFF_Link");
    const auto rat = schema->GetFieldIndex("RAT_Link");
    const auto spacing = schema->GetFieldIndex("Resolution");
    std::vector<Tile> tiles;
    for (auto&& feature : *layer) {
        if (stop.stop_requested()) return {};
        const std::string_view raster = feature->GetFieldAsString(link);
        const std::string_view table = feature->GetFieldAsString(rat);
        std::string_view resolution = feature->GetFieldAsString(spacing);
        if (!safeTileUrl(raster, ".tiff") || !safeTileUrl(table, ".tiff.aux.xml") ||
            !table.starts_with(raster) || !resolution.ends_with('m')) continue;
        resolution.remove_suffix(1);
        int metres = 0;
        if (!parseInteger(resolution, metres) || metres <= 0) continue;
        tiles.push_back({std::string(raster), std::string(table), metres});
        // Overview tiles spanning too many sources are served by global relief.
        if (tiles.size() > maxSourceTiles) return {};
    }
    std::ranges::sort(tiles, [](const Tile& a, const Tile& b) {
        return a.resolution == b.resolution ? a.raster < b.raster : a.resolution < b.resolution;
    });
    return tiles;
}

// Only use BlueTopo contributor IDs with measured bathymetric coverage.
// Generalized/interpolated cells are deliberately left for the global layer.
std::vector<int> measuredContributors(const fs::path& catalogue) {
    const Xml document(CPLParseXMLFile(catalogue.c_str()), &CPLDestroyXMLNode);
    const auto* pam = CPLGetXMLNode(document.get(), "=PAMDataset");
    const CPLXMLNode* table = nullptr;
    for (const auto* band = pam ? pam->psChild : nullptr; band; band = band->psNext) {
        if (band->eType == CXT_Element && std::string_view(band->pszValue) == "PAMRasterBand" &&
            std::string_view(CPLGetXMLValue(band, "band", "")) == "3") {
            table = CPLGetXMLNode(band, "GDALRasterAttributeTable");
            break;
        }
    }
    int idColumn = -1, measuredColumn = -1;
    for (const auto* field = table ? table->psChild : nullptr; field; field = field->psNext) {
        if (field->eType != CXT_Element || std::string_view(field->pszValue) != "FieldDefn") continue;
        const std::string_view name = CPLGetXMLValue(field, "Name", "");
        const auto readIndex = [&](int& column) {
            if (column >= 0 || !parseInteger(CPLGetXMLValue(field, "index", ""), column) || column < 0) {
                throw std::runtime_error("Invalid BlueTopo quality table column");
            }
        };
        if (name == "value") readIndex(idColumn);
        if (name == "bathy_coverage") readIndex(measuredColumn);
    }
    if (idColumn < 0 || measuredColumn < 0 || idColumn == measuredColumn) {
        throw std::runtime_error("Invalid BlueTopo quality table");
    }
    std::vector<int> contributors;
    for (const auto* row = table->psChild; row; row = row->psNext) {
        if (row->eType != CXT_Element || std::string_view(row->pszValue) != "Row") continue;
        int id = -1, column = 0;
        bool validId = false, measured = false;
        for (const auto* field = row->psChild; field; field = field->psNext) {
            if (field->eType != CXT_Element || std::string_view(field->pszValue) != "F") continue;
            if (column == idColumn) validId = parseInteger(CPLGetXMLValue(field, "", ""), id);
            if (column == measuredColumn) measured = std::string_view(CPLGetXMLValue(field, "", "")) == "1";
            ++column;
        }
        if (validId && id >= 0 && measured) contributors.push_back(id);
    }
    std::ranges::sort(contributors);
    return contributors;
}

Dataset openBlueTopo(const std::string& url) {
    const char* drivers[]{"GTiff", nullptr};
    const auto vsi = "/vsicurl/" + url;
    Dataset source(static_cast<GDALDataset*>(GDALOpenEx(vsi.c_str(), GDAL_OF_RASTER, drivers, nullptr, nullptr)),
                   &GDALClose);
    const auto* datum = source ? source->GetMetadataItem("VERTICALDATUMWKT") : nullptr;
    if (!source || source->GetRasterCount() != 3 || !source->GetSpatialRef() || !datum ||
        !std::string_view(datum).starts_with("VERTCRS[\"navd88\"")) {
        throw std::runtime_error("BlueTopo raster needs three bands in NAVD 88");
    }
    return source;
}

void configureGrid(GDALDataset& dataset, Bounds bounds, const OGRSpatialReference& wgs84, int side) {
    std::array transform{bounds.west, (bounds.east - bounds.west) / side, 0.0,
                         bounds.north, 0.0, (bounds.south - bounds.north) / side};
    if (dataset.SetGeoTransform(transform.data()) != CE_None || dataset.SetSpatialRef(&wgs84) != CE_None) {
        throw std::runtime_error("Cannot set the BlueTopo crop georeference");
    }
    for (int i = 1; i <= dataset.GetRasterCount(); ++i) {
        if (dataset.GetRasterBand(i)->SetNoDataValue(missing) != CE_None) {
            throw std::runtime_error("Cannot set the BlueTopo crop no-data value");
        }
    }
}

bool warpBands(GDALDataset& source, GDALDataset& target, int side, std::stop_token stop) {
    CPLStringList transformerOptions;
    // Keep native heights. Only reproject horizontal coordinates.
    OGRSpatialReference sourceCrs(*source.GetSpatialRef());
    if (sourceCrs.StripVertical() != OGRERR_NONE) throw std::runtime_error("Invalid regional horizontal reference");
    char* wkt = nullptr;
    if (sourceCrs.exportToWkt(&wkt) != OGRERR_NONE || !wkt) {
        CPLFree(wkt);
        throw std::runtime_error("Cannot identify regional horizontal reference");
    }
    transformerOptions.SetNameValue("SRC_SRS", wkt);
    CPLFree(wkt);
    const std::unique_ptr<void, decltype(&GDALDestroyGenImgProjTransformer)> transform(
        GDALCreateGenImgProjTransformer2(&source, &target, transformerOptions.List()), GDALDestroyGenImgProjTransformer);
    if (!transform) throw std::runtime_error("Cannot transform regional horizontal coordinates");

    const std::unique_ptr<GDALWarpOptions, decltype(&GDALDestroyWarpOptions)> options(
        GDALCreateWarpOptions(), GDALDestroyWarpOptions);
    options->hSrcDS = &source;
    options->hDstDS = &target;
    options->eResampleAlg = GRA_NearestNeighbour;
    options->dfWarpMemoryLimit = 8 * 1024 * 1024;
    GDALWarpInitDefaultBandMapping(options.get(), source.GetRasterCount());
    int hasNoData = 0;
    const double noData = source.GetRasterBand(1)->GetNoDataValue(&hasNoData);
    GDALWarpInitSrcNoDataReal(options.get(), hasNoData ? noData : missing);
    GDALWarpInitDstNoDataReal(options.get(), missing);
    options->papszWarpOptions = CSLSetNameValue(options->papszWarpOptions, "INIT_DEST", "NO_DATA");
    options->pfnTransformer = GDALGenImgProjTransform;
    options->pTransformerArg = transform.get();
    options->pfnProgress = [](double, const char*, void* user) {
        return !static_cast<const std::stop_token*>(user)->stop_requested() ? 1 : 0;
    };
    options->pProgressArg = &stop;
    GDALWarpOperation warp;
    const bool ok = warp.Initialize(options.get()) == CE_None && warp.ChunkAndWarpImage(0, 0, side, side) == CE_None;
    if (stop.stop_requested()) return false;
    if (!ok) throw std::runtime_error("Cannot read regional raster window");
    return true;
}

int cropSide(Bounds bounds, int nativeMeters) {
    constexpr int maximumSide = 300;
    constexpr double metresPerDegree = 111'319.49;
    const double latitude = bounds.center().y * std::numbers::pi / 180.0;
    const double width = (bounds.east - bounds.west) * metresPerDegree * std::cos(latitude);
    const double height = (bounds.north - bounds.south) * metresPerDegree;
    return static_cast<int>(std::clamp(std::floor(std::min(width, height) / nativeMeters),
                                       2.0, static_cast<double>(maximumSide)));
}

struct EmodnetGrid {
    std::string_view name;
    Bounds bounds;
};

constexpr std::array emodnetGrids{
    EmodnetGrid{"bathymetry_dtm_2024", {-36., 15., 43., 90.}},
    EmodnetGrid{"bathymetry_dtm_carib_2024", {-70.5, 11., -59.5, 19.}}
};
constexpr std::string_view emodnetServer = "https://erddap.emodnet.eu/erddap/griddap/";
constexpr std::array<std::string_view, 4> emodnetVariables{
    "elevation", "value_count", "interpolation_flag", "cdi_index"
};

std::string emodnetSubset(const regional_detail::EmodnetWindow& window, const EmodnetGrid& grid) {
    const auto indices = [](const regional_detail::EmodnetAxis& axis) {
        return "%5B" + std::to_string(axis.first) + ':' + std::to_string(axis.stride) + ':' +
               std::to_string(axis.stop) + "%5D";
    };
    const auto crop = indices(window.latitude) + indices(window.longitude);
    auto query = std::string(emodnetServer) + std::string(grid.name) + ".nc?";
    for (const auto name : emodnetVariables) {
        if (name != emodnetVariables.front()) query += ',';
        query += name;
        query += crop;
    }
    return query;
}

Dataset openEmodnetBand(const fs::path& path, std::string_view variable) {
    const char* drivers[]{"netCDF", nullptr};
    const auto name = "NETCDF:\"" + path.string() + "\":" + std::string(variable);
    Dataset dataset(static_cast<GDALDataset*>(GDALOpenEx(name.c_str(), GDAL_OF_RASTER, drivers, nullptr, nullptr)),
                    &GDALClose);
    if (!dataset || dataset->GetRasterCount() != 1) throw std::runtime_error("Invalid EMODnet raster subset");
    return dataset;
}

template<typename Operation>
bool finishGdalWrite(Operation operation) {
    CPLErrorReset();
    // GDAL 3.6 reports flush and close errors through CPL only.
    if constexpr (std::is_void_v<decltype(operation())>) {
        operation();
    } else if (operation() != CE_None) {
        return false;
    }
    return CPLGetLastErrorType() < CE_Failure;
}

void writeCrop(const fs::path& destination, std::array<double, 6> transform, int width, int height,
               std::span<float> elevation, const char* datum, const char* source, int horizontalEpsg = 4326) {
    CPLStringList creation;
    creation.SetNameValue("COMPRESS", "DEFLATE");
    creation.SetNameValue("TILED", "YES");
    creation.SetNameValue("PREDICTOR", "3");
    auto* tiff = GetGDALDriverManager()->GetDriverByName("GTiff");
    Dataset result(tiff ? tiff->Create(destination.c_str(), width, height, 1, GDT_Float32, creation.List()) : nullptr,
                   &GDALClose);
    if (!result) throw std::runtime_error("Cannot write relief provider crop");
    OGRSpatialReference horizontal;
    if (horizontal.importFromEPSG(horizontalEpsg) != OGRERR_NONE) {
        throw std::runtime_error("Cannot look up relief provider horizontal CRS");
    }
    horizontal.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    auto* band = result->GetRasterBand(1);
    if (result->SetGeoTransform(transform.data()) != CE_None || result->SetSpatialRef(&horizontal) != CE_None ||
        result->SetMetadataItem("VERTICAL_DATUM", datum) != CE_None ||
        result->SetMetadataItem("SOURCE", source) != CE_None || band->SetNoDataValue(missing) != CE_None ||
        band->SetUnitType("m") != CE_None ||
        band->RasterIO(GF_Write, 0, 0, width, height, elevation.data(), width, height, GDT_Float32, 0, 0, nullptr) !=
            CE_None) {
        throw std::runtime_error("Cannot store relief provider crop measurements");
    }
    const bool flushed = finishGdalWrite([&] { return result->FlushCache(); });
    const bool closed = finishGdalWrite([&] { return GDALClose(result.release()); });
    if (!flushed || !closed) throw std::runtime_error("Cannot finalize relief provider crop");
}

std::string chsSubsetUrl(const regional_detail::ChsWindow& window, bool fine) {
    const auto subset = [](char axis, double lower, double upper) {
        return std::string(1, axis) + "%28" + std::to_string(lower) + ',' + std::to_string(upper) + "%29";
    };
    auto query = std::string("https://nonna-geoserver.data.chs-shc.ca/geoserver/wcs?"
                             "service=WCS&version=2.0.1&request=GetCoverage&coverageId=nonna__NONNA%20");
    query += fine ? "10" : "100";
    const auto& projected = window.bounds;
    query += "%20Coverage&subset=" + subset('X', projected.west, projected.east) +
             "&subset=" + subset('Y', projected.south, projected.north) + "&format=image/tiff";
    if (window.scaled()) {
        query += "&scalesize=i%28" + std::to_string(window.columns) + "%29,j%28" +
                 std::to_string(window.rows) + "%29";
    }
    return query;
}

bool collectChsCrop(const regional_detail::ChsWindow& window, bool fine,
                    const fs::path& destination, std::stop_token stop) {
    if (stop.stop_requested()) return false;
    const auto response = destination.parent_path() / "chs-nonna-source.tif";
    try {
        fetchHttps(chsSubsetUrl(window, fine), response, 1024 * 1024, stop, 45);
    } catch (const DownloadCanceled&) {
        return false;
    }
    if (stop.stop_requested()) return false;

    const char* drivers[]{"GTiff", nullptr};
    const Dataset source(static_cast<GDALDataset*>(GDALOpenEx(response.c_str(), GDAL_OF_RASTER, drivers,
                                                              nullptr, nullptr)), &GDALClose);
    if (!source || source->GetRasterCount() != 1) throw std::runtime_error("CHS NONNA returned an invalid raster");
    const auto width = source->GetRasterXSize();
    const auto height = source->GetRasterYSize();
    const auto* srs = source->GetSpatialRef();
    OGRSpatialReference projectedSrs;
    projectedSrs.importFromEPSG(3857);
    std::array<double, 6> transform{};
    auto* band = source->GetRasterBand(1);
    int hasNoData = 0;
    const auto noData = static_cast<float>(band->GetNoDataValue(&hasNoData));
    if (!srs || !srs->IsSame(&projectedSrs) || band->GetRasterDataType() != GDT_Float32 ||
        !hasNoData || source->GetGeoTransform(transform.data()) != CE_None ||
        !window.matches(width, height, transform)) {
        throw std::runtime_error("CHS NONNA raster has unverified format, position, lattice or coverage mask");
    }
    const auto cells = static_cast<std::size_t>(width) * height;
    std::vector<float> elevation(cells);
    if (band->RasterIO(GF_Read, 0, 0, width, height, elevation.data(), width, height,
                       GDT_Float32, 0, 0, nullptr) != CE_None) {
        throw std::runtime_error("Cannot decode CHS NONNA elevations");
    }
    bool covered = false;
    for (std::size_t i = 0; i < cells; ++i) {
        if (i % width == 0 && stop.stop_requested()) return false;
        const auto z = elevation[i];
        if (!std::isfinite(z) || z == noData || z >= 0 || z < -12'000) elevation[i] = missing;
        else covered = true;
    }
    if (!covered || stop.stop_requested()) return false;
    writeCrop(destination, transform, width, height, elevation, "CHS NONNA local Chart Datum",
              fine ? "Canadian Hydrographic Service NONNA-10" : "Canadian Hydrographic Service NONNA-100", 3857);
    return !stop.stop_requested();
}

constexpr std::string_view linzCoastalRoot =
    "https://nz-coastal.s3.ap-southeast-2.amazonaws.com/new-zealand/new-zealand/dem_1m/2193/";
constexpr int linzEpsg = 2193;
constexpr int linzSheetWidth = 24'000;
constexpr int linzSheetHeight = 36'000;

Bounds linzSheetBounds(std::string_view id) {
    // The NZTopo50 index skips I and O. Sheet AU26 starts at
    // 1,612,000 E and 6,162,000 N in the LINZ tile grid.
    constexpr std::string_view rows = "ABCDEFGHJKLMNPQRSTUVWXYZ";
    int column = 0;
    if (id.size() != 4 || !parseInteger(id.substr(2), column) || column < 0) return {};
    const auto group = rows.find(id[0]);
    const auto row = rows.find(id[1]);
    if (group == rows.npos || row == rows.npos) return {};
    const auto west = 1'612'000.0 + (column - 26) * linzSheetWidth;
    const auto north = 6'162'000.0 -
        (static_cast<double>(group * rows.size() + row) - rows.find('U')) * linzSheetHeight;
    return {west, north - linzSheetHeight, west + linzSheetWidth, north};
}

bool linzCatalogue(const fs::path& file, CPLJSONDocument& document) {
    if (!document.Load(file.string())) return false;
    const auto object = document.GetRoot();
    return object.GetString("id") == "01JXTPWYDWTP9TRXV5CTW6MTCX" &&
           object.GetString("license") == "CC-BY-4.0" && object.GetArray("links").IsValid();
}

ProviderCatalogue<CPLJSONDocument> loadLinzCatalogue(const fs::path& cache, const fs::path& staging, std::stop_token stop) {
    const auto file = cache / "relief-v1" / "provider-index" / "linz-coastal.json";
    std::error_code error;
    const auto updated = fs::last_write_time(file, error);
    CPLJSONDocument previous;
    const bool valid = !error && linzCatalogue(file, previous);
    if (valid && fs::file_time_type::clock::now() - updated < std::chrono::hours(24)) return {std::move(previous)};
    try {
        const auto pending = staging / "linz-coastal-collection.json";
        fetchHttps(std::string(linzCoastalRoot) + "collection.json", pending, 256 * 1024, stop, 30);
        CPLJSONDocument fetched;
        if (!linzCatalogue(pending, fetched)) throw std::runtime_error("LINZ coastal collection has an invalid index");
        if (stop.stop_requested()) return {std::move(previous)};
        fs::create_directories(file.parent_path());
        fs::rename(pending, file);
        return {std::move(fetched)};
    } catch (const std::exception&) {
        if (stop.stop_requested()) return {std::move(previous)};
        if (valid) return {std::move(previous), true};
        throw;
    }
}

Bounds projectBounds(Bounds geographic, int epsg) {
    OGRSpatialReference wgs84, target;
    wgs84.importFromEPSG(4326);
    if (target.importFromEPSG(epsg) != OGRERR_NONE) throw std::runtime_error("Unknown regional horizontal CRS");
    wgs84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    target.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    const std::unique_ptr<OGRCoordinateTransformation, decltype(&OGRCoordinateTransformation::DestroyCT)> project(
        OGRCreateCoordinateTransformation(&wgs84, &target), &OGRCoordinateTransformation::DestroyCT);
    Bounds result;
    if (!project || !project->TransformBounds(geographic.west, geographic.south, geographic.east, geographic.north,
                                              &result.west, &result.south, &result.east, &result.north, 9) ||
        !result.valid()) {
        throw std::runtime_error("Cannot project regional relief footprint");
    }
    return result;
}

bool readLinzSheet(std::string_view id, Bounds tile, Bounds projected, double dx, double dy, int width, int height,
                   std::span<float> output, std::stop_token stop) {
    const auto x = regional_detail::linzOutputRange(projected.west, dx, width, tile.west, linzSheetWidth);
    const auto y = regional_detail::linzOutputRange(-projected.north, dy, height, -tile.north, linzSheetHeight);
    if (x.count <= 0 || y.count <= 0 || stop.stop_requested()) return false;
    const auto url = "/vsicurl/" + std::string(linzCoastalRoot) + std::string(id) + ".tiff";
    const char* drivers[]{"GTiff", nullptr};
    const Dataset source(static_cast<GDALDataset*>(GDALOpenEx(url.c_str(), GDAL_OF_RASTER, drivers, nullptr, nullptr)),
                         &GDALClose);
    if (!source || source->GetRasterCount() != 1 || source->GetRasterXSize() != linzSheetWidth ||
        source->GetRasterYSize() != linzSheetHeight) {
        throw std::runtime_error("LINZ coastal elevation asset has an invalid raster grid");
    }
    OGRSpatialReference nztm;
    nztm.importFromEPSG(linzEpsg);
    nztm.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    const auto* reference = source->GetSpatialRef();
    const std::array expected{tile.west, 1., 0., tile.north, 0., -1.};
    std::array<double, 6> transform{};
    auto* band = source->GetRasterBand(1);
    int hasMask = 0;
    const float noData = static_cast<float>(band->GetNoDataValue(&hasMask));
    if (!reference || !reference->IsSame(&nztm) || source->GetGeoTransform(transform.data()) != CE_None ||
        transform != expected || band->GetRasterDataType() != GDT_Float32 || !hasMask || noData != -9999) {
        throw std::runtime_error("LINZ coastal elevation asset disagrees with the published NZTopo50 grid");
    }
    // Choose a COG overview at the requested resolution across the entire
    // crop, including a sheet that contributes just one edge row or column.
    const double maxXStep = width == 1 ? std::max(dx, dy) : dx;
    const double maxYStep = height == 1 ? std::max(dx, dy) : dy;
    auto* sampled = band;
    for (int i = 0; i < band->GetOverviewCount(); ++i) {
        auto* overview = band->GetOverview(i);
        if (!overview || overview->GetXSize() <= 0 || overview->GetYSize() <= 0 ||
            overview->GetRasterDataType() != GDT_Float32) continue;
        const auto xStep = static_cast<double>(linzSheetWidth) / overview->GetXSize();
        const auto yStep = static_cast<double>(linzSheetHeight) / overview->GetYSize();
        if (xStep <= maxXStep && yStep <= maxYStep &&
            overview->GetXSize() <= sampled->GetXSize() && overview->GetYSize() <= sampled->GetYSize()) {
            sampled = overview;
        }
    }
    const auto sourceColumn = [&](int column) {
        return regional_detail::linzSourceCell(projected.west, dx, x.first + column, tile.west,
                                               linzSheetWidth, sampled->GetXSize());
    };
    const auto sourceRow = [&](int row) {
        return regional_detail::linzSourceCell(-projected.north, dy, y.first + row, -tile.north,
                                               linzSheetHeight, sampled->GetYSize());
    };
    const int x0 = sourceColumn(0), y0 = sourceRow(0);
    const int w = 1 + sourceColumn(x.count - 1) - x0;
    const int h = 1 + sourceRow(y.count - 1) - y0;
    const auto cells = static_cast<std::size_t>(w) * h;
    if (cells > 1'100'000) throw std::runtime_error("LINZ coastal raster window exceeds its decode budget");
    std::vector<float> samples(cells);
    GDALRasterIOExtraArg request;
    INIT_RASTERIO_EXTRA_ARG(request);
    request.pfnProgress = [](double, const char*, void* data) {
        return static_cast<int>(!static_cast<const std::stop_token*>(data)->stop_requested());
    };
    request.pProgressData = &stop;
    const auto read = sampled->RasterIO(GF_Read, x0, y0, w, h, samples.data(), w, h,
                                        GDT_Float32, 0, 0, &request);
    if (stop.stop_requested()) return false;
    if (read != CE_None) throw std::runtime_error("Cannot decode LINZ coastal elevation raster window");
    bool any = false;
    for (int row = 0; row < y.count; ++row) {
        if (stop.stop_requested()) return false;
        const auto inputRow = static_cast<std::size_t>(sourceRow(row) - y0) * w;
        for (int column = 0; column < x.count; ++column) {
            const auto value = samples[inputRow + sourceColumn(column) - x0];
            if (!std::isfinite(value) || value == noData || value >= 0 || value < -12'000) continue;
            output[static_cast<std::size_t>(y.first + row) * width + x.first + column] = value;
            any = true;
        }
    }
    return any;
}

constexpr int ibcsoEpsg = 9354;
constexpr double ibcsoSpacing = 500.;
constexpr std::string_view ibcsoCog =
    "/vsicurl/https://data.source.coop/ausantarctic/ibcso/annual-2025/cog/";

std::vector<float> readIbcsoBand(std::string_view name, GDALDataset& target, int side, std::stop_token stop) {
    const auto url = std::string(ibcsoCog) + std::string(name);
    const char* drivers[]{"GTiff", nullptr};
    const Dataset source(static_cast<GDALDataset*>(GDALOpenEx(url.c_str(), GDAL_OF_RASTER, drivers, nullptr, nullptr)),
                         &GDALClose);
    if (!source || source->GetRasterCount() != 1 || source->GetRasterXSize() != 19'200 ||
        source->GetRasterYSize() != 19'200) throw std::runtime_error("IBCSO COG has an invalid raster grid");
    auto* band = source->GetRasterBand(1);
    const auto* srs = source->GetSpatialRef();
    int hasMask = 0, blockWidth = 0, blockHeight = 0;
    const auto mask = band->GetNoDataValue(&hasMask);
    band->GetBlockSize(&blockWidth, &blockHeight);
    std::array<double, 6> transform{};
    constexpr std::array expected{-4'800'000., ibcsoSpacing, 0., 4'800'000., 0., -ibcsoSpacing};
    if (!srs || !srs->IsSame(target.GetSpatialRef()) || source->GetGeoTransform(transform.data()) != CE_None ||
        transform != expected || band->GetRasterDataType() != GDT_Int16 || !hasMask || mask != -32'768 ||
        blockWidth > 512 || blockHeight > 512) throw std::runtime_error("IBCSO COG differs from the published layout");
    if (!warpBands(*source, target, side, stop)) return {};
    std::vector<float> samples(static_cast<std::size_t>(side) * side);
    if (target.GetRasterBand(1)->RasterIO(GF_Read, 0, 0, side, side, samples.data(), side, side,
                                          GDT_Float32, 0, 0, nullptr) != CE_None) {
        throw std::runtime_error("Cannot read the bounded IBCSO raster window");
    }
    return samples;
}

} // namespace

bool downloadBlueTopoRelief(const fs::path& cache, Bounds bounds, const fs::path& destination, std::stop_token stop) {
    if (stop.stop_requested()) return false;
    if (!geographicCrop(bounds)) {
        throw std::invalid_argument("BlueTopo crop needs a non-wrapping geographic bounds");
    }
    registerGdalDrivers();
    const ThreadConfig threadConfig;
    const auto staging = destination.parent_path();
    auto catalogue = loadCatalogue(cache, staging, stop);
    if (stop.stop_requested()) return false;
    if (!validCatalogue(catalogue.index.get())) throw std::runtime_error("Cannot reopen BlueTopo tile index");
    const auto tiles = intersectingTiles(*catalogue.index, bounds, stop);
    if (!tiles || stop.stop_requested()) return false;
    if (tiles->empty()) return missingSurveyCoverage(catalogue.stale, "BlueTopo", stop);

    const int side = cropSide(bounds, tiles->front().resolution);
    const auto samples = static_cast<std::size_t>(side) * side;
    OGRSpatialReference wgs84;
    wgs84.SetWellKnownGeogCS("WGS84");
    wgs84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    auto* memoryDriver = GetGDALDriverManager()->GetDriverByName("MEM");
    Dataset target(memoryDriver ? memoryDriver->Create("", side, side, 3, GDT_Float32, nullptr) : nullptr, &GDALClose);
    if (!target) throw std::runtime_error("Cannot allocate BlueTopo crop");
    configureGrid(*target, bounds, wgs84, side);

    std::vector<float> elevation(samples, missing);
    std::vector<float> uncertainty(samples, std::numeric_limits<float>::infinity());
    std::vector<float> tileElevation(samples), tileUncertainty(samples), tileContributor(samples);
    const std::array bands{tileElevation.data(), tileUncertainty.data(), tileContributor.data()};
    bool covered = false;
    for (const auto& tile : *tiles) {
        if (stop.stop_requested()) return false;
        const auto tablePath = staging / "bluetopo-rat.xml";
        try {
            fetchHttps(tile.catalogue, tablePath, 8 * 1024 * 1024, stop, 30);
        } catch (const DownloadCanceled&) {
            return false;
        }
        const auto measured = measuredContributors(tablePath);
        if (measured.empty()) continue;
        auto source = openBlueTopo(tile.raster);
        if (!warpBands(*source, *target, side, stop)) return false;
        for (int band = 1; band <= 3; ++band) {
            if (target->GetRasterBand(band)->RasterIO(GF_Read, 0, 0, side, side, bands[band - 1],
                                                     side, side, GDT_Float32, 0, 0, nullptr) != CE_None) {
                throw std::runtime_error("Cannot decode BlueTopo crop band");
            }
        }
        for (std::size_t i = 0; i < samples; ++i) {
            if (i % side == 0 && stop.stop_requested()) return false;
            const float contributor = tileContributor[i];
            if (!std::isfinite(tileElevation[i]) || !std::isfinite(tileUncertainty[i]) || tileUncertainty[i] < 0 ||
                tileUncertainty[i] >= uncertainty[i] || !(contributor >= 0 && contributor <= 16'777'216) ||
                std::floor(contributor) != contributor ||
                !std::ranges::binary_search(measured, static_cast<int>(contributor))) continue;
            elevation[i] = tileElevation[i];
            uncertainty[i] = tileUncertainty[i];
            covered = true;
        }
    }
    if (!covered || stop.stop_requested()) return missingSurveyCoverage(catalogue.stale, "BlueTopo", stop);

    std::array<double, 6> transform{};
    if (target->GetGeoTransform(transform.data()) != CE_None) throw std::runtime_error("Invalid BlueTopo crop grid");
    writeCrop(destination, transform, side, side, elevation, "NAVD88", "NOAA Office of Coast Survey BlueTopo");
    return !stop.stop_requested();
}

bool downloadEmodnetRelief(Bounds bounds, const fs::path& destination, std::stop_token stop) {
    if (stop.stop_requested()) return false;
    if (!geographicCrop(bounds)) throw std::invalid_argument("EMODnet crop needs non-wrapping geographic bounds");
    const auto grid = std::ranges::find_if(emodnetGrids, [&](const EmodnetGrid& candidate) {
        const auto area = candidate.bounds;
        return bounds.west < area.east && bounds.east > area.west &&
               bounds.south < area.north && bounds.north > area.south;
    });
    if (grid == emodnetGrids.end()) return false;
    const auto window = regional_detail::emodnetWindow(bounds, grid->bounds);
    registerGdalDrivers();
    const auto subset = destination.parent_path() / "emodnet-observations.nc";
    try {
        fetchHttps(emodnetSubset(window, *grid), subset, 3 * 1024 * 1024, stop, 45);
    } catch (const DownloadCanceled&) {
        return false;
    }
    if (stop.stop_requested()) return false;

    const auto source = openEmodnetBand(subset, emodnetVariables[0]);
    const auto width = source->GetRasterXSize();
    const auto height = source->GetRasterYSize();
    std::array<double, 6> transform{};
    constexpr int maximumSide = 300;
    const auto* datum = source->GetMetadataItem("elevation#long_name");
    const auto* units = source->GetMetadataItem("elevation#units");
    const auto* version = source->GetMetadataItem("NC_GLOBAL#references");
    const auto* projection = source->GetMetadataItem("NC_GLOBAL#grid_mapping_epsg_code");
    if (width < 1 || width > maximumSide || height < 1 || height > maximumSide ||
        source->GetGeoTransform(transform.data()) != CE_None ||
        !window.matches(width, height, transform) ||
        !projection || std::string_view(projection) != "EPSG:4326" ||
        !datum || std::string_view(datum) != "Elevation relative to Lowest Astronomical Tide datum" ||
        !units || std::string_view(units) != "m" ||
        !version || std::string_view(version).find("cf51df64-56f9-4a99-b1aa-36b8d7b743a1") == std::string_view::npos) {
        throw std::runtime_error("EMODnet crop has unverified geometry, units or datum");
    }
    const auto samples = static_cast<std::size_t>(width) * height;
    std::vector<float> elevation(samples);
    std::vector<std::int32_t> count(samples), flags(samples), references(samples);
    const auto read = [&](GDALDataset& gridBand, void* destinationData, GDALDataType type) {
        std::array<double, 6> bandTransform{};
        if (gridBand.GetRasterXSize() != width || gridBand.GetRasterYSize() != height ||
            gridBand.GetGeoTransform(bandTransform.data()) != CE_None || bandTransform != transform ||
            gridBand.GetRasterBand(1)->RasterIO(GF_Read, 0, 0, width, height, destinationData, width, height,
                                               type, 0, 0, nullptr) != CE_None) {
            throw std::runtime_error("Cannot decode co-located EMODnet quality and elevation samples");
        }
    };
    read(*source, elevation.data(), GDT_Float32);
    read(*openEmodnetBand(subset, emodnetVariables[1]), count.data(), GDT_Int32);
    read(*openEmodnetBand(subset, emodnetVariables[2]), flags.data(), GDT_Int32);
    read(*openEmodnetBand(subset, emodnetVariables[3]), references.data(), GDT_Int32);

    bool covered = false;
    for (std::size_t i = 0; i < samples; ++i) {
        if (i % width == 0 && stop.stop_requested()) return false;
        // Exclude extrapolation, land, and observations without source metadata.
        if (!(std::isfinite(elevation[i]) && elevation[i] < 0 && count[i] > 0 && flags[i] == 0 &&
              references[i] >= 0)) elevation[i] = missing;
        else covered = true;
    }
    if (!covered || stop.stop_requested()) return false;
    writeCrop(destination, transform, width, height, elevation, "EMODnet DTM 2024 LAT", "EMODnet Bathymetry Consortium");
    return !stop.stop_requested();
}

bool downloadChsNonnaRelief(Bounds bounds, const fs::path& destination, std::stop_token stop) {
    if (stop.stop_requested()) return false;
    if (!geographicCrop(bounds)) throw std::invalid_argument("CHS NONNA needs non-wrapping geographic bounds");
    const auto lower = mercator(bounds.west, bounds.south);
    const auto upper = mercator(bounds.east, bounds.north);
    const Bounds projected{lower.x, lower.y, upper.x, upper.y};
    if (projected.south >= projected.north) return false;
    registerGdalDrivers();
    const auto fine = regional_detail::chsWindow(projected, regional_detail::chsFine);
    if (!fine.scaled() && collectChsCrop(fine, true, destination, stop)) return true;
    return collectChsCrop(regional_detail::chsWindow(projected, regional_detail::chsOverview),
                          false, destination, stop);
}

bool downloadLinzCoastalRelief(const fs::path& cache, Bounds bounds, const fs::path& destination, std::stop_token stop) {
    if (stop.stop_requested()) return false;
    if (!geographicCrop(bounds)) throw std::invalid_argument("LINZ coastal relief needs non-wrapping geographic bounds");
    registerGdalDrivers();
    const ThreadConfig threadConfig;
    const auto projected = projectBounds(bounds, linzEpsg);
    const auto catalogue = loadLinzCatalogue(cache, destination.parent_path(), stop);
    if (stop.stop_requested()) return false;
    std::vector<std::pair<std::string, Bounds>> tiles;
    for (const auto& item : catalogue.index.GetRoot().GetArray("links")) {
        if (stop.stop_requested()) return false;
        if (item.GetString("rel") != "item") continue;
        const auto path = item.GetString("href");
        if (path.size() != 11 || !path.starts_with("./") || !path.ends_with(".json")) continue;
        const auto id = path.substr(2, 4);
        const auto tile = linzSheetBounds(id);
        if (tile.valid() && tile.intersects(projected)) tiles.emplace_back(id, tile);
    }
    // Keep overview requests bounded. The next refinement can request the
    // finer tiles once its scene covers fewer source sheets.
    if (tiles.size() > 9) return false;
    if (tiles.empty()) return missingSurveyCoverage(catalogue.stale, "LINZ", stop);
    const double eastSpan = projected.east - projected.west;
    const double northSpan = projected.north - projected.south;
    constexpr int maximum = 256;
    const double targetSpacing = std::max(1., std::max(eastSpan, northSpan) / maximum);
    const int width = std::max(1, static_cast<int>(std::ceil(eastSpan / targetSpacing)));
    const int height = std::max(1, static_cast<int>(std::ceil(northSpan / targetSpacing)));
    const double dx = eastSpan / width;
    const double dy = northSpan / height;
    std::vector<float> elevation(static_cast<std::size_t>(width) * height, missing);
    bool any = false;
    for (const auto& [id, tile] : tiles) {
        if (stop.stop_requested()) return false;
        any |= readLinzSheet(id, tile, projected, dx, dy, width, height, elevation, stop);
    }
    if (!any || stop.stop_requested()) return missingSurveyCoverage(catalogue.stale, "LINZ", stop);
    writeCrop(destination, {projected.west, dx, 0., projected.north, 0., -dy}, width, height, elevation,
              "NZVD2016", "Toitu Te Whenua Land Information New Zealand coastal LiDAR DEM", linzEpsg);
    return !stop.stop_requested();
}

bool downloadIbcsoRelief(Bounds bounds, const fs::path& destination, std::stop_token stop) {
    if (stop.stop_requested()) return false;
    if (!geographicCrop(bounds)) throw std::invalid_argument("IBCSO relief needs non-wrapping geographic bounds");
    if (bounds.south >= -50.) return false;
    bounds.north = std::min(bounds.north, -50.);
    registerGdalDrivers();
    const ThreadConfig threadConfig;
    const auto projected = projectBounds(bounds, ibcsoEpsg);
    const auto width = projected.east - projected.west;
    const auto height = projected.north - projected.south;
    if (width <= 0 || height <= 0 || std::max(width, height) > 600'000.) return false;
    const int side = static_cast<int>(std::clamp(std::floor(std::min(width, height) / ibcsoSpacing), 2., 256.));
    OGRSpatialReference polar;
    if (polar.importFromEPSG(ibcsoEpsg) != OGRERR_NONE) throw std::runtime_error("Unknown IBCSO CRS");
    polar.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    auto* memory = GetGDALDriverManager()->GetDriverByName("MEM");
    const Dataset target(memory ? memory->Create("", side, side, 1, GDT_Float32, nullptr) : nullptr, &GDALClose);
    if (!target) throw std::runtime_error("Cannot allocate IBCSO crop");
    configureGrid(*target, projected, polar, side);

    // The compilation's TID 10–14 are direct sounding types. Keep native
    // categorical values when aligning these to the seafloor sample grid.
    const auto surveyed = [](float code) { return code >= 10 && code <= 14; };
    const auto quality = readIbcsoBand("tid.tif", *target, side, stop);
    if (stop.stop_requested() || !std::ranges::any_of(quality, surveyed)) return false;
    auto elevation = readIbcsoBand("bed.tif", *target, side, stop);
    if (stop.stop_requested() || elevation.empty()) return false;
    bool any = false;
    for (std::size_t i = 0; i < elevation.size(); ++i) {
        if (i % side == 0 && stop.stop_requested()) return false;
        const auto z = elevation[i];
        if (!std::isfinite(z) || z >= 0 || !surveyed(quality[i])) elevation[i] = missing;
        else any = true;
    }
    if (!any || stop.stop_requested()) return false;
    std::array<double, 6> transform{};
    if (target->GetGeoTransform(transform.data()) != CE_None) throw std::runtime_error("Invalid IBCSO crop grid");
    writeCrop(destination, transform, side, side, elevation, "IBCSO 2025 approximate mean sea level",
              "International Bathymetric Chart of the Southern Ocean, annual release 2025", ibcsoEpsg);
    return !stop.stop_requested();
}

bool downloadAusBathyTopoRelief(Bounds bounds, const fs::path& destination, std::stop_token stop) {
    if (stop.stop_requested()) return false;
    if (!geographicCrop(bounds)) throw std::invalid_argument("AusBathyTopo relief needs non-wrapping geographic bounds");
    const auto window = regional_detail::ausBathyTopoWindow(bounds, ausBathyTopo2023Bounds);
    if (!window) return false;

    registerGdalDrivers();
    const ThreadConfig threadConfig;
    // Allow one short retry for transient CDN or S3 responses. Discard a
    // failed probe so a later viewport can retry this object independently.
    CPLSetThreadLocalConfigOption("GDAL_HTTP_MAX_RETRY", "1");
    CPLSetThreadLocalConfigOption("GDAL_HTTP_RETRY_DELAY", "1");
    constexpr const char* url = "/vsicurl/https://data.dea.ga.gov.au/projects/"
        "ga_ausbathytopo250m_2023/Australian_Bathymetry_and_Topography_2023_250m_MSL_cog.tif";
    const char* drivers[]{"GTiff", nullptr};
    const Dataset source(static_cast<GDALDataset*>(GDALOpenEx(url, GDAL_OF_RASTER, drivers, nullptr, nullptr)),
                         &GDALClose);
    if (!source) VSICurlPartialClearCache(url);
    if (stop.stop_requested()) return false;
    if (!source) throw std::runtime_error("Cannot open the Digital Earth Australia AusBathyTopo COG");
    if (source->GetRasterCount() != 1 || source->GetRasterXSize() != regional_detail::ausBathyTopoColumns ||
        source->GetRasterYSize() != regional_detail::ausBathyTopoRows) {
        throw std::runtime_error("AusBathyTopo COG has an invalid raster grid");
    }

    OGRSpatialReference wgs84;
    wgs84.importFromEPSG(4326);
    wgs84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    const auto* srs = source->GetSpatialRef();
    auto* band = source->GetRasterBand(1);
    int hasNoData = 0, blockWidth = 0, blockHeight = 0;
    constexpr float noData = -32'767;
    const auto advertisedNoData = band->GetNoDataValue(&hasNoData);
    band->GetBlockSize(&blockWidth, &blockHeight);
    const std::string_view unit = band->GetUnitType();
    const auto* layout = source->GetMetadataItem("LAYOUT", "IMAGE_STRUCTURE");
    constexpr auto spacing = regional_detail::ausBathyTopoSpacing;
    constexpr std::array expected{ausBathyTopo2023Bounds.west, spacing, 0., ausBathyTopo2023Bounds.north, 0., -spacing};
    std::array<double, 6> transform{};
    if (!srs || !srs->IsSame(&wgs84) || source->GetGeoTransform(transform.data()) != CE_None ||
        !std::ranges::equal(transform, expected, [](double actual, double model) {
            return std::abs(actual - model) < 1e-10;
        }) || band->GetRasterDataType() != GDT_Float32 || !hasNoData || advertisedNoData != noData ||
        (unit != "metre" && unit != "m") || band->GetScale() != 1 || band->GetOffset() != 0 ||
        !layout || std::string_view(layout) != "COG" || blockWidth != 512 || blockHeight != 512) {
        throw std::runtime_error("AusBathyTopo COG differs from the published WGS 84 elevation layout");
    }

    const auto [x, y, width, height] = *window;
    std::vector<float> elevation(static_cast<std::size_t>(width) * height);
    GDALRasterIOExtraArg request;
    INIT_RASTERIO_EXTRA_ARG(request);
    request.pfnProgress = [](double, const char*, void* data) {
        return static_cast<int>(!static_cast<const std::stop_token*>(data)->stop_requested());
    };
    request.pProgressData = &stop;
    const auto read = band->RasterIO(GF_Read, x, y, width, height, elevation.data(), width, height,
                                     GDT_Float32, 0, 0, &request);
    if (stop.stop_requested()) return false;
    if (read != CE_None) {
        VSICurlPartialClearCache(url);
        throw std::runtime_error("Cannot decode AusBathyTopo elevations");
    }
    bool covered = false;
    for (int row = 0; row < height; ++row) {
        if (stop.stop_requested()) return false;
        for (auto& value : std::span(elevation).subspan(static_cast<std::size_t>(row) * width, width)) {
            if (!std::isfinite(value) || value == noData || value < -12'000 || value > 10'000) value = missing;
            else covered = true;
        }
    }
    if (!covered || stop.stop_requested()) return false;
    transform[0] += x * transform[1];
    transform[3] += y * transform[5];
    writeCrop(destination, transform, width, height, elevation, "AusBathyTopo 2023 nominal mean sea level",
              "Beaman, R. (2023), Geoscience Australia AusBathyTopo 250m Grid, doi:10.26186/148758 (CC BY 4.0)");
    return !stop.stop_requested();
}

} // namespace chart
