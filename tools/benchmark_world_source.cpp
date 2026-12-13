/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/terrain_source.hpp"
#include "terrain/terrain_store.hpp"

#include <gdal_priv.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <string_view>
#include <sys/resource.h>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

double milliseconds(Clock::duration duration) {
    return std::chrono::duration<double, std::milli>(duration).count();
}

int positiveInt(std::string_view value, int maximum) {
    int parsed{};
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), parsed);
    if (error != std::errc{} || end != value.data() + value.size() || parsed < 1 || parsed > maximum) return 0;
    return parsed;
}

struct IoCounters {
    std::uint64_t readBytes{}, writeBytes{}, syscallReadBytes{}, syscallWriteBytes{};
};

IoCounters ioCounters() {
    std::ifstream file("/proc/self/io");
    IoCounters result;
    std::string name;
    std::uint64_t value;
    while (file >> name >> value) {
        if (name == "read_bytes:") result.readBytes = value;
        else if (name == "write_bytes:") result.writeBytes = value;
        else if (name == "rchar:") result.syscallReadBytes = value;
        else if (name == "wchar:") result.syscallWriteBytes = value;
    }
    return result;
}

double cpuSeconds(timeval time) {
    return time.tv_sec + time.tv_usec / 1'000'000.0;
}

chart::TerrainTileId tileAt(int zoom, std::uint64_t index) {
    chart::TerrainTileId id{zoom};
    for (int bit = 0; bit < zoom; ++bit) {
        id.x |= static_cast<int>((index >> (2 * bit)) & 1) << bit;
        id.y |= static_cast<int>((index >> (2 * bit + 1)) & 1) << bit;
    }
    return id;
}

int throughput(chart::WorldTerrainSource& source, const std::filesystem::path& cache,
               int workers, int tileCount, int zoom, bool spatial) {
    std::vector<chart::TerrainTileId> tiles;
    tiles.reserve(tileCount);
    const auto available = std::uint64_t{1} << (2 * zoom);
    for (int index = 0; index < tileCount; ++index) tiles.push_back(tileAt(zoom, index * available / tileCount));
    if (!spatial) {
        std::mt19937 rng(26);
        std::shuffle(tiles.begin(), tiles.end(), rng);
    }
    std::atomic<int> next{}, ready{};
    std::vector<double> workerTimes(workers);
    const auto cacheAtStart = chart::normalizedTerrainStatus(cache, false);
    rusage cpuAtStart{}, cpuAtEnd{};
    getrusage(RUSAGE_SELF, &cpuAtStart);
    const auto ioAtStart = ioCounters();
    const auto start = Clock::now();
    {
        std::vector<std::jthread> threads;
        for (int worker = 0; worker < workers; ++worker) {
            threads.emplace_back([&, worker] {
                const auto active = Clock::now();
                for (int index = next.fetch_add(1); index < tileCount; index = next.fetch_add(1)) {
                    if (source.load(tiles[index], {}, true)) ++ready;
                }
                workerTimes[worker] = milliseconds(Clock::now() - active);
            });
        }
    }
    source.flushPrepared();
    const auto elapsed = milliseconds(Clock::now() - start);
    const auto ioAtEnd = ioCounters();
    getrusage(RUSAGE_SELF, &cpuAtEnd);
    const auto cacheAtEnd = chart::normalizedTerrainStatus(cache, false);
    const double cpu = cpuSeconds(cpuAtEnd.ru_utime) - cpuSeconds(cpuAtStart.ru_utime) +
                       cpuSeconds(cpuAtEnd.ru_stime) - cpuSeconds(cpuAtStart.ru_stime);
    double activeTime = 0;
    for (const auto duration : workerTimes) activeTime += duration;
    std::cout << "tiles=" << ready << " workers=" << workers << " zoom=" << zoom
              << " order=" << (spatial ? "spatial" : "random") << " elapsed_ms=" << elapsed
              << " tiles_per_second=" << ready * 1000 / elapsed << " cpu_cores=" << cpu * 1000 / elapsed
              << " worker_occupancy=" << activeTime / (workers * elapsed)
              << " peak_rss_kib=" << cpuAtEnd.ru_maxrss
              << " voluntary_switches=" << cpuAtEnd.ru_nvcsw - cpuAtStart.ru_nvcsw
              << " io_read_bytes=" << ioAtEnd.readBytes - ioAtStart.readBytes
              << " io_write_bytes=" << ioAtEnd.writeBytes - ioAtStart.writeBytes
              << " syscall_read_bytes=" << ioAtEnd.syscallReadBytes - ioAtStart.syscallReadBytes
              << " syscall_write_bytes=" << ioAtEnd.syscallWriteBytes - ioAtStart.syscallWriteBytes
              << " cache_rows_before=" << cacheAtStart.rows << " cache_rows_after=" << cacheAtEnd.rows
              << " cache_bytes_before=" << cacheAtStart.bytes << " cache_bytes_after=" << cacheAtEnd.bytes << '\n';
    return ready == tileCount ? 0 : 3;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[2]) == "--bootstrap") {
        chart::WorldTerrainSource source(argv[1]);
        constexpr std::array ids{
            chart::TerrainTileId{}, chart::TerrainTileId{1, 0, 0}, chart::TerrainTileId{1, 1, 0},
            chart::TerrainTileId{1, 0, 1}, chart::TerrainTileId{1, 1, 1},
        };
        for (const auto id : ids) {
            if (!source.load(id, {}, true)) return 3;
        }
        source.flushPrepared();
        return 0;
    }
    const int workers = argc >= 3 ? positiveInt(argv[2], 64) : 0;
    const int tiles = argc >= 4 ? positiveInt(argv[3], 100'000) : 128;
    const int zoom = argc >= 5 ? positiveInt(argv[4], chart::maximumTerrainZoom) : 5;
    const std::string_view order = argc >= 6 ? argv[5] : "random";
    if (argc < 2 || argc > 6 || (argc >= 3 && workers == 0) || tiles == 0 || zoom == 0 ||
        static_cast<std::uint64_t>(tiles) > (std::uint64_t{1} << (2 * zoom)) ||
        (order != "random" && order != "spatial")) {
        std::cerr << "Usage: benchmark-world-source CACHE [WORKERS [TILES [ZOOM [random|spatial]]]]\n"
                     "       benchmark-world-source CACHE --bootstrap\n";
        return 2;
    }

    const auto start = Clock::now();
    chart::WorldTerrainSource source(argv[1]);
    if (!source.load({})) return 3;
    const auto root = Clock::now();
    if (workers) return throughput(source, argv[1], workers, tiles, zoom, order == "spatial");

    if (!source.load({5, 9, 12})) return 3;
    const auto detail = Clock::now();
    std::cout << "root_ms=" << milliseconds(root - start) << " detail_ms=" << milliseconds(detail - root)
              << " gdal_drivers=" << GetGDALDriverManager()->GetDriverCount() << '\n';
}
