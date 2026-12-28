/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "terrain/world_elevation_raster.hpp"

#include "downloader/http_fetch.hpp"
#include "terrain/terrain_trace.hpp"
#include "util/gdal_registration.hpp"

#include <ogr_spatialref.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <future>
#include <iomanip>
#include <limits>
#include <numbers>
#include <span>
#include <sstream>
#include <stdexcept>
#include <vector>

#ifdef CHART_API_TERRAIN_HDF5
#include <hdf5.h>

#include <bit>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace chart::terrain {
namespace {

namespace fs = std::filesystem;

constexpr float missing = std::numeric_limits<float>::quiet_NaN();

int modulo(std::int64_t value, int modulus) {
    const int remainder = value % modulus;
    return remainder < 0 ? remainder + modulus : remainder;
}

#ifdef CHART_API_TERRAIN_HDF5

constexpr int nativeColumns = 86400;
constexpr int nativeRows = 43200;
constexpr std::int64_t nativePayloadBytes = static_cast<std::int64_t>(nativeColumns) * nativeRows * sizeof(std::int16_t);

class HdfHandle {
public:
    HdfHandle(hid_t id, herr_t (*close)(hid_t)) : id_(id), close_(close) {}
    ~HdfHandle() { if (id_ >= 0) close_(id_); }
    HdfHandle(const HdfHandle&) = delete;
    HdfHandle& operator=(const HdfHandle&) = delete;
    operator hid_t() const { return id_; }

private:
    hid_t id_;
    herr_t (*close_)(hid_t);
};

bool localLink(hid_t file, const char* name) {
    H5L_info_t info{};
    return H5Lget_info(file, name, &info, H5P_DEFAULT) >= 0 && info.type == H5L_TYPE_HARD;
}

std::optional<std::array<double, 2>> axisEndpoints(hid_t file, const char* name, hsize_t length) {
    if (!localLink(file, name)) return {};
    const HdfHandle values(H5Dopen2(file, name, H5P_DEFAULT), H5Dclose);
    if (values < 0) return {};
    const HdfHandle space(H5Dget_space(values), H5Sclose);
    hsize_t size{};
    if (space < 0 || H5Sget_simple_extent_ndims(space) != 1 ||
        H5Sget_simple_extent_dims(space, &size, nullptr) != 1 || size != length) return {};
    const std::array<hsize_t, 2> indices{0, length - 1};
    constexpr hsize_t two = 2;
    const HdfHandle pair(H5Screate_simple(1, &two, nullptr), H5Sclose);
    std::array<double, 2> result{};
    if (pair < 0 || H5Sselect_elements(space, H5S_SELECT_SET, indices.size(), indices.data()) < 0 ||
        H5Dread(values, H5T_NATIVE_DOUBLE, pair, space, H5P_DEFAULT, result.data()) < 0) return {};
    return result;
}

bool matchesAxis(const std::array<double, 2>& coordinates, double first, double last, double spacing) {
    const auto tolerance = std::abs(spacing) * 0.01;
    return std::abs(coordinates[0] - first) <= tolerance && std::abs(coordinates[1] - last) <= tolerance;
}

bool preadAll(int fd, std::span<std::byte> output, chart::platform::Offset offset, const std::stop_token& stop) {
    do {
        const auto count = chart::platform::pread(fd, output.data(), output.size(), offset);
        if (count > 0) {
            output = output.subspan(static_cast<std::size_t>(count));
            if (output.empty()) return true;
            offset += count;
        } else if (count == 0 || errno != EINTR) {
            throw std::runtime_error("Cannot read contiguous native world elevations");
        }
    } while (!stop.stop_requested());
    return false;
}

#endif

} // namespace

struct WorldElevationRaster::NativeRows {
#ifdef CHART_API_TERRAIN_HDF5
    ~NativeRows() { if (fd >= 0) chart::platform::close(fd); }
    NativeRows() = default;
    NativeRows(const NativeRows&) = delete;
    NativeRows& operator=(const NativeRows&) = delete;

    static std::shared_ptr<NativeRows> pin(const fs::path& path) {
        auto result = std::make_shared<NativeRows>();
        result->fd = chart::platform::open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        chart::platform::FileInfo status{};
        if (result->fd < 0 || chart::platform::fstat(result->fd, &status) != 0 || !S_ISREG(status.st_mode) ||
            status.st_size < nativePayloadBytes) return {};
        result->fileSize = static_cast<hsize_t>(status.st_size);
        return result;
    }

    [[nodiscard]] std::string filename() const { return "/proc/self/fd/" + std::to_string(fd); }

    bool configure(const std::array<double, 6>& projection) {
        hbool_t threadSafe{};
        if (H5is_library_threadsafe(&threadSafe) < 0 || !threadSafe) return false;
        const auto pinned = filename();
        const auto candidate = [&] {
            const HdfHandle file(H5Fopen(pinned.c_str(), H5F_ACC_RDONLY, H5P_DEFAULT), H5Fclose);
            if (file < 0 || !localLink(file, "elevation")) return false;
            const HdfHandle elevation(H5Dopen2(file, "elevation", H5P_DEFAULT), H5Dclose);
            if (elevation < 0) return false;
            const HdfHandle space(H5Dget_space(elevation), H5Sclose);
            const HdfHandle type(H5Dget_type(elevation), H5Tclose);
            const HdfHandle creation(H5Dget_create_plist(elevation), H5Pclose);
            std::array<hsize_t, 2> dimensions{};
            if (space < 0 || type < 0 || creation < 0 || H5Sget_simple_extent_ndims(space) != 2 ||
                H5Sget_simple_extent_dims(space, dimensions.data(), nullptr) != 2 ||
                dimensions != std::array<hsize_t, 2>{nativeRows, nativeColumns} ||
                H5Pget_layout(creation) != H5D_CONTIGUOUS || H5Pget_external_count(creation) != 0 ||
                H5Pget_nfilters(creation) != 0) return false;
            // These attributes can cause GDAL to map raw values to NoData.
            // Keep its interpretation for grids that declare them.
            constexpr std::array specialValues{"valid_range", "valid_min", "valid_max", "missing_value"};
            if (std::ranges::any_of(specialValues, [&](const char* name) {
                return H5Aexists(elevation, name) != 0;
            })) return false;
            const auto littleEndian = H5Tequal(type, H5T_STD_I16LE) > 0;
            if (!littleEndian && H5Tequal(type, H5T_STD_I16BE) <= 0) return false;
            const auto dataOffset = H5Dget_offset(elevation);
            const auto size = H5Dget_storage_size(elevation);
            if (dataOffset == HADDR_UNDEF || dataOffset > fileSize || size > fileSize - dataOffset ||
                size != dimensions[0] * dimensions[1] * sizeof(std::int16_t)) return false;

            const auto [west, dx, ry, north, rx, dy] = projection;
            const auto lon = axisEndpoints(file, "lon", dimensions[1]);
            const auto lat = axisEndpoints(file, "lat", dimensions[0]);
            const auto top = north + 0.5 * dy;
            const auto bottom = north + (nativeRows - 0.5) * dy;
            if (!lon || !lat || !matchesAxis(*lon, west + 0.5 * dx, west + (nativeColumns - 0.5) * dx, dx)) return false;
            const bool reversed = matchesAxis(*lat, bottom, top, dy);
            if (!reversed && !matchesAxis(*lat, top, bottom, dy)) return false;
            offset = static_cast<chart::platform::Offset>(dataOffset);
            southFirst = reversed;
            swapBytes = littleEndian != (std::endian::native == std::endian::little);
            return true;
        };
        bool valid{};
        H5E_BEGIN_TRY {
            valid = candidate();
        } H5E_END_TRY;
        // One native window spans short intervals in widely separated scanlines.
        // Suppress speculative reads between those intervals on this descriptor.
        if (valid) randomAdvice = ::posix_fadvise(fd, 0, 0, POSIX_FADV_RANDOM) == 0;
        return valid;
    }

    bool read(int columns, int rows, int x, int y, int width, int height, float* output, int pitch,
              const std::stop_token& stop) const {
        const auto buffer = std::make_unique_for_overwrite<std::uint16_t[]>(width);
        const std::span values(buffer.get(), static_cast<std::size_t>(width));
        const auto bytes = std::as_writable_bytes(values);
        constexpr int rowsPerBatch = 72;
        constexpr int probeInterval = 8;
        constexpr auto coldRead = std::chrono::microseconds(70);
        const bool narrowWindow = randomAdvice && bytes.size() <= 4096;
        const auto sampleBytes = static_cast<chart::platform::Offset>(sizeof(std::int16_t));
        const auto stride = (southFirst ? -columns : columns) * sampleBytes;
        const auto fileRow = southFirst ? rows - 1 - y : y;
        const auto first = offset + (static_cast<chart::platform::Offset>(fileRow) * columns + x) * sampleBytes;
        const auto rowPosition = [first, stride](int line) { return first + line * stride; };
        int nextProbe = narrowWindow ? 0 : height;
        for (int line = 0; line < height; ++line) {
            if (stop.stop_requested()) return false;
            using Clock = std::chrono::steady_clock;
            const bool probe = line == nextProbe && height - line > 3;
            const auto before = probe ? Clock::now() : Clock::time_point{};
            if (!preadAll(fd, bytes, rowPosition(line), stop)) return false;
            // Nearby windows can warm the first rows while the rest remain cold.
            if (probe) nextProbe = line + probeInterval;
            if (probe && Clock::now() - before > coldRead) {
                // Queue just the needed row ranges after a slow read. At most
                // one bounded batch of lookahead is outstanding for this window.
                const auto count = std::min(height - line, rowsPerBatch);
                nextProbe = line + count;
                for (int ahead = 1; ahead < count; ++ahead) {
                    if (stop.stop_requested()) return false;
                    (void)::posix_fadvise(fd, rowPosition(line + ahead), static_cast<chart::platform::Offset>(bytes.size()),
                                         POSIX_FADV_WILLNEED);
                }
            }
            auto* begin = output + static_cast<std::size_t>(line) * pitch;
            for (std::uint16_t bits : values) {
                if (swapBytes) bits = static_cast<std::uint16_t>((bits >> 8) | (bits << 8));
                *begin++ = std::bit_cast<std::int16_t>(bits);
            }
        }
        return true;
    }

    int fd{-1};
    hsize_t fileSize{};
    chart::platform::Offset offset{};
    bool southFirst{}, swapBytes{}, randomAdvice{};
#endif
};

WorldElevationRaster::WorldElevationRaster(const fs::path& path) {
    constexpr unsigned flags = GDAL_OF_RASTER | GDAL_OF_READONLY;
#ifdef CHART_API_TERRAIN_HDF5
    chart::platform::FileInfo status{};
    if (chart::platform::stat(path, &status) != 0 || !S_ISREG(status.st_mode)) {
        throw std::runtime_error("World relief grid is unavailable");
    }
#else
    std::error_code error;
    if (!fs::is_regular_file(path, error)) throw std::runtime_error("World relief grid is unavailable");
#endif
    {
        const terrain_trace::Scope registration("gdal_registration_wait");
        registerGdalDrivers();
    }
    const terrain_trace::Scope opening("world_raster_open_and_metadata");
    const char* tiffDriver[] = {"GTiff", nullptr};
    const char* netcdfDriver[] = {"netCDF", nullptr};
    const bool tiff = GDALIdentifyDriverEx(chart::platform::narrow(path).c_str(), flags, tiffDriver, nullptr) != nullptr;
    const auto open = [&](const std::string& filename) {
        std::string name = filename;
        if (!tiff) {
            // Installed grids use a .grid suffix. Supply the explicit driver
            // name so GDAL treats NetCDF4's HDF5 container as NetCDF.
            std::ostringstream source;
            source << "NETCDF:" << std::quoted(filename);
            name = source.str();
        }
        data.reset(static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(name).c_str(), flags, tiff ? tiffDriver : netcdfDriver,
                     nullptr, nullptr)));
    };
#ifdef CHART_API_TERRAIN_HDF5
    std::shared_ptr<NativeRows> pinned;
    if (!tiff && status.st_size >= nativePayloadBytes) {
        pinned = NativeRows::pin(path);
        if (pinned) {
            // The metadata, layout and positional samples must all refer to
            // the same inode even if the provider is replaced during opening.
            open(pinned->filename());
            if (data) nativeFile_ = pinned;
            else pinned.reset();
        }
    }
#endif
    if (!data) open(path.string());
    if (data && !tiff) data->SetDescription(chart::platform::narrow(path).c_str());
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
    elevation_ = band;
    if (!(band->GetMaskFlags() & (GMF_ALL_VALID | GMF_NODATA))) mask_ = band->GetMaskBand();
#ifdef CHART_API_TERRAIN_HDF5
    const auto* doi = data->GetMetadataItem("NC_GLOBAL#identifier_product_doi");
    const auto* nameOfBand = elevation_->GetMetadataItem("NETCDF_VARNAME");
    if (pinned && !mask_ && columns == nativeColumns && rows == nativeRows &&
        elevation_->GetRasterDataType() == GDT_Int16 && nameOfBand && std::string_view(nameOfBand) == "elevation" &&
        doi && std::string_view(doi).find("4f68d5c7-45eb-f999-e063-7086abc036fa") != std::string_view::npos) {
        const terrain_trace::Scope nativeLayout("world_native_layout_probe");
        positionalReads_ = pinned->configure(projection);
    }
#endif
}

// Longitude sample indices are unwrapped so the same four samples are
// used on either side of the antimeridian.
double WorldElevationRaster::column(double longitude) const {
    return (longitude - projection[0]) / projection[1] - 0.5;
}

double WorldElevationRaster::row(double latitude) const {
    return std::clamp((latitude - projection[3]) / projection[5] - 0.5, 0.0, rows - 1.0);
}

bool WorldElevationRaster::read(int column, int row, int width, int height, float* output, int pitch,
                                const std::stop_token& stop) const {
    if (row < 0 || row >= rows || height < 1 || height > rows - row || width < 1 || pitch < width || !output) {
        throw std::invalid_argument("Invalid world relief read window");
    }
    std::vector<std::uint8_t> validity;
    for (int copied = 0; copied < width;) {
        if (stop.stop_requested()) return false;
        const auto x = modulo(static_cast<std::int64_t>(column) + copied, columns);
        const auto count = std::min(columns - x, width - copied);
#ifdef CHART_API_TERRAIN_HDF5
        if (positionalReads_) {
            const auto started = terrain_trace::now();
            if (!nativeFile_->read(columns, rows, x, row, count, height, output + copied, pitch, stop)) return false;
            terrain_trace::duration("world_native_positional_read", started, {},
                                    static_cast<std::int64_t>(count) * height * sizeof(std::int16_t));
            copied += count;
            continue;
        }
#endif
        if (elevation_->RasterIO(GF_Read, x, row, count, height, output + copied, count, height, GDT_Float32,
                                 sizeof(float), static_cast<GSpacing>(pitch) * sizeof(float), nullptr) != CE_None) {
            throw std::runtime_error("Cannot read a block of world relief elevations");
        }
        if (mask_) {
            validity.resize(static_cast<std::size_t>(count) * height);
            if (mask_->RasterIO(GF_Read, x, row, count, height, validity.data(), count, height,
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
    return !stop.stop_requested();
}

void WorldElevationRaster::verify(std::stop_token stop, unsigned workers) const {
    // Verify source values by reading them, in strips bounded to
    // roughly one MiB even for a native global grid.
    const auto height = std::max(1, 262144 / columns);
    const auto gap = noData ? static_cast<float>(*noData) : missing;
    std::atomic<int> next{};
    std::atomic<bool> found{}, failed{};
    const auto scan = [&] {
        try {
            std::vector<float> values(static_cast<std::size_t>(columns) * height);
            for (int y = next.fetch_add(height); y < rows && !failed; y = next.fetch_add(height)) {
                if (stop.stop_requested()) throw DownloadCanceled();
                const auto lines = std::min(height, rows - y);
                if (!read(0, y, columns, lines, values.data(), columns, stop)) throw DownloadCanceled();
                // valid() for a whole strip, without a branch for each sample.
                unsigned elevations{}, unexpected{};
                for (const float value : std::span(values).first(static_cast<std::size_t>(columns) * lines)) {
                    const unsigned absent = unsigned(value != value) | unsigned(value == gap);
                    const unsigned inside = unsigned(value >= -12000) & unsigned(value <= 10000);
                    elevations |= inside & ~absent;
                    unexpected |= ~(inside | absent) & 1U;
                }
                if (unexpected) throw std::runtime_error("Invalid signed elevation in world relief grid");
                if (elevations) found = true;
            }
        } catch (...) {
            failed = true; // Stop the others early.
            throw;
        }
    };
    std::vector<std::future<void>> helpers;
    for (unsigned i = 1; i < workers && canReadConcurrently(); ++i) helpers.push_back(std::async(std::launch::async, scan));
    scan();
    for (auto& helper : helpers) helper.get();
    if (!found) throw std::runtime_error("World relief grid has no valid elevations");
}

} // namespace chart::terrain
