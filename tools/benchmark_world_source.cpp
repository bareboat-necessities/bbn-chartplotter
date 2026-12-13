/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/terrain_source.hpp"

#include <gdal_priv.h>

#include <atomic>
#include <charconv>
#include <chrono>
#include <iostream>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

double milliseconds(Clock::duration duration) {
    return std::chrono::duration<double, std::milli>(duration).count();
}

int workersFrom(std::string_view value) {
    int workers{};
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), workers);
    if (error != std::errc{} || end != value.data() + value.size() || workers < 1 || workers > 8) return 0;
    return workers;
}

int throughput(chart::WorldTerrainSource& source, int workers) {
    constexpr int tileCount = 128;
    std::atomic<int> next{}, ready{};
    const auto start = Clock::now();
    {
        std::vector<std::jthread> threads;
        for (int worker = 0; worker < workers; ++worker) {
            threads.emplace_back([&] {
                for (int index = next.fetch_add(1); index < tileCount; index = next.fetch_add(1)) {
                    const chart::TerrainTileId id{5, (index * 19) % 32, (index / 32 * 7 + index * 5) % 32};
                    if (source.load(id)) ++ready;
                }
            });
        }
    }
    const auto elapsed = milliseconds(Clock::now() - start);
    std::cout << "tiles=" << ready << " workers=" << workers << " elapsed_ms=" << elapsed
              << " tiles_per_second=" << ready * 1000 / elapsed << '\n';
    return ready == tileCount ? 0 : 3;
}

} // namespace

int main(int argc, char** argv) {
    const int workers = argc == 3 ? workersFrom(argv[2]) : 0;
    if (argc < 2 || argc > 3 || (argc == 3 && workers == 0)) {
        std::cerr << "Usage: benchmark-world-source CACHE [WORKERS]\n";
        return 2;
    }

    const auto start = Clock::now();
    chart::WorldTerrainSource source(argv[1]);
    if (!source.load({})) return 3;
    const auto root = Clock::now();
    if (workers) return throughput(source, workers);

    if (!source.load({5, 9, 12})) return 3;
    const auto detail = Clock::now();
    std::cout << "root_ms=" << milliseconds(root - start) << " detail_ms=" << milliseconds(detail - root)
              << " gdal_drivers=" << GetGDALDriverManager()->GetDriverCount() << '\n';
}
