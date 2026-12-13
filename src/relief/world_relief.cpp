/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/world_relief.hpp"

#include "core/navigation.hpp"
#include "downloader/downloads.hpp"
#include "downloader/http_fetch.hpp"
#include "relief/gebco_grid.hpp"
#include "relief/relief_loader.hpp"
#include "util/cache_file.hpp"
#include "util/cache_lock.hpp"
#include "util/gdal_registration.hpp"

#include <gdal_priv.h>
#include <ogr_spatialref.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <iomanip>
#include <iostream>
#include <list>
#include <mutex>
#include <numbers>
#include <sstream>
#include <thread>
#include <utility>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using Resolution = WorldReliefResolution;
using DataSet = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;

enum class ExistingGrid { reuse, verify, refresh };

constexpr std::array resolutions{Resolution::coarse, Resolution::medium, Resolution::full};
constexpr std::uint64_t threeGiB = 3ULL * 1024 * 1024 * 1024;
constexpr std::uint64_t fullLimit = 8ULL * 1024 * 1024 * 1024;
constexpr std::uint64_t gebcoNativeBytes = 7466018396ULL;
constexpr int gebcoNativeColumns = 86400;
constexpr int intervals = 32;
constexpr int knotCount = intervals + 1;
constexpr int haloCount = knotCount + 2;
constexpr std::size_t tileLimit = 64;
constexpr float missing = std::numeric_limits<float>::quiet_NaN();

fs::path gridPath(const fs::path& cache, Resolution resolution) {
    return cache / worldReliefCacheDirectory / (std::string(worldReliefResolutionName(resolution)) + ".grid");
}

fs::path downloadPart(const fs::path& destination) {
    auto part = destination;
    part += ".part";
    return part;
}

fs::path nativeDownloadPath(const fs::path& destination) {
    auto incoming = destination;
    incoming += ".download.nc";
    return incoming;
}

fs::path rejectedNativeDownloadPath(const fs::path& destination) {
    auto rejected = destination;
    rejected += ".download.invalid.nc";
    return rejected;
}

std::uint64_t regularFileBytes(const fs::path& file) {
    std::error_code error;
    if (!fs::is_regular_file(fs::symlink_status(file, error))) return 0;
    const auto bytes = fs::file_size(file, error);
    return error ? 0 : bytes;
}

int modulo(int value, int modulus) {
    const int remainder = value % modulus;
    return remainder < 0 ? remainder + modulus : remainder;
}

struct Raster {
    DataSet data{nullptr, GDALClose};
    std::array<double, 6> projection{};
    int columns{}, rows{};
    std::optional<double> noData;

    explicit Raster(const fs::path& path) {
        constexpr unsigned flags = GDAL_OF_RASTER | GDAL_OF_READONLY;
        const char* allowed[] = {"GTiff", "netCDF", nullptr};
        std::error_code error;
        if (!fs::is_regular_file(path, error)) throw std::runtime_error("World relief grid is unavailable");
        registerGdalDrivers();
        data.reset(static_cast<GDALDataset*>(GDALOpenEx(path.c_str(), flags, allowed, nullptr, nullptr)));
        if (!data) {
            // Older GDAL versions require the explicit NetCDF prefix to
            // recognize HDF5-backed data under a cache filename.
            const char* netcdf[] = {"netCDF", nullptr};
            std::ostringstream source;
            source << "NETCDF:" << std::quoted(path.string());
            const auto name = source.str();
            data.reset(static_cast<GDALDataset*>(GDALOpenEx(name.c_str(), flags, netcdf, nullptr, nullptr)));
            if (data) data->SetDescription(path.c_str());
        }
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
    [[nodiscard]] double column(double longitude) const {
        return (longitude - projection[0]) / projection[1] - 0.5;
    }

    [[nodiscard]] double row(double latitude) const {
        return std::clamp((latitude - projection[3]) / projection[5] - 0.5, 0.0, rows - 1.0);
    }

    void read(int column, int row, int width, int height, float* output, int pitch) const {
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

    [[nodiscard]] bool valid(float value) const {
        return std::isfinite(value) && (!noData || value != static_cast<float>(*noData)) &&
            value >= -12000 && value <= 10000;
    }

    void verify(std::stop_token stop = {}) const {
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
};

void checkSpace(const fs::path& directory, std::uint64_t bytes) {
    if (fs::space(directory).available < bytes) throw std::runtime_error("Insufficient disk space for world relief");
}

Raster openWorldDownload(const fs::path& path, int columns, bool native) {
    if (native && regularFileBytes(path) != gebcoNativeBytes) {
        throw std::runtime_error("Incomplete native GEBCO 2026 download");
    }
    Raster raster(path);
    if (raster.columns != columns || raster.rows != columns / 2) {
        throw std::runtime_error("Unexpected dimensions in the GEBCO 2026 world grid");
    }
    return raster;
}

void installNativeWorld(const fs::path& destination, bool refresh, const DownloadProgress& progress,
                        std::stop_token stop) {
    const auto incoming = nativeDownloadPath(destination);
    const auto rejected = rejectedNativeDownloadPath(destination);
    const auto part = downloadPart(incoming);
    const auto previousPart = downloadPart(destination);
    const auto validateBytes = [](const fs::path& candidate) {
        if (regularFileBytes(candidate) != gebcoNativeBytes) {
            throw std::runtime_error("Incomplete native GEBCO 2026 download");
        }
    };
    if (refresh) {
        discardChartDownload(incoming);
        discardChartDownload(rejected);
    }
    // Revalidate a previously rejected file in case the failure was temporary.
    // Leave it marked as rejected until a complete scan succeeds.
    const auto staged = !refresh && !fs::exists(incoming) && fs::exists(rejected) ? rejected : incoming;
    if (!fs::exists(staged)) {
        if (regularFileBytes(previousPart) && !fs::exists(part)) commitChartDownload(previousPart, part);
        const auto stored = regularFileBytes(part);
        if (stored == gebcoNativeBytes) {
            const auto checkpoint = readHttpValidator(httpValidatorFile(part));
            const bool hasVersion = (!checkpoint.etag.empty() && !checkpoint.etag.starts_with("W/")) ||
                !checkpoint.lastModified.empty();
            if (refresh || !hasVersion) {
                discardChartDownload(part);
            } else {
                commitChartDownload(part, incoming);
            }
        }
        if (!fs::exists(incoming)) {
            const auto current = refresh ? destination : fs::path{};
            constexpr auto timeoutSeconds = 4 * 60 * 60;
            if (downloadChartPackage(gebco2026GlobalUrl, incoming, gebcoNativeBytes, validateBytes,
                                     stop, current, timeoutSeconds, nullptr, progress, true) == destination) {
                // An unchanged server resource says nothing about the bytes
                // still readable at the installed path.
                try {
                    openWorldDownload(destination, gebcoNativeColumns, true).verify(stop);
                    return;
                } catch (const DownloadCanceled&) {
                    throw;
                } catch (const std::runtime_error&) {
                    if (stop.stop_requested()) throw DownloadCanceled();
                    discardChartDownload(part);
                    downloadChartPackage(gebco2026GlobalUrl, incoming, gebcoNativeBytes, validateBytes,
                                         stop, {}, timeoutSeconds, nullptr, progress, true);
                }
            }
        }
    }
    try {
        openWorldDownload(staged, gebcoNativeColumns, true).verify(stop);
    } catch (const DownloadCanceled&) {
        throw;
    } catch (const std::runtime_error& error) {
        if (stop.stop_requested()) throw DownloadCanceled();
        commitChartDownload(staged, rejected);
        throw std::runtime_error("Staged native GEBCO grid failed verification: " + std::string(error.what()) +
                                 ". Retry without --refresh to verify the retained file, or add --refresh to replace it.");
    }
    if (stop.stop_requested()) throw DownloadCanceled();
    commitChartDownload(staged, destination);
    if (staged != rejected) discardChartDownload(rejected);
    discardChartDownload(part);
    discardChartDownload(previousPart);
}

void installLevel(const fs::path& cache, Resolution resolution, bool offline, ExistingGrid policy,
                  const WorldReliefProgress& progress, std::stop_token stop) {
    const auto destination = gridPath(cache, resolution);
    std::optional<CacheLock> lock;
    if (!offline) {
        fs::create_directories(destination.parent_path());
        lock.emplace(destination.string() + ".lock", stop);
    }
    const bool pendingNative = resolution == Resolution::full && !offline &&
        (fs::exists(nativeDownloadPath(destination)) || fs::exists(rejectedNativeDownloadPath(destination)));
    if (policy != ExistingGrid::refresh && !pendingNative) {
        try {
            const Raster existing(destination);
            if (policy == ExistingGrid::verify) existing.verify(stop);
            return;
        } catch (const DownloadCanceled&) {
            throw;
        } catch (const std::runtime_error&) {
            if (offline) throw std::runtime_error("World relief " + std::string(worldReliefResolutionName(resolution)) +
                                                  " grid is missing or invalid in offline mode");
        }
    }
    DownloadProgress report;
    if (progress) report = [&](std::uint64_t bytes, std::uint64_t total) { progress(resolution, bytes, total); };
    if (resolution == Resolution::full) {
        installNativeWorld(destination, policy == ExistingGrid::refresh, report, stop);
        return;
    }
    const auto stride = resolution == Resolution::coarse ? 64U : 16U;
    const auto url = gebcoSubsetUrl({-180, -90, 180, 90}, stride);
    const auto byteLimit = (resolution == Resolution::coarse ? 8ULL : 96ULL) * 1024 * 1024;
    StagedFile staged(destination);
    checkSpace(staged.path().parent_path(), byteLimit);
    HttpFetchOptions options;
    options.timeoutSeconds = resolution == Resolution::coarse ? 60 : 600;
    options.progress = progress ? &report : nullptr;
    HttpFetchResult outcome;
    fetchHttps(url, staged.path(), byteLimit, stop, options, outcome);
    if (stop.stop_requested()) throw DownloadCanceled();
    openWorldDownload(staged.path(), static_cast<int>(gebcoNativeColumns / stride), false).verify(stop);
    if (stop.stop_requested()) throw DownloadCanceled();
    staged.publish();
}

struct Shape {
    explicit Shape(const Raster& raster, Bounds bounds) : raster(raster) {
        const auto step = (bounds.east - bounds.west) / intervals;
        const auto latitude = [](double y) {
            constexpr double radians = std::numbers::pi / 180.0;
            return std::atan(std::sinh(y * radians / metersPerDegree)) / radians;
        };
        for (int i = 0; i < haloCount; ++i) {
            columns[i] = raster.column((bounds.west + (i - 1) * step) / metersPerDegree);
            rows[i] = raster.row(latitude(bounds.north - (i - 1) * step));
        }
        west = static_cast<int>(std::floor(columns.front()));
        north = static_cast<int>(std::floor(rows.front()));
        width = static_cast<int>(std::floor(columns.back())) + 2 - west;
        const auto height = std::min(raster.rows, static_cast<int>(std::floor(rows.back())) + 2) - north;
        if (width > 2048 || height > 2048) throw std::runtime_error("World relief sample window is too large");
        values.resize(static_cast<std::size_t>(width) * height);
        raster.read(west, north, width, height, values.data(), width);
    }

    float at(int x, int y) const {
        const auto column = static_cast<int>(std::floor(columns[x]));
        const auto row = static_cast<int>(std::floor(rows[y]));
        const auto fx = columns[x] - column;
        const auto fy = rows[y] - row;
        const auto read = [&](int col, int line) {
            return values[static_cast<std::size_t>(std::min(line, raster.rows - 1) - north) * width + col - west];
        };
        const std::array heights{read(column, row), read(column + 1, row),
                                 read(column, row + 1), read(column + 1, row + 1)};
        const std::array weights{(1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy};
        double value{}, weight{};
        for (std::size_t i = 0; i < heights.size(); ++i) {
            if (!raster.valid(heights[i])) continue;
            value += heights[i] * weights[i];
            weight += weights[i];
        }
        return weight > 0.999999 ? static_cast<float>(value / weight) : missing;
    }

    const Raster& raster;
    std::array<double, haloCount> columns{}, rows{};
    int west{}, north{}, width{};
    std::vector<float> values;
};

using HeightKnots = std::array<std::array<float, haloCount>, haloCount>;

int offshoreStride(const HeightKnots& heights, Bounds bounds) {
    for (int y = 1; y <= knotCount; ++y) {
        for (int x = 1; x <= knotCount; ++x) {
            if (!(heights[y][x] < -200)) return 1;
        }
    }
    // Limit changes to the piecewise planar terrain at the nominal size
    // of a relief tile. The same boundary knots remain in all meshes.
    const auto tolerance = std::clamp((bounds.east - bounds.west) *
        projectedToGroundScale(bounds.center().y) / (384 * 24), 0.25, 50.0);
    const auto fits = [&](int stride) {
        for (int y = 1; y < knotCount; y += stride) {
            for (int x = 1; x < knotCount; x += stride) {
                const auto a = heights[y][x];
                const auto east = (heights[y][x + stride] - a) / stride;
                const auto south = (heights[y + stride][x] - a) / stride;
                for (int j = 0; j <= stride; ++j) {
                    for (int i = 0; i <= stride; ++i) {
                        if (std::abs(heights[y + j][x + i] - (a + i * east + j * south)) > tolerance) return false;
                    }
                }
            }
        }
        return true;
    };
    for (const int stride : {8, 4, 2}) {
        if (fits(stride)) return stride;
    }
    return 1;
}

void appendDraftFaces(ReliefMesh& mesh, const HeightKnots& heights) {
    const auto stride = static_cast<unsigned>(offshoreStride(heights, mesh.bounds));
    const auto face = [&](unsigned a, unsigned b, unsigned c) {
        const auto valid = [&](unsigned v) {
            return std::isfinite(heights[v / knotCount + 1][v % knotCount + 1]);
        };
        if (valid(a) && valid(b) && valid(c)) mesh.indices.insert(mesh.indices.end(), {a, b, c});
    };
    if (stride == 1) {
        mesh.indices.reserve(intervals * intervals * 6);
        for (unsigned y = 0; y < intervals; ++y) {
            for (unsigned x = 0; x < intervals; ++x) {
                const auto a = y * knotCount + x;
                const auto c = a + knotCount;
                face(a, c, a + 1);
                face(a + 1, c, c + 1);
            }
        }
        return;
    }
    const auto side = intervals / stride;
    mesh.indices.reserve((side * side * 4 + 4 * (intervals - side)) * 3);
    for (unsigned y = 0; y < intervals; y += stride) {
        for (unsigned x = 0; x < intervals; x += stride) {
            const auto a = y * knotCount + x;
            const auto b = a + stride * knotCount;
            const auto center = a + (stride / 2) * (knotCount + 1);
            const auto edge = [&](int from, int direction, bool boundary) {
                const auto segment = boundary ? 1U : stride;
                for (unsigned i = 0; i < stride; i += segment) {
                    face(center, static_cast<unsigned>(from + static_cast<int>(i) * direction),
                         static_cast<unsigned>(from + static_cast<int>(i + segment) * direction));
                }
            };
            edge(a, knotCount, x == 0);
            edge(b, 1, y + stride == intervals);
            edge(b + stride, -knotCount, x + stride == intervals);
            edge(a + stride, -1, y == 0);
        }
    }
}

std::shared_ptr<const ReliefMesh> makeMesh(ReliefTile tile, const Raster& raster) {
    auto mesh = std::make_shared<ReliefMesh>();
    mesh->bounds = reliefTileBounds(tile);
    mesh->origin = mesh->bounds.center();
    mesh->minimumElevation = std::numeric_limits<float>::infinity();
    mesh->maximumElevation = -std::numeric_limits<float>::infinity();
    const auto step = (mesh->bounds.east - mesh->bounds.west) / intervals;
    const Shape shape(raster, mesh->bounds);
    HeightKnots heights{};
    for (int y = 0; y < haloCount; ++y) {
        for (int x = 0; x < haloCount; ++x) heights[y][x] = shape.at(x, y);
    }
    mesh->vertices.reserve(knotCount * knotCount);
    for (int y = 1; y <= knotCount; ++y) {
        for (int x = 1; x <= knotCount; ++x) {
            const auto elevation = heights[y][x];
            const auto dx = heights[y][x - 1] - heights[y][x + 1];
            const auto dy = heights[y + 1][x] - heights[y - 1][x];
            const auto nx = std::isfinite(dx) ? dx / (2 * step) : 0;
            const auto ny = std::isfinite(dy) ? dy / (2 * step) : 0;
            const auto normal = std::sqrt(1 + nx * nx + ny * ny);
            mesh->vertices.push_back({
                static_cast<float>((x - 1 - intervals / 2) * step),
                static_cast<float>((intervals / 2 - y + 1) * step),
                std::isfinite(elevation) ? elevation : 0,
                static_cast<float>(nx / normal), static_cast<float>(ny / normal), static_cast<float>(1 / normal),
                ReliefMaterial::inferred, elevation});
            if (std::isfinite(elevation)) {
                mesh->minimumElevation = std::min(mesh->minimumElevation, elevation);
                mesh->maximumElevation = std::max(mesh->maximumElevation, elevation);
            }
        }
    }
    appendDraftFaces(*mesh, heights);
    if (!std::isfinite(mesh->minimumElevation)) mesh->minimumElevation = mesh->maximumElevation = 0;
    mesh->frame = "display-only:world-relief";
    return mesh;
}

} // namespace

WorldReliefResolution parseWorldReliefResolution(std::string_view value) {
    for (const auto resolution : resolutions) {
        if (worldReliefResolutionName(resolution) == value) return resolution;
    }
    throw std::invalid_argument("Choose coarse, medium or full world relief");
}

std::string_view worldReliefResolutionName(WorldReliefResolution resolution) {
    switch (resolution) {
        case Resolution::coarse: return "coarse";
        case Resolution::medium: return "medium";
        case Resolution::full: return "full";
    }
    throw std::invalid_argument("Invalid world relief resolution");
}

void installWorldRelief(const fs::path& cache, Resolution resolution, bool offline, bool refresh,
                        const WorldReliefProgress& progress, std::stop_token stop) {
    for (const auto level : resolutions) {
        if (stop.stop_requested()) throw DownloadCanceled();
        auto policy = ExistingGrid::reuse;
        if (refresh && !offline) {
            // Verified fallbacks need no replacement space during native refresh.
            policy = resolution == Resolution::full && level != resolution ? ExistingGrid::verify : ExistingGrid::refresh;
        }
        installLevel(cache, level, offline, policy, progress, stop);
        if (level == resolution) return;
    }
}

void importWorldRelief(const fs::path& cache, Resolution resolution, const fs::path& source) {
    const auto bytes = fs::file_size(source);
    if (bytes > fullLimit || (resolution != Resolution::full && bytes > threeGiB)) {
        throw std::runtime_error("World relief grid exceeds the import size limit");
    }
    const auto destination = gridPath(cache, resolution);
    StagedFile staged(destination);
    const CacheLock lock(destination.string() + ".lock", {});
    checkSpace(staged.path().parent_path(), bytes);
    fs::copy_file(source, staged.path(), fs::copy_options::overwrite_existing);
    {
        const Raster imported(staged.path());
        if (resolution == Resolution::coarse && (imported.columns > 3600 || imported.rows > 1800)) {
            throw std::runtime_error("Import at most 3600 columns and 1800 rows for coarse world relief");
        }
        imported.verify();
    }
    staged.publish();
    std::error_code ignored;
    fs::remove(httpValidatorFile(destination), ignored);
}

std::vector<WorldReliefLevel> worldReliefStatus(const fs::path& cache, bool verify) {
    std::vector<WorldReliefLevel> result;
    for (const auto resolution : resolutions) {
        std::error_code error;
        const auto path = gridPath(cache, resolution);
        const auto inspect = [&](const fs::path& file, bool staged) {
            const auto bytes = fs::file_size(file, error);
            WorldReliefLevel status{.resolution = resolution, .bytes = error ? 0 : bytes, .staged = staged};
            try {
                const auto raster = staged ? openWorldDownload(file, gebcoNativeColumns, true) : Raster(file);
                status.columns = raster.columns;
                status.rows = raster.rows;
                status.arcSeconds = raster.projection[1] * 3600;
                if (verify) raster.verify();
                status.valid = true;
            } catch (const std::exception& exception) {
                std::clog << file.filename().string() << ": " << exception.what() << '\n';
            }
            result.push_back(status);
        };
        if (resolution == Resolution::full) {
            const auto incoming = nativeDownloadPath(path);
            const auto bytes = std::max(regularFileBytes(downloadPart(incoming)), regularFileBytes(downloadPart(path)));
            if (bytes > 0) {
                result.push_back({.resolution = resolution, .bytes = bytes, .partial = true});
            }
            if (fs::is_regular_file(incoming, error)) inspect(incoming, true);
            const auto rejected = rejectedNativeDownloadPath(path);
            if (fs::is_regular_file(rejected, error)) {
                result.push_back({.resolution = resolution, .bytes = regularFileBytes(rejected), .staged = true});
            }
        }
        if (fs::is_regular_file(path, error)) inspect(path, false);
    }
    return result;
}

class WorldReliefLoader::Impl {
public:
    Impl(fs::path directory, std::function<void()> wake, WorldReliefDownload download)
        : directory_(std::move(directory)), wake_(std::move(wake)), download_(std::move(download)),
          worker_([this](std::stop_token stop) { run(stop); }) {}

    ~Impl() {
        worker_.request_stop();
        {
            const std::lock_guard lock(mutex_);
            activeStop_.request_stop();
        }
        changed_.notify_all();
    }

    bool requestViewport(View view, Point size, bool enabled) {
        auto tiles = enabled ? selectReliefTiles(view, size, 0).visible : std::vector<ReliefTile>{};
        std::ranges::sort(tiles);
        const std::lock_guard lock(mutex_);
        if (tiles == requested_) return false;
        requested_ = std::move(tiles);
        ++generation_;
        pending_ = !requested_.empty();
        result_.reset();
        // Pans coalesce in the single request slot. Let a bounded tile read
        // or the shared installation finish unless relief itself is suspended.
        if (!pending_) activeStop_.request_stop();
        changed_.notify_all();
        return true;
    }

    std::optional<WorldReliefMeshes> take() {
        const std::lock_guard lock(mutex_);
        return std::exchange(result_, std::nullopt);
    }

    void wait() {
        std::unique_lock lock(mutex_);
        changed_.wait(lock, [&] { return initialized_ && !pending_ && !busy_; });
    }

    [[nodiscard]] bool installed() const { return installed_.load(); }

private:
    struct Resident {
        ReliefTile tile;
        std::size_t resolution;
        std::shared_ptr<const ReliefMesh> mesh;
        std::size_t availableKnots{};
    };

    void openAvailable() {
        for (std::size_t i = 0; i < resolutions.size(); ++i) {
            if (rasters_[i]) continue;
            const auto path = gridPath(directory_, resolutions[i]);
            std::error_code error;
            if (!fs::is_regular_file(path, error)) continue;
            try {
                rasters_[i].emplace(path);
                installed_ = true;
            } catch (const std::exception& error) {
                std::clog << "World relief: " << error.what() << '\n';
            }
        }
    }

    const Resident* getTile(ReliefTile tile, std::size_t level) {
        const auto current = std::ranges::find_if(resident_, [&](const auto& entry) {
            return entry.tile == tile && entry.resolution == level;
        });
        if (current != resident_.end()) {
            resident_.splice(resident_.begin(), resident_, current);
        } else {
            std::shared_ptr<const ReliefMesh> mesh;
            try {
                mesh = makeMesh(tile, *rasters_[level]);
            } catch (const std::exception& error) {
                std::clog << "World relief " << worldReliefResolutionName(resolutions[level]) << " tile "
                          << tile.zoom << '/' << tile.x << '/' << tile.y << ": " << error.what() << '\n';
                // A transient read failure is not evidence of absent coverage.
                return nullptr;
            }
            const auto available = std::ranges::count_if(mesh->vertices, [](const auto& vertex) {
                return std::isfinite(vertex.classificationElevation);
            });
            resident_.push_front({tile, level, std::move(mesh), static_cast<std::size_t>(available)});
            if (resident_.size() > tileLimit) resident_.pop_back();
        }
        return &resident_.front();
    }

    WorldReliefMeshes prepare(std::span<const ReliefTile> requested, std::stop_token stop) {
        if (requested.empty()) return {};
        const auto tileZoom = requested.front().zoom;
        WorldReliefMeshes best;
        std::size_t bestCoverage{};
        for (std::size_t i = resolutions.size(); i-- > 0;) {
            // All adjacent draft tiles at this zoom must use the same grid
            // to share edge heights. Prefer full coverage over dense samples
            // from different vertical references at a NoData boundary.
            if (!rasters_[i] || rasters_[i]->columns / (1 << tileZoom) > (i == 0 ? 2040 : intervals * 4)) continue;
            WorldReliefMeshes candidate;
            std::size_t coverage{};
            for (const auto tile : requested) {
                if (stop.stop_requested()) return {};
                const auto* ready = getTile(tile, i);
                if (!ready || ready->mesh->indices.empty()) continue;
                candidate.push_back(ready->mesh);
                coverage += ready->availableKnots;
            }
            if (coverage == requested.size() * knotCount * knotCount) return candidate;
            if (coverage > bestCoverage) {
                best = std::move(candidate);
                bestCoverage = coverage;
            }
        }
        return best;
    }

    void run(std::stop_token stop) {
        openAvailable();
        {
            const std::lock_guard lock(mutex_);
            initialized_ = true;
        }
        changed_.notify_all();
        while (!stop.stop_requested()) {
            std::vector<ReliefTile> requested;
            std::uint64_t generation;
            std::stop_token taskStop;
            bool canDownload;
            {
                std::unique_lock lock(mutex_);
                while (!stop.stop_requested() && !pending_) {
                    if (retry_ && !requested_.empty()) {
                        if (Clock::now() >= *retry_) break;
                        changed_.wait_until(lock, *retry_);
                    } else {
                        changed_.wait(lock);
                    }
                }
                if (stop.stop_requested()) break;
                pending_ = false;
                busy_ = true;
                requested = requested_;
                generation = generation_;
                activeStop_ = std::stop_source{};
                taskStop = activeStop_.get_token();
                const bool retryDue = retry_ && Clock::now() >= *retry_;
                canDownload = download_.install && (!retry_ || retryDue);
                if (retryDue) retry_.reset();
            }
            WorldReliefMeshes meshes;
            bool attemptedDownload = false;
            try {
                openAvailable();
                meshes = prepare(requested, taskStop);
                if (meshes.empty() && !rasters_[0] && !taskStop.stop_requested() && canDownload) {
                    attemptedDownload = true;
                    download_.install(directory_, taskStop);
                    openAvailable();
                    meshes = prepare(requested, taskStop);
                }
            } catch (const DownloadCanceled&) {
            } catch (const std::exception& error) {
                std::clog << "World relief: " << error.what() << '\n';
            }
            bool publish = false;
            {
                const std::lock_guard lock(mutex_);
                if (attemptedDownload) retry_ = !rasters_[0] && !taskStop.stop_requested() ?
                    std::optional{Clock::now() + download_.retryDelay} : std::nullopt;
                busy_ = false;
                publish = generation == generation_ && !taskStop.stop_requested();
                if (publish) result_ = std::move(meshes);
            }
            changed_.notify_all();
            if (publish && wake_) wake_();
        }
    }

    fs::path directory_;
    std::function<void()> wake_;
    WorldReliefDownload download_;
    std::array<std::optional<Raster>, 3> rasters_;
    std::list<Resident> resident_;
    std::atomic_bool installed_{};
    std::mutex mutex_;
    std::condition_variable changed_;
    std::stop_source activeStop_;
    std::vector<ReliefTile> requested_;
    std::optional<WorldReliefMeshes> result_;
    std::optional<Clock::time_point> retry_;
    std::uint64_t generation_{};
    bool initialized_{}, pending_{}, busy_{};
    std::jthread worker_;
};

WorldReliefLoader::WorldReliefLoader(fs::path cache, std::function<void()> wake, bool autoDownload)
    : WorldReliefLoader(std::move(cache), std::move(wake), [&] {
        WorldReliefDownload download;
        if (autoDownload) download.install = [](const fs::path& directory, std::stop_token stop) {
            installWorldRelief(directory, Resolution::coarse, false, false, {}, stop);
        };
        return download;
    }()) {}
WorldReliefLoader::WorldReliefLoader(fs::path cache, std::function<void()> wake, WorldReliefDownload download)
    : impl_(std::make_unique<Impl>(std::move(cache), std::move(wake), std::move(download))) {}
WorldReliefLoader::~WorldReliefLoader() = default;

bool WorldReliefLoader::requestViewport(View view, Point size, bool enabled) { return impl_->requestViewport(view, size, enabled); }
std::optional<WorldReliefMeshes> WorldReliefLoader::take() { return impl_->take(); }
bool WorldReliefLoader::installed() const { return impl_->installed(); }
void WorldReliefLoader::wait() { impl_->wait(); }

} // namespace chart
