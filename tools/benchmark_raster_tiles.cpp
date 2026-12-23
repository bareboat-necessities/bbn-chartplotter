/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

// Times BSB/KAP tile preparation without a viewer. Each row samples adjacent
// 258 x 258 tiles around the panel centre and prints a digest of their pixels,
// so that two builds can be compared for both speed and output.
#include "charts/geographic_coverage.hpp"
#include "raster/bsb_chart.hpp"
#include "raster/raster_tile_cache.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "util/xxhash64.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

constexpr unsigned interiorPixels = 256;
constexpr unsigned tilePixels = 258;
constexpr int columns = 4, rows = 3;

double milliseconds(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

double median(std::vector<double> values) {
    std::ranges::sort(values);
    return values[values.size() / 2];
}

struct Tile {
    chart::Bounds interior, padded;
};

std::vector<Tile> grid(chart::Point centre, double pixel) {
    std::vector<Tile> tiles;
    const auto span = interiorPixels * pixel;
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < columns; ++x) {
            const auto west = centre.x + (x - columns / 2) * span;
            const auto north = centre.y + (rows / 2 - y) * span;
            const chart::Bounds box{west, north - span, west + span, north};
            tiles.push_back({box, {box.west - pixel, box.south - pixel, box.east + pixel, box.north + pixel}});
        }
    }
    return tiles;
}

void report(std::string_view name, double footprint, double elapsed, std::uint64_t digest) {
    std::cout << std::left << std::setw(20) << name << std::right << std::fixed << std::setprecision(2)
              << std::setw(8) << footprint << std::setprecision(3) << std::setw(12) << elapsed << "  "
              << std::hex << std::setw(16) << digest << std::dec << std::endl;
}

// Reopen stored tiles through a new cache, as after a viewer restart.
void timeStore(const fs::path& directory, const std::vector<Tile>& tiles,
               const std::vector<std::shared_ptr<const chart::ChartRasterTile>>& ready, double footprint, int repeat) {
    const auto generation = directory / std::string(64, 'b');
    const auto key = [&](std::size_t i) {
        return chart::RasterTileKey{generation, 20, static_cast<std::int64_t>(i), 1, chart::RasterScaling::detail};
    };
    const auto writing = Clock::now();
    {
        chart::RasterTileCache cache(directory);
        for (std::size_t i = 0; i < tiles.size(); ++i) cache.remember(key(i), ready[i], chart::RasterPass::prepare);
        if (!cache.flushWrites()) throw std::runtime_error("Cannot store benchmark tiles");
    }
    report("store write", footprint, milliseconds(writing) / static_cast<double>(tiles.size()), 0);
    std::vector<double> elapsed;
    for (int run = 0; run < repeat; ++run) {
        chart::RasterTileCache cache(directory);
        const auto reading = Clock::now();
        for (std::size_t i = 0; i < tiles.size(); ++i) {
            const auto tile = cache.lookup(key(i), tiles[i].interior, tiles[i].padded, tilePixels, tilePixels);
            if (!tile || tile->raster.rgba != ready[i]->raster.rgba) throw std::runtime_error("Stored tile differs");
        }
        elapsed.push_back(milliseconds(reading) / static_cast<double>(tiles.size()));
    }
    report("store read", footprint, median(elapsed), 0);
}

} // namespace

int main(int argc, const char* const* argv) {
    try {
        if (argc < 2 || argc > 5) {
            throw std::invalid_argument("Usage: raster-tile-benchmark panel.KAP [workers] [repeat] [new-store-directory]");
        }
        const fs::path panel = argv[1];
        const int workers = argc > 2 ? std::stoi(argv[2]) : 0;
        const int repeat = argc > 3 ? std::stoi(argv[3]) : 3;
        const fs::path store = argc > 4 ? argv[4] : "";
        if (workers < 0 || workers > 64 || repeat < 1 || repeat > 100 || (!store.empty() && fs::exists(store))) {
            throw std::invalid_argument("Expected 0-64 workers, 1-100 repetitions and an unused store directory");
        }
        std::optional<chart::WorkerPool> pool;
        if (workers) pool.emplace(workers, nullptr, chart::WorkerPool::CountPolicy::headless);
        auto* helpers = pool ? &*pool : nullptr;

        std::cout << "case                 footprint     ms/tile  pixel digest\n";
        const auto coldOpen = Clock::now();
        chart::Bounds extent;
        std::uint32_t width{};
        {
            const auto chart = chart::BsbChart::open(panel);
            extent = chart->metadata().coverage.envelope;
            width = chart->metadata().columns;
        }
        report("first open", 0, milliseconds(coldOpen), 0);
        std::vector<double> opens;
        for (int run = 0; run < repeat; ++run) {
            chart::BsbReaderCache readers(nullptr, helpers);
            const auto start = Clock::now();
            static_cast<void>(readers.minimumProjectedMetresPerPixel(panel));
            opens.push_back(milliseconds(start));
        }
        report("reopen", 0, median(opens), 0);

        const auto lower = chart::mercator(extent.west, extent.south);
        const auto upper = chart::mercator(extent.east, extent.north);
        const chart::Point centre{(lower.x + upper.x) / 2, (lower.y + upper.y) / 2};
        const auto native = (upper.x - lower.x) / width;
        for (const auto scaling : {chart::RasterScaling::original, chart::RasterScaling::detail}) {
            // Source pixels per output pixel, on each axis.
            for (const double footprint : {0.3, 0.6, 0.9, 1.3, 2.0, 2.7, 4.0, 8.0}) {
                const auto tiles = grid(centre, native * footprint);
                std::vector<double> elapsed;
                std::vector<std::shared_ptr<const chart::ChartRasterTile>> ready;
                chart::Xxh64 digest;
                for (int run = 0; run < repeat; ++run) {
                    chart::BsbReaderCache readers(nullptr, helpers);
                    static_cast<void>(readers.minimumProjectedMetresPerPixel(panel));
                    const auto start = Clock::now();
                    for (const auto& tile : tiles) {
                        auto window = readers.readWindow(panel, tile.padded, tilePixels, tilePixels, {}, scaling);
                        if (!window) throw std::runtime_error("Cannot sample benchmark tile");
                        if (run) continue;
                        digest.add(window->raster.rgba.data(), window->raster.rgba.size());
                        ready.push_back(std::make_shared<chart::ChartRasterTile>(chart::ChartRasterTile{
                            std::move(window->raster), tile.interior, {}, scaling != chart::RasterScaling::original}));
                    }
                    elapsed.push_back(milliseconds(start) / static_cast<double>(tiles.size()));
                }
                const bool detail = scaling == chart::RasterScaling::detail;
                report(detail ? "detail" : "original", footprint, median(elapsed), digest.value());
                if (detail && footprint == 1.3 && !store.empty()) timeStore(store, tiles, ready, footprint, repeat);
            }
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
