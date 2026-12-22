/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "relief/noaa_crm_relief.hpp"

#include "downloader/http_fetch.hpp"
#include "downloader/downloads.hpp"
#include "cache/cache_file.hpp"
#include "util/gdal_registration.hpp"
#include "util/gdal_write.hpp"

#include <cpl_error.h>
#include <cpl_string.h>
#include <cpl_vsi.h>
#include <gdal_priv.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;

struct Volume {
    const char* name;
    Bounds bounds;
    const char* datum;
    float noData;
    std::uint64_t archiveBytes;
    bool tiledArchive{};
};

// NOAA's catalog names the Central Pacific as volume 7 and the Northwest
// Pacific as volume 8. Bounds and fill values come from each NCSS descriptor.
constexpr std::array volumes{
    Volume{"crm_vol1_2023", {-77., 39., -65., 46.}, "EGM2008", -99999.F, 1324076523},
    Volume{"crm_vol7_2025", {-127., 37., -120.75, 44.}, "EGM2008", -99999.F, 1149694240},
    Volume{"crm_vol8_2025", {-127., 44., -121.75, 49.}, "EGM2008", -99999.F, 1150469021},
    Volume{"crm_vol9_2023", {-68., 17., -64.25, 19.}, "NOAA_CRM_PUERTO_RICO_MSL", -99999.F, 202896430, true},
    Volume{"crm_vol10_2023", {-161., 18., -153.5, 23.}, "NOAA_CRM_HAWAII_MSL", -9999.F, 638578812, true}
};
constexpr double cellsPerDegree = 3600;
constexpr int maxCropSide = 256;
constexpr std::size_t maxResponseBytes = 300 * 1024;
constexpr float missing = std::numeric_limits<float>::quiet_NaN();

Bounds intersect(Bounds a, Bounds b) {
    return {std::max(a.west, b.west), std::max(a.south, b.south),
            std::min(a.east, b.east), std::min(a.north, b.north)};
}

double area(Bounds bounds) {
    if (bounds.west >= bounds.east || bounds.south >= bounds.north) return 0;
    return (bounds.east - bounds.west) * (bounds.north - bounds.south);
}

struct Axis {
    int first;
    int last;
    int sourceFirst;
    int stride;
    int degreeOffset;

    [[nodiscard]] int size() const { return 1 + (last - first) / stride; }
    [[nodiscard]] double center(int index) const {
        return (first + index * stride + 0.5) / cellsPerDegree - degreeOffset;
    }
    [[nodiscard]] std::string query() const {
        return "%5B" + std::to_string(first - sourceFirst) + ':' + std::to_string(stride) + ':' +
               std::to_string(last - sourceFirst) + "%5D";
    }
};

struct Part {
    const Volume* volume;
    Axis x, y;
};

Axis clippedAxis(double low, double high, double sourceLow, double sourceHigh, int stride, int degreeOffset) {
    const int firstNative = static_cast<int>(std::lround((sourceLow + degreeOffset) * cellsPerDegree));
    const int lastNative = static_cast<int>(std::lround((sourceHigh + degreeOffset) * cellsPerDegree)) - 1;
    const int firstWanted = (static_cast<int>(std::floor(((low + degreeOffset) * cellsPerDegree - 0.5) / stride))
                             - 1) * stride;
    const int lastWanted = (static_cast<int>(std::ceil(((high + degreeOffset) * cellsPerDegree - 0.5) / stride))
                            + 1) * stride;
    // Keep every part of a multi-volume crop on the same one-arc-second
    // lattice after striding, even when the volume's origin differs.
    return {std::max(firstWanted, (firstNative + stride - 1) / stride * stride),
            std::min(lastWanted, lastNative / stride * stride), firstNative, stride, degreeOffset};
}

std::vector<Part> selection(Bounds geographic) {
    const Volume* primary = nullptr;
    double largestArea = 0.0;
    for (const auto& volume : volumes) {
        const auto overlap = area(intersect(volume.bounds, geographic));
        if (overlap > largestArea) {
            primary = &volume;
            largestArea = overlap;
        }
    }
    if (!primary) return {};

    const auto datum = std::string_view(primary->datum);
    Bounds clipped;
    for (const auto& volume : volumes) {
        const auto overlap = intersect(volume.bounds, geographic);
        if (volume.datum == datum && area(overlap) > 0) clipped.merge(overlap);
    }
    const auto span = std::max(clipped.east - clipped.west, clipped.north - clipped.south);
    const int stride = std::max(1, static_cast<int>(std::ceil(span * cellsPerDegree / (maxCropSide - 6))));
    std::vector<Part> result;
    for (const auto& volume : volumes) {
        const auto overlap = intersect(volume.bounds, geographic);
        if (volume.datum != datum || area(overlap) == 0) continue;
        auto x = clippedAxis(overlap.west, overlap.east, volume.bounds.west, volume.bounds.east, stride, 180);
        auto y = clippedAxis(overlap.south, overlap.north, volume.bounds.south, volume.bounds.north, stride, 90);
        if (x.first <= x.last && y.first <= y.last) result.push_back({&volume, x, y});
    }
    return result;
}

std::string cropUrl(const Part& part) {
    return "https://www.ngdc.noaa.gov/thredds/dodsC/crm/cudem/" + std::string(part.volume->name) +
           ".nc.dods?z" + part.y.query() + part.x.query();
}

std::uint32_t word(std::span<const std::uint8_t>& bytes) {
    const auto value = (std::uint32_t(bytes[0]) << 24) | (std::uint32_t(bytes[1]) << 16) |
                       (std::uint32_t(bytes[2]) << 8) | std::uint32_t(bytes[3]);
    bytes = bytes.subspan(4);
    return value;
}

void expectCount(std::span<const std::uint8_t>& bytes, std::uint32_t size) {
    const auto count = word(bytes);
    const auto xdrCount = word(bytes);
    if (count != size || xdrCount != size) throw std::runtime_error("Unexpected NOAA CRM array length");
}

std::vector<float> decodeCrop(std::span<const std::uint8_t> bytes, const Part& part, std::stop_token stop) {
    if (bytes.empty()) throw std::runtime_error("Empty NOAA CRM DAP2 crop");
    const auto width = part.x.size(), height = part.y.size();
    const auto samples = static_cast<std::size_t>(width) * height;
    const std::string_view header(reinterpret_cast<const char*>(bytes.data()), std::min<std::size_t>(4096, bytes.size()));
    constexpr std::string_view marker = "\nData:\n";
    const auto headerSize = header.find(marker);
    if (headerSize == std::string_view::npos) throw std::runtime_error("Missing NOAA CRM DAP2 data header");
    std::string schema;
    for (const char character : header.substr(0, headerSize)) {
        if (character != ' ' && character != '\n' && character != '\r' && character != '\t') schema += character;
    }
    const auto rows = std::to_string(height), columns = std::to_string(width);
    const auto expected = "Dataset{Grid{ARRAY:Float32z[lat=" + rows + "][lon=" + columns +
        "];MAPS:Float64lat[lat=" + rows + "];Float64lon[lon=" + columns + "];}z;}crm/cudem/" +
        part.volume->name + ".nc;";
    bytes = bytes.subspan(headerSize + marker.size());
    const auto expectedSize = 3 * 8 + samples * 4 + static_cast<std::size_t>(width + height) * 8;
    if (schema != expected || bytes.size() != expectedSize) {
        throw std::runtime_error("Unexpected NOAA CRM DAP2 schema or cropped size");
    }
    expectCount(bytes, static_cast<std::uint32_t>(samples));
    std::vector<float> cells(samples, missing);
    // The source latitude axis runs south to north. The result stores
    // rows north to south, as required by the GeoTIFF transform.
    for (int y = height - 1; y >= 0; --y) {
        if (stop.stop_requested()) return {};
        for (int x = 0; x < width; ++x) {
            const auto z = std::bit_cast<float>(word(bytes));
            if (std::isfinite(z) && z != part.volume->noData && std::abs(z) <= 12'000) {
                cells[static_cast<std::size_t>(y) * width + x] = z;
            }
        }
    }
    for (const auto axis : {part.y, part.x}) {
        expectCount(bytes, static_cast<std::uint32_t>(axis.size()));
        for (int i = 0; i < axis.size(); ++i) {
            const auto high = std::uint64_t(word(bytes)) << 32;
            const auto sample = std::bit_cast<double>(high | word(bytes));
            // The legacy Hawaiian grid has rounding below one millionth
            // of a degree. Reject translated, reordered or irregular axes.
            if (!(std::abs(sample - axis.center(i)) < 1e-6)) {
                throw std::runtime_error("NOAA CRM crop is off its published sampling lattice");
            }
        }
    }
    return cells;
}

struct ArchiveWindow {
    int x, y, width, height;
};

ArchiveWindow knownArchiveWindow(const Part& part) {
    const auto height = static_cast<int>(std::lround((part.volume->bounds.north - part.volume->bounds.south) *
                                                     cellsPerDegree));
    return {part.x.first - part.x.sourceFirst, height - 1 - (part.y.last - part.y.sourceFirst),
            1 + part.x.last - part.x.first, 1 + part.y.last - part.y.first};
}

bool boundedArchiveWindow(const ArchiveWindow& window) {
    constexpr std::size_t maxDecodedCells = 512 * 1024;
    constexpr int tileSide = 256, maxTiles = 16;
    const auto tileCount = [](int origin, int length) {
        return 1 + (origin + length - 1) / tileSide - origin / tileSide;
    };
    return static_cast<std::size_t>(window.width) * window.height <= maxDecodedCells &&
           tileCount(window.x, window.width) * tileCount(window.y, window.height) <= maxTiles;
}

class ArchiveOptions {
public:
    ArchiveOptions() : previous_(CPLGetThreadLocalConfigOptions()) {
        CPLSetThreadLocalConfigOption("GDAL_DISABLE_READDIR_ON_OPEN", "EMPTY_DIR");
        CPLSetThreadLocalConfigOption("GDAL_PAM_ENABLED", "NO");
        CPLSetThreadLocalConfigOption("GDAL_HTTP_CONNECTTIMEOUT", "7");
        CPLSetThreadLocalConfigOption("GDAL_HTTP_TIMEOUT", "18");
        CPLSetThreadLocalConfigOption("GDAL_HTTP_MAX_RETRY", "0");
    }
    ~ArchiveOptions() { CPLSetThreadLocalConfigOptions(previous_.List()); }
    ArchiveOptions(const ArchiveOptions&) = delete;
    ArchiveOptions& operator=(const ArchiveOptions&) = delete;

private:
    CPLStringList previous_;
};

std::vector<float> readArchive(const Part& part, ArchiveWindow window, std::stop_token stop,
                               const fs::path& directory = {}) {
    if (stop.stop_requested()) return {};
    registerGdalDrivers();
    const ArchiveOptions options;
    const auto name = std::string(part.volume->name) + ".tif";
    const auto sourceUrl = "https://www.ngdc.noaa.gov/mgg/coastal/crm/data/geotiff/cudem/" + name;
    const auto local = directory / name;
    if (!directory.empty() && !fs::exists(local)) {
        const auto bytes = part.volume->archiveBytes;
        downloadChartPackage(sourceUrl, local, bytes, [bytes](const fs::path& path) {
            if (fs::file_size(path) != bytes) throw std::runtime_error("Changed NOAA CRM archive size");
        }, stop, {}, 1800, nullptr, {}, true);
    }
    const auto url = directory.empty() ? fs::path("/vsicurl/" + sourceUrl) : local;
    const char* allowed[]{"GTiff", nullptr};
    const Dataset raster(static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(url).c_str(), GDAL_OF_RASTER, allowed, nullptr, nullptr)),
                         &GDALClose);
    if (!raster && directory.empty()) VSICurlPartialClearCache(platform::narrow(url).c_str());
    if (stop.stop_requested()) return {};
    if (!raster) throw RetryableDownloadError("Cannot open the NOAA CRM tiled archive");
    const auto& bounds = part.volume->bounds;
    const auto width = std::lround((bounds.east - bounds.west) * cellsPerDegree);
    const auto height = std::lround((bounds.north - bounds.south) * cellsPerDegree);
    const auto* reference = raster->GetSpatialRef();
    if (!reference || raster->GetRasterCount() != 1 ||
        raster->GetRasterXSize() != width || raster->GetRasterYSize() != height) {
        throw std::runtime_error("Unexpected NOAA CRM tiled archive grid");
    }
    OGRSpatialReference source(*reference), wgs84;
    wgs84.SetWellKnownGeogCS("WGS84");
    wgs84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    source.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    auto* band = raster->GetRasterBand(1);
    int blockWidth = 0, blockHeight = 0, hasNoData = 0;
    band->GetBlockSize(&blockWidth, &blockHeight);
    const auto noData = band->GetNoDataValue(&hasNoData);
    std::array<double, 6> transform{};
    constexpr double spacing = 1. / cellsPerDegree;
    const bool strips = !directory.empty() && !part.volume->tiledArchive && blockWidth == width && blockHeight == 1;
    if (source.StripVertical() != OGRERR_NONE || !source.IsSame(&wgs84) ||
        band->GetRasterDataType() != GDT_Float32 || (!strips && (blockWidth != 256 || blockHeight != 256)) ||
        !hasNoData || noData != part.volume->noData || band->GetScale() != 1 || band->GetOffset() != 0 ||
        raster->GetGeoTransform(transform.data()) != CE_None ||
        !(std::abs(transform[0] - bounds.west) < 1e-7 && std::abs(transform[3] - bounds.north) < 1e-7 &&
          std::abs(transform[1] - spacing) < 1e-10 && std::abs(transform[5] + spacing) < 1e-10) ||
        transform[2] != 0 || transform[4] != 0) {
        throw std::runtime_error("NOAA CRM tiled archive differs from the verified layout");
    }
    if (!directory.empty()) {
        // Read only the selected native rows. Never allocate the whole
        // unstrided window or let GDAL interpolate or choose an overview.
        std::vector<float> row(window.width);
        std::vector<float> result(static_cast<std::size_t>(part.x.size()) * part.y.size(), missing);
        for (int y = 0; y < part.y.size(); ++y) {
            if (stop.stop_requested()) return {};
            if (band->RasterIO(GF_Read, window.x, window.y + y * part.y.stride, window.width, 1,
                               row.data(), window.width, 1, GDT_Float32, 0, 0, nullptr) != CE_None)
                throw std::runtime_error("Cannot read local NOAA CRM archive row");
            for (int x = 0; x < part.x.size(); ++x) {
                const auto value = row[x * part.x.stride];
                if (std::isfinite(value) && value != noData && std::abs(value) <= 12'000)
                    result[static_cast<std::size_t>(y) * part.x.size() + x] = value;
            }
        }
        return result;
    }
    std::vector<float> native(static_cast<std::size_t>(window.width) * window.height);
    GDALRasterIOExtraArg io;
    INIT_RASTERIO_EXTRA_ARG(io);
    io.pfnProgress = [](double, const char*, void* data) {
        return static_cast<int>(!static_cast<const std::stop_token*>(data)->stop_requested());
    };
    io.pProgressData = &stop;
    const auto read = band->RasterIO(GF_Read, window.x, window.y, window.width, window.height,
                                     native.data(), window.width, window.height, GDT_Float32, 0, 0, &io);
    if (read != CE_None) VSICurlPartialClearCache(platform::narrow(url).c_str());
    if (stop.stop_requested()) return {};
    if (read != CE_None) throw RetryableDownloadError("Cannot read the bounded NOAA CRM archive tile window");
    std::vector<float> cells(static_cast<std::size_t>(part.x.size()) * part.y.size(), missing);
    for (int y = 0; y < part.y.size(); ++y) {
        if (stop.stop_requested()) return {};
        for (int x = 0; x < part.x.size(); ++x) {
            const auto value = native[static_cast<std::size_t>(y * part.y.stride) * window.width + x * part.x.stride];
            if (std::isfinite(value) && value != noData && std::abs(value) <= 12'000) {
                cells[static_cast<std::size_t>(y) * part.x.size() + x] = value;
            }
        }
    }
    return cells;
}

void writeCrop(const fs::path& destination, const Axis& x, const Axis& y, const char* datum,
               const std::string& attribution, std::span<float> data) {
    registerGdalDrivers();
    auto* tiff = GetGDALDriverManager()->GetDriverByName("GTiff");
    const char* options[]{"COMPRESS=DEFLATE", "PREDICTOR=3", nullptr};
    Dataset raster(tiff ? tiff->Create(chart::platform::narrow(destination).c_str(), x.size(), y.size(), 1, GDT_Float32, options) : nullptr,
                   &GDALClose);
    if (!raster) throw std::runtime_error("Cannot create NOAA CRM raster");
    const double spacing = x.stride / cellsPerDegree;
    std::array transform{x.center(0) - spacing * 0.5, spacing, 0.,
                         y.center(y.size() - 1) + spacing * 0.5, 0., -spacing};
    OGRSpatialReference geographic;
    if (geographic.importFromEPSG(4326) != OGRERR_NONE) throw std::runtime_error("Cannot identify NOAA CRM CRS");
    geographic.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    auto* band = raster->GetRasterBand(1);
    if (raster->SetSpatialRef(&geographic) != CE_None ||
        raster->SetGeoTransform(transform.data()) != CE_None ||
        raster->SetMetadataItem("VERTICAL_DATUM", datum) != CE_None ||
        raster->SetMetadataItem("SOURCE", attribution.c_str()) != CE_None ||
        band->SetNoDataValue(missing) != CE_None || band->SetUnitType("m") != CE_None ||
        band->RasterIO(GF_Write, 0, 0, x.size(), y.size(), data.data(), x.size(), y.size(),
                       GDT_Float32, 0, 0, nullptr) != CE_None) {
        throw std::runtime_error("Cannot write NOAA CRM raster");
    }
    if (!finalizeGdalWrite(raster)) throw std::runtime_error("Cannot finalize NOAA CRM raster");
}

bool materializeCrop(Bounds geographic, const fs::path& destination, std::stop_token stop,
                     const noaa_crm_detail::CropFetch& fetch, bool permitTiledArchive,
                     const fs::path& directory = {}) {
    if (stop.stop_requested()) return false;
    if (!geographic.valid() || geographic.west < -180 || geographic.east > 180 ||
        geographic.south < -90 || geographic.north > 90) {
        throw std::invalid_argument("NOAA CRM needs non-wrapping geographic bounds");
    }
    const auto parts = selection(geographic);
    if (parts.empty()) return false;
    auto x = parts.front().x;
    auto y = parts.front().y;
    for (const auto& part : parts) {
        x.first = std::min(x.first, part.x.first);
        x.last = std::max(x.last, part.x.last);
        y.first = std::min(y.first, part.y.first);
        y.last = std::max(y.last, part.y.last);
    }
    const auto width = x.size(), height = y.size();
    if (width > maxCropSide || height > maxCropSide) throw std::runtime_error("NOAA CRM crop exceeds its grid limit");
    std::vector<float> cells(static_cast<std::size_t>(width) * height, missing);
    bool covered = false;
    auto attribution = std::string("NOAA NCEI Coastal Relief Model");
    const auto response = destination.parent_path() / "noaa-crm-window.dods";
    for (const auto& part : parts) {
        if (stop.stop_requested()) return false;
        std::vector<float> partCells;
        if (!directory.empty()) {
            partCells = readArchive(part, knownArchiveWindow(part), stop, directory);
        } else {
            try {
                fetch(cropUrl(part), response, stop);
            } catch (const RetryableDownloadError&) {
                if (stop.stop_requested()) return false;
                const auto window = knownArchiveWindow(part);
                if (!permitTiledArchive || !part.volume->tiledArchive || !boundedArchiveWindow(window)) throw;
                partCells = readArchive(part, window, stop);
            }
            if (stop.stop_requested()) return false;
            if (partCells.empty()) partCells = decodeCrop(readWholeFile(response, maxResponseBytes), part, stop);
        }
        if (stop.stop_requested()) return false;
        const auto left = (part.x.first - x.first) / x.stride;
        const auto top = (y.last - part.y.last) / y.stride;
        for (int j = 0; j < part.y.size(); ++j) {
            if (stop.stop_requested()) return false;
            for (int i = 0; i < part.x.size(); ++i) {
                const auto value = partCells[static_cast<std::size_t>(j) * part.x.size() + i];
                if (std::isfinite(value)) {
                    cells[static_cast<std::size_t>(top + j) * width + left + i] = value;
                    covered = true;
                }
            }
        }
        attribution += ' ';
        attribution += part.volume->name;
    }
    if (!covered || stop.stop_requested()) return false;
    writeCrop(destination, x, y, parts.front().volume->datum, attribution, cells);
    return !stop.stop_requested();
}

} // namespace

bool noaaCrmMayCover(Bounds geographic) {
    if (!geographic.valid() || geographic.west >= geographic.east || geographic.south >= geographic.north) {
        return false;
    }
    const auto span = geographic.east - geographic.west;
    return std::ranges::any_of(volumes, [&](const auto& volume) {
        const auto& bounds = volume.bounds;
        if (geographic.south >= bounds.north || geographic.north <= bounds.south) return false;
        if (span >= 360) return true;
        // The planner can retain an unwrapped viewport across the dateline.
        // Compare the closest world copy before it expands into source tiles.
        const auto center = std::remainder(geographic.west, 360.) + span * 0.5;
        const auto separation = std::abs(std::remainder(center - bounds.center().x, 360.));
        return separation < (span + bounds.east - bounds.west) * 0.5;
    });
}

bool noaa_crm_detail::downloadCrop(Bounds geographic, const fs::path& destination, std::stop_token stop,
                                  const CropFetch& fetch) {
    return materializeCrop(geographic, destination, stop, fetch, false);
}

bool noaa_crm_detail::packCrop(Bounds geographic, const fs::path& destination, std::stop_token stop,
                               const fs::path& directory) {
    if (directory.empty()) throw std::invalid_argument("Missing NOAA CRM staging directory");
    return materializeCrop(geographic, destination, stop, {}, false, directory);
}

bool downloadNoaaCrmRelief(Bounds geographic, const fs::path& destination, std::stop_token stop) {
    try {
        return materializeCrop(geographic, destination, stop,
            [](std::string_view url, const fs::path& response, std::stop_token active) {
                fetchHttps(std::string(url), response, maxResponseBytes, active, 45);
            }, true);
    } catch (const DownloadCanceled&) {
        return false;
    }
}

} // namespace chart
