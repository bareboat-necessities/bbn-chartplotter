// SPDX-License-Identifier: GPL-3.0-or-later
// Isolates the normalized cache from raster I/O and Vulkan presentation.
#if __has_include("cache/terrain_store.hpp")
#include "cache/terrain_store.hpp"
#else
#include "terrain/terrain_store.hpp" // Historical benchmark checkout.
#endif

#include <chrono>
#include <filesystem>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

double milliseconds(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

} // namespace

int main(int argc, const char* const* argv) {
    try {
        if (argc < 3 || argc > 4) throw std::invalid_argument("Usage: cache-benchmark new-database tiles [batch]");
        const fs::path database = argv[1];
        const int count = std::stoi(argv[2]);
        const bool batch = argc == 4 && std::string_view(argv[3]) == "batch";
        if (count < 1 || count > 8000 || (argc == 4 && !batch) || fs::exists(database) ||
            fs::exists(database.string() + "-wal") || fs::exists(database.string() + "-shm")) {
            throw std::invalid_argument("Expected an unused database path and 1 to 8000 tiles");
        }
#ifndef BBN_BENCHMARK_BATCH
        if (batch) throw std::invalid_argument("Batching requires a build with BBN_BENCHMARK_BATCH");
#endif

        std::mt19937 random(7342);
        chart::HeightTile sample;
        sample.provenance = {"fixture", "2026", "NAVD88", 10.0F, 1.25F, chart::TerrainDatumStatus::transformed};
        for (auto& height : sample.elevations) {
            height = static_cast<std::int16_t>(static_cast<int>(random() % 22000) - 11000);
        }
        std::vector<chart::HeightTile> tiles(count, sample);
        for (int index = 0; index < count; ++index) tiles[index].id = {10, index % 1024, index / 1024};
        constexpr std::string_view generation = "benchmark";
#ifdef BBN_BENCHMARK_BATCH
        std::vector<chart::TerrainCacheEntry> entries;
        if (batch) {
            entries.reserve(tiles.size());
            for (const auto& tile : tiles) entries.push_back({generation, tile, {}});
        }
#endif
        int written = 0;
        const auto writeStart = Clock::now();
        {
            chart::TerrainStore store(database);
#ifdef BBN_BENCHMARK_BATCH
            if (batch) {
                written = static_cast<int>(store.writeBatch(entries));
            } else
#endif
            {
                for (const auto& tile : tiles) written += store.write(generation, tile);
            }
        }
        const auto writeTime = milliseconds(writeStart);
        int hits = 0;
        double readTime{};
        {
            chart::TerrainStore store(database);
            const auto readStart = Clock::now();
            for (const auto& tile : tiles) hits += store.read(tile.id, generation).has_value();
            readTime = milliseconds(readStart);
        }
        std::cout << (batch ? "batch" : "single") << ',' << written << ',' << hits << ',' << writeTime << ','
                  << readTime << ',' << fs::file_size(database) << '\n';
        return written == count && hits == count ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
