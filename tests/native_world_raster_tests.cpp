/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/world_elevation_raster.hpp"

#include <hdf5.h>
#include <netcdf.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

namespace fs = std::filesystem;
using chart::terrain::WorldElevationRaster;

constexpr std::size_t columns = 86400;
constexpr std::size_t rows = 43200;
constexpr double spacing = 1.0 / 240;
constexpr std::string_view doi = "10.5285/4f68d5c7-45eb-f999-e063-7086abc036fa";

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void check(int status) {
    if (status != NC_NOERR) throw std::runtime_error(nc_strerror(status));
}

struct Netcdf {
    int id{-1};

    explicit Netcdf(const fs::path& path) { check(nc_create(path.c_str(), NC_NETCDF4 | NC_CLOBBER, &id)); }
    ~Netcdf() { if (id >= 0) nc_close(id); }

    void close() {
        const auto status = nc_close(id);
        id = -1;
        check(status);
    }

    void attribute(int variable, const char* name, std::string_view value) {
        check(nc_put_att_text(id, variable, name, value.size(), value.data()));
    }

    Netcdf(const Netcdf&) = delete;
    Netcdf& operator=(const Netcdf&) = delete;
};

struct TemporaryDirectory {
    fs::path path;

    TemporaryDirectory() {
        auto pattern = (fs::temp_directory_path() / "chart_api-native-world-XXXXXX").string();
        if (!::mkdtemp(pattern.data())) throw std::runtime_error("Cannot create native raster test directory");
        path = pattern;
    }
    ~TemporaryDirectory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

struct Fixture {
    int endianness{NC_ENDIAN_LITTLE};
    int type{NC_SHORT};
    bool chunked{};
    bool range{};
    bool northFirst{};
};

void writeRaster(const fs::path& path, short value, Fixture fixture = {}) {
    Netcdf f(path);
    f.attribute(NC_GLOBAL, "Conventions", "CF-1.6");
    f.attribute(NC_GLOBAL, "identifier_product_doi", doi);
    std::array<int, 2> dims{};
    check(nc_def_dim(f.id, "lat", rows, &dims[0]));
    check(nc_def_dim(f.id, "lon", columns, &dims[1]));
    int lat{}, lon{}, crs{}, elevation{};
    check(nc_def_var(f.id, "lat", NC_DOUBLE, 1, &dims[0], &lat));
    check(nc_def_var(f.id, "lon", NC_DOUBLE, 1, &dims[1], &lon));
    f.attribute(lat, "units", "degrees_north");
    f.attribute(lon, "units", "degrees_east");
    check(nc_def_var(f.id, "crs", NC_INT, 0, nullptr, &crs));
    f.attribute(crs, "grid_mapping_name", "latitude_longitude");
    const double semiMajor = 6378137;
    const double flattening = 298.257223563;
    check(nc_put_att_double(f.id, crs, "semi_major_axis", NC_DOUBLE, 1, &semiMajor));
    check(nc_put_att_double(f.id, crs, "inverse_flattening", NC_DOUBLE, 1, &flattening));
    check(nc_def_var(f.id, "elevation", fixture.type, dims.size(), dims.data(), &elevation));
    check(nc_def_var_endian(f.id, elevation, fixture.endianness));
    check(nc_def_var_fill(f.id, elevation, NC_NOFILL, nullptr));
    if (fixture.chunked) {
        const std::array<std::size_t, 2> chunks{32, 128};
        check(nc_def_var_chunking(f.id, elevation, NC_CHUNKED, chunks.data()));
    }
    f.attribute(elevation, "grid_mapping", "crs");
    f.attribute(elevation, "units", "m");
    if (fixture.range) {
        const short fill = -32768;
        check(nc_put_att_short(f.id, elevation, "_FillValue", NC_SHORT, 1, &fill));
        const std::array<short, 2> range{-1000, 1000};
        check(nc_put_att_short(f.id, elevation, "valid_range", NC_SHORT, range.size(), range.data()));
    }
    check(nc_enddef(f.id));
    std::vector<double> axis(columns);
    for (std::size_t i = 0; i < rows; ++i) {
        const auto row = fixture.northFirst ? rows - 1 - i : i;
        axis[i] = -90 + (row + 0.5) * spacing;
    }
    check(nc_put_var_double(f.id, lat, axis.data()));
    for (std::size_t i = 0; i < columns; ++i) axis[i] = -180 + (i + 0.5) * spacing;
    check(nc_put_var_double(f.id, lon, axis.data()));
    // Allocate contiguous storage without initializing the other 7 GiB.
    const std::size_t northRow = fixture.northFirst ? 0 : rows - 1;
    const std::size_t nextRow = fixture.northFirst ? 1 : rows - 2;
    const std::size_t southRow = fixture.northFirst ? rows - 1 : 0;
    const std::array<std::size_t, 2> northWest{northRow, 0};
    const std::array<std::size_t, 2> nextWest{nextRow, 0};
    const std::array<std::size_t, 2> northEast{northRow, columns - 1};
    const std::array<std::size_t, 2> nextEast{nextRow, columns - 1};
    const std::array<std::size_t, 2> southEast{southRow, columns - 1};
    const auto next = static_cast<short>(value + 1);
    const auto east = static_cast<short>(-value);
    const auto nextAcross = static_cast<short>(east + 1);
    check(nc_put_var1_short(f.id, elevation, northWest.data(), &value));
    check(nc_put_var1_short(f.id, elevation, nextWest.data(), &next));
    check(nc_put_var1_short(f.id, elevation, northEast.data(), &east));
    check(nc_put_var1_short(f.id, elevation, nextEast.data(), &nextAcross));
    check(nc_put_var1_short(f.id, elevation, southEast.data(), &east));
    f.close();
}

float sample(const WorldElevationRaster& raster, int x = 0, int y = 0) {
    float result{};
    require(raster.read(x, y, 1, 1, &result, 1, {}), "Native fixture read was unexpectedly canceled");
    return result;
}

struct Replacement {
    fs::path original, next;
    bool attempted{};
    std::error_code error;
};

Replacement* replaceAfterOpen{};

struct ReadFault {
    enum class Trigger { shortRead, interrupt, lookahead };

    Trigger trigger;
    std::stop_source stop;
    int reads{};
    int advice{};
};

ReadFault* readFault{};

} // namespace

extern "C" ssize_t __real_pread(int fd, void* buffer, std::size_t size, off_t offset);
extern "C" ssize_t __wrap_pread(int fd, void* buffer, std::size_t size, off_t offset) {
    if (auto* fault = readFault; fault && ++fault->reads == 1) {
        if (fault->trigger == ReadFault::Trigger::lookahead) {
            // Simulate a cold first row independently of filesystem caching.
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } else {
            fault->stop.request_stop();
            if (fault->trigger == ReadFault::Trigger::interrupt) {
                errno = EINTR;
                return -1;
            }
            size = 2;
        }
    }
    return __real_pread(fd, buffer, size, offset);
}

extern "C" int __real_posix_fadvise(int fd, off_t offset, off_t size, int advice);
extern "C" int __wrap_posix_fadvise(int fd, off_t offset, off_t size, int advice) {
    if (auto* fault = readFault; fault && advice == POSIX_FADV_WILLNEED) {
        ++fault->advice;
        fault->stop.request_stop();
        return 0;
    }
    return __real_posix_fadvise(fd, offset, size, advice);
}

extern "C" GDALDatasetH __real_GDALOpenEx(const char*, unsigned, const char* const*,
                                          const char* const*, const char* const*);
extern "C" GDALDatasetH __wrap_GDALOpenEx(const char* filename, unsigned flags, const char* const* drivers,
                                          const char* const* options, const char* const* siblingFiles) {
    const auto dataset = __real_GDALOpenEx(filename, flags, drivers, options, siblingFiles);
    if (auto* replacement = replaceAfterOpen; dataset && replacement && std::string_view(filename).starts_with("NETCDF:")) {
        replaceAfterOpen = nullptr;
        replacement->attempted = true;
        fs::rename(replacement->next, replacement->original, replacement->error);
    }
    return dataset;
}

namespace {

void checkReplacement(const fs::path& directory) {
    Replacement swap{directory / "world.nc", directory / "replacement.nc", false, {}};
    writeRaster(swap.original, -2720);
    writeRaster(swap.next, -927);
    // Replace the path after GDAL has opened the original dataset, before
    // the constructor probes the raw HDF5 layout.
    replaceAfterOpen = &swap;
    const WorldElevationRaster old(swap.original);
    require(swap.attempted && !swap.error, "Did not replace the raster during metadata opening");
    require(sample(old) == -2720, "Read used the replacement inode with original metadata");
    const WorldElevationRaster next(swap.original);
    require(next.canReadConcurrently() && sample(next) == -927,
            "Reopening did not observe the replacement raster");
}

void checkConcurrentReads(const WorldElevationRaster& raster) {
    std::atomic_bool correct{true};
    std::vector<std::jthread> workers;
    for (int i = 0; i != 4; ++i) {
        workers.emplace_back([&] {
            try {
                for (int read = 0; read != 64; ++read) {
                    if (sample(raster) != -2814 || sample(raster, -1, rows - 1) != 2814) correct.store(false);
                }
            } catch (const std::exception&) {
                correct.store(false);
            }
        });
    }
    workers.clear();
    require(correct, "Concurrent big-endian reads changed the raster samples or geographic wrap");
}

void checkWindow(const WorldElevationRaster& raster) {
    std::array<float, 6> values{0, 0, 42, 0, 0, 42};
    require(raster.read(-1, 0, 2, 2, values.data(), 3, {}), "Wrapped window read was unexpectedly canceled");
    require(values == std::array<float, 6>{2814, -2814, 42, 2815, -2813, 42},
            "Wrapped window used the wrong source row, sample order or output pitch");
}

void checkCancellation(const WorldElevationRaster& raster) {
    using Trigger = ReadFault::Trigger;
    for (const auto trigger : {Trigger::shortRead, Trigger::interrupt, Trigger::lookahead}) {
        ReadFault fault{.trigger = trigger};
        std::array<float, 8> values;
        values.fill(42);
        readFault = &fault;
        const bool completed = raster.read(0, 0, 2, 4, values.data(), 2, fault.stop.get_token());
        readFault = nullptr;
        require(!completed && fault.reads == 1, "Canceled native read retried or continued to another row");
        require(fault.advice == (trigger == Trigger::lookahead ? 1 : 0), "Canceled lookahead advised extra rows");
        require(values == std::array<float, 8>{42, 42, 42, 42, 42, 42, 42, 42},
                "Canceled native read wrote output before completing the row");
    }
}

bool passes(const WorldElevationRaster& raster, std::stop_token stop, unsigned workers) {
    try {
        raster.verify(stop, workers);
        return true;
    } catch (const std::runtime_error&) {
        return false;
    }
}

void checkVerification(const fs::path& path) {
    constexpr unsigned workers = 4;
    writeRaster(path, -2814);
    {
        const WorldElevationRaster raster(path);
        require(passes(raster, {}, workers), "Several workers rejected a valid native grid");
        std::stop_source stop;
        stop.request_stop();
        require(!passes(raster, stop.get_token(), workers), "Canceled native grid verification completed");
    }
    writeRaster(path, 12000); // Above any elevation on Earth, in one corner.
    require(!passes(WorldElevationRaster(path), {}, workers), "Several workers missed a damaged native sample");
}

void checkLayouts(const fs::path& directory) {
    const auto path = directory / "layout.nc";
    writeRaster(path, -2814, {.endianness = NC_ENDIAN_BIG});
    {
        const WorldElevationRaster raster(path);
        require(raster.canReadConcurrently(), "Big-endian contiguous fixture did not select positional reads");
        checkConcurrentReads(raster);
        checkWindow(raster);
    }
    writeRaster(path, -2814, {.northFirst = true});
    {
        const WorldElevationRaster raster(path);
        require(raster.canReadConcurrently(), "North-first contiguous fixture did not select positional reads");
        checkWindow(raster);
        checkCancellation(raster);
    }
    writeRaster(path, -355, {.chunked = true});
    // Exercise the layout check even for chunked files large enough to be
    // considered for the positional path.
    fs::resize_file(path, columns * rows * sizeof(short));
    {
        const WorldElevationRaster raster(path);
        require(!raster.canReadConcurrently() && sample(raster) == -355, "Chunked fixture did not fall back to GDAL");
    }
    writeRaster(path, 351, {.type = NC_INT});
    {
        const WorldElevationRaster raster(path);
        require(!raster.canReadConcurrently() && sample(raster) == 351, "Int32 fixture did not fall back to GDAL");
    }
    writeRaster(path, -2844, {.range = true});
    {
        const WorldElevationRaster raster(path);
        require(!raster.canReadConcurrently(), "NetCDF valid_range did not select GDAL");
        require(!raster.valid(sample(raster)), "GDAL did not mask values outside the NetCDF valid_range");
    }
    writeRaster(path, -538);
    const WorldElevationRaster raster(path);
    require(raster.canReadConcurrently(), "Contiguous fixture did not select positional reads");
    fs::resize_file(path, 1024);
    bool rejected = false;
    try {
        (void)sample(raster);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    require(rejected, "A truncated positional read did not fail cleanly");
    rejected = false;
    try {
        (void)WorldElevationRaster(path);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    require(rejected, "Opening a truncated native raster did not fail cleanly");
}

} // namespace

int main() {
    hbool_t threadSafe{};
    if (H5is_library_threadsafe(&threadSafe) < 0 || !threadSafe) return 77;
    try {
        const TemporaryDirectory directory;
        checkReplacement(directory.path);
        checkLayouts(directory.path);
        checkVerification(directory.path / "verified.nc");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
