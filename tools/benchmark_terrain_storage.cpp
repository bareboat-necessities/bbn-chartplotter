// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone benchmark. See docs/terrain-benchmarks.md for build and usage.
#include <gdal_priv.h>
#include <sqlite3.h>
#include <zstd.h>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <numeric>
#include <random>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using Raster = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;
using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

constexpr int step = 32;
constexpr int samples = step + 3;
constexpr int cacheBytes = 4 * 1024 * 1024;
using Tile = std::array<std::int16_t, samples * samples>;

void require(bool success, std::string_view error) {
    if (!success) throw std::runtime_error(std::string(error));
}

double milliseconds(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

struct Input {
    int columns, rows;
    std::vector<Tile> tiles;
};

Raster openRaster(const fs::path& path) {
    Raster raster(static_cast<GDALDataset*>(GDALOpen(path.c_str(), GA_ReadOnly)), &GDALClose);
    require(raster && raster->GetRasterCount() == 1, "Expected a single-band elevation raster");
    return raster;
}

Tile window(GDALDataset& raster, unsigned tile, int columns) {
    Tile values;
    require(raster.GetRasterBand(1)->RasterIO(GF_Read, int(tile % columns) * step, int(tile / columns) * step,
        samples, samples, values.data(), samples, samples, GDT_Int16, 0, 0, nullptr) == CE_None,
        "Cannot read elevation window");
    return values;
}

Input readTiles(GDALDataset& raster) {
    require(raster.GetRasterBand(1)->GetRasterDataType() == GDT_Int16, "Expected signed Int16 elevations");
    require(raster.GetRasterXSize() >= samples && raster.GetRasterYSize() >= samples, "Raster is too small");
    Input input{1 + (raster.GetRasterXSize() - samples) / step,
                1 + (raster.GetRasterYSize() - samples) / step, {}};
    require(std::uint64_t(input.columns) * input.rows <= 100'000, "Crop the raster before benchmarking");
    input.tiles.reserve(input.columns * input.rows);
    for (int tile = 0; tile < input.columns * input.rows; ++tile)
        input.tiles.push_back(window(raster, tile, input.columns));
    return input;
}

Database database(const fs::path& path, int flags) {
    sqlite3* handle = nullptr;
    const auto result = sqlite3_open_v2(path.c_str(), &handle, flags, nullptr);
    Database db(handle, &sqlite3_close);
    require(result == SQLITE_OK, handle ? sqlite3_errmsg(handle) : "Cannot open benchmark database");
    require(sqlite3_exec(handle, "PRAGMA cache_size=-4096", nullptr, nullptr, nullptr) == SQLITE_OK,
            sqlite3_errmsg(handle));
    return db;
}

Statement statement(sqlite3* db, const char* sql) {
    sqlite3_stmt* prepared = nullptr;
    const auto result = sqlite3_prepare_v2(db, sql, -1, &prepared, nullptr);
    require(result == SQLITE_OK, sqlite3_errmsg(db));
    return {prepared, &sqlite3_finalize};
}

Tile decode(const void* encoded, std::size_t size) {
    Tile values;
    require(ZSTD_decompress(values.data(), sizeof values, encoded, size) == sizeof values, "Invalid Zstandard tile");
    return values;
}

std::span<const char> encode(const Tile& tile, std::vector<char>& buffer) {
    const auto encoded = ZSTD_compress(buffer.data(), buffer.size(), tile.data(), sizeof tile, 3);
    require(!ZSTD_isError(encoded), ZSTD_getErrorName(encoded));
    return {buffer.data(), encoded};
}

std::vector<char> encodeBuffer() {
    return std::vector<char>(ZSTD_compressBound(sizeof(Tile)));
}

void writeFlat(const fs::path& path, const Input& input) {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(input.tiles.data()), input.tiles.size() * sizeof(Tile));
    file.close();
    require(file.good(), "Cannot write fixed tiles");
}

fs::path tileFile(const fs::path& path, unsigned tile) {
    return path / (std::to_string(tile) + ".zst");
}

void writeSeparate(const fs::path& path, const Input& input) {
    require(fs::create_directory(path), "Cannot create external-tile directory");
    auto buffer = encodeBuffer();
    for (unsigned tile = 0; tile < input.tiles.size(); ++tile) {
        const auto bytes = encode(input.tiles[tile], buffer);
        std::ofstream file(tileFile(path, tile), std::ios::binary);
        file.write(bytes.data(), bytes.size());
        file.close();
        require(file.good(), "Cannot write compressed external tile");
    }
}

void writeSQLite(const fs::path& path, const Input& input) {
    auto db = database(path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    require(sqlite3_exec(db.get(),
        "CREATE TABLE tiles(id INTEGER PRIMARY KEY, payload BLOB NOT NULL); BEGIN;",
        nullptr, nullptr, nullptr) == SQLITE_OK, sqlite3_errmsg(db.get()));
    auto insert = statement(db.get(), "INSERT INTO tiles VALUES (?, ?)");
    auto buffer = encodeBuffer();
    for (unsigned tile = 0; tile < input.tiles.size(); ++tile) {
        const auto bytes = encode(input.tiles[tile], buffer);
        sqlite3_bind_int64(insert.get(), 1, tile);
        sqlite3_bind_blob(insert.get(), 2, bytes.data(), bytes.size(), SQLITE_TRANSIENT);
        require(sqlite3_step(insert.get()) == SQLITE_DONE, sqlite3_errmsg(db.get()));
        sqlite3_reset(insert.get());
    }
    require(sqlite3_exec(db.get(), "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK, sqlite3_errmsg(db.get()));
}

void writeRaster(GDALDataset& source, const fs::path& path, const char* driverName,
                 std::initializer_list<const char*> options) {
    auto* driver = GetGDALDriverManager()->GetDriverByName(driverName);
    require(driver != nullptr, "GDAL format is unavailable");
    CPLStringList arguments;
    for (auto* option : options) arguments.AddString(option);
    Raster raster(driver->CreateCopy(path.c_str(), &source, true, arguments.List(), nullptr, nullptr), &GDALClose);
    require(raster != nullptr, "GDAL conversion failed");
    require(raster->FlushCache() == CE_None, "GDAL output could not be flushed");
}

class File {
public:
    explicit File(const fs::path& path) : fd(open(path.c_str(), O_RDONLY | O_CLOEXEC)) {
        require(fd >= 0, "Cannot open benchmark file");
    }
    ~File() { close(fd); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    const int fd;
};

struct StorageSize {
    std::uintmax_t logical = 0, allocated = 0, files = 0;
};

void flushAndEvict(const fs::path& path) {
    const auto evict = [](const fs::path& filePath) {
        const File file(filePath);
        require(fsync(file.fd) == 0, "Cannot flush benchmark file");
        require(posix_fadvise(file.fd, 0, 0, POSIX_FADV_DONTNEED) == 0, "Cannot evict benchmark file");
    };
    if (fs::is_directory(path)) {
        for (const auto& entry : fs::directory_iterator(path)) evict(entry.path());
    } else {
        evict(path);
    }
}

StorageSize storageSize(const fs::path& path) {
    StorageSize result;
    auto count = [&](const fs::path& entry) {
        struct stat stats{};
        require(stat(entry.c_str(), &stats) == 0, "Cannot stat benchmark output");
        result.allocated += std::uintmax_t(stats.st_blocks) * 512;
        if (S_ISREG(stats.st_mode)) {
            result.logical += stats.st_size;
            ++result.files;
        }
    };
    count(path);
    if (fs::is_directory(path))
        for (const auto& entry : fs::directory_iterator(path)) count(entry.path());
    return result;
}

void readTiles(const Input& input, std::span<const unsigned> order, auto&& read) {
    for (const auto tile : order) require(read(tile) == input.tiles[tile], "Elevation mismatch");
}

void compareStorage(const fs::path& sourcePath, const fs::path& output, bool cold) {
    auto raster = openRaster(sourcePath);
    const auto input = readTiles(*raster);
    std::vector<unsigned> sequence(input.tiles.size());
    std::iota(sequence.begin(), sequence.end(), 0);
    auto shuffled = sequence;
    std::mt19937_64 generator(0x42424e);
    std::shuffle(shuffled.begin(), shuffled.end(), generator);
    const auto flat = output / "tiles.i16";
    const auto compressed = output / "external";
    const auto sqlite = output / "tiles.sqlite";
    const auto tiff = output / "tiled.tif";
    const auto cog = output / "cloud-optimized.tif";

    const auto write = [](auto&& function) {
        const auto start = Clock::now();
        function();
        return milliseconds(start);
    };
    const auto flatBuild = write([&] { writeFlat(flat, input); });
    const auto externalBuild = write([&] { writeSeparate(compressed, input); });
    const auto sqliteBuild = write([&] { writeSQLite(sqlite, input); });
    const auto tiffBuild = write([&] { writeRaster(*raster, tiff, "GTiff",
        {"TILED=YES", "BLOCKXSIZE=32", "BLOCKYSIZE=32", "COMPRESS=NONE"}); });
    const auto cogBuild = write([&] { writeRaster(*raster, cog, "COG",
        {"BLOCKSIZE=128", "COMPRESS=ZSTD", "LEVEL=3", "OVERVIEWS=NONE"}); });
    raster.reset();

    std::cout << "tiles," << input.tiles.size() << "\n"
              << "samples_per_tile," << samples * samples << "\n"
              << "format,logical_bytes,allocated_bytes,files,write_ms,warm_sequential_ms,warm_random_ms";
    if (cold) std::cout << ",advised_cold_sequential_ms,advised_cold_random_ms";
    std::cout << '\n';
    const auto row = [&](std::string_view name, const fs::path& path, double build, auto&& reader) {
        const auto size = storageSize(path);
        // Include each backend's reopen cost. Prime the filesystem with a full pass.
        reader(sequence);
        reader(shuffled);
        const auto sequential = write([&] { reader(sequence); });
        const auto random = write([&] { reader(shuffled); });
        std::cout << name << ',' << size.logical << ',' << size.allocated << ',' << size.files << ','
                  << std::fixed << std::setprecision(2) << build << ',' << sequential << ',' << random;
        if (cold) {
            flushAndEvict(path);
            const auto coldSequential = write([&] { reader(sequence); });
            flushAndEvict(path);
            const auto coldRandom = write([&] { reader(shuffled); });
            std::cout << ',' << coldSequential << ',' << coldRandom;
        }
        std::cout << '\n';
    };
    for (const auto& path : {sourcePath, tiff, cog}) {
        const auto name = path == sourcePath ? "source" : path == tiff ? "tiled-geotiff" : "cog-zstd";
        const auto build = path == sourcePath ? 0.0 : path == tiff ? tiffBuild : cogBuild;
        row(name, path, build, [&](auto order) {
            auto dataset = openRaster(path);
            readTiles(input, order, [&](unsigned tile) { return window(*dataset, tile, input.columns); });
        });
    }
    row("fixed-pread", flat, flatBuild, [&](auto order) {
        const File fixed(flat);
        readTiles(input, order, [&](unsigned tile) {
            Tile values;
            require(pread(fixed.fd, values.data(), sizeof values, off_t(tile) * sizeof values) == sizeof values,
                    "Could not read fixed tile");
            return values;
        });
    });
    row("fixed-mmap", flat, flatBuild, [&](auto order) {
        const File fixed(flat);
        const auto byteCount = input.tiles.size() * sizeof(Tile);
        void* mapping = mmap(nullptr, byteCount, PROT_READ, MAP_PRIVATE, fixed.fd, 0);
        require(mapping != MAP_FAILED, "Could not memory-map fixed tiles");
        const auto unmap = [byteCount](void* address) { munmap(address, byteCount); };
        const std::unique_ptr<void, decltype(unmap)> mapped(mapping, unmap);
        readTiles(input, order, [&](unsigned tile) {
            Tile values;
            std::memcpy(values.data(), static_cast<const char*>(mapped.get()) + tile * sizeof values, sizeof values);
            return values;
        });
    });
    row("external-zstd", compressed, externalBuild, [&](auto order) {
        auto zstd = encodeBuffer();
        readTiles(input, order, [&](unsigned tile) {
            const File file(tileFile(compressed, tile));
            const auto count = read(file.fd, zstd.data(), zstd.size());
            require(count > 0, "Could not read compressed external tile");
            return decode(zstd.data(), count);
        });
    });
    row("sqlite-zstd", sqlite, sqliteBuild, [&](auto order) {
        auto db = database(sqlite, SQLITE_OPEN_READONLY);
        auto select = statement(db.get(), "SELECT payload FROM tiles WHERE id=?");
        readTiles(input, order, [&](unsigned tile) {
            sqlite3_bind_int64(select.get(), 1, tile);
            require(sqlite3_step(select.get()) == SQLITE_ROW, "Could not read compressed SQLite tile");
            auto values = decode(sqlite3_column_blob(select.get(), 0), sqlite3_column_bytes(select.get(), 0));
            sqlite3_reset(select.get());
            return values;
        });
    });
}
} // namespace

int main(int argc, char** argv) try {
    const bool cold = argc == 4 && std::string_view(argv[3]) == "--drop-file-cache";
    require(argc == 3 || cold, "Usage: benchmark-terrain-storage INPUT_RASTER NEW_OUTPUT_DIRECTORY [--drop-file-cache]");
    require(fs::create_directory(argv[2]), "The output directory must be new");
    GDALAllRegister();
    GDALSetCacheMax64(cacheBytes);
    compareStorage(argv[1], argv[2], cold);
    return 0;
} catch (const std::exception& error) {
    std::cerr << "Terrain storage benchmark: " << error.what() << '\n';
    return 1;
}
