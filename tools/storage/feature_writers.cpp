// Copyright (c) 2026 Mikhail Grushinskiy
// Offline index-only experiment. Each output is private to this benchmark.
// No inventory heads are published. Never open these shards as a chart cache.
#include "charts/feature_store.hpp"
#include "charts/inventory_store.hpp"
#include "sqlite/sqlite.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <filesystem>
#include <future>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace chart;
struct Cell {
    DatasetVersionRef version;
    std::uint64_t order;
    ChartRecordSource records;
};

void writeShard(const std::filesystem::path& directory, const std::vector<Cell>& cells,
                unsigned shard, unsigned shards, unsigned workers, bool parallel) {
    const auto file = directory / ("features-" + std::to_string(shard) + ".sqlite");
    const auto authority = directory / ("inventory-" + std::to_string(shard) + ".sqlite");
    InventoryStore inventory(authority);
    FeatureStore writer(file, FeatureStore::Mode::readWrite,
                        {.pageCacheKiB = 32768 / shards, .inventory = authority,
                         .parallelEncoding = parallel, .profile = true});
    writer.bindInventory(authority);
    if (!writer.beginInitialImport()) throw std::runtime_error("Expected a fresh index");
    for (std::size_t first = shard; first < cells.size(); first += 192 * shards) {
        const auto last = std::min(cells.size(), first + 192 * shards);
        writer.stageGroup([&](const auto& stage) {
            std::atomic_size_t next{first};
            std::vector<std::future<void>> jobs;
            for (unsigned i = 0; i < workers; ++i) {
                jobs.push_back(std::async(std::launch::async, [&] {
                    for (auto index = next.fetch_add(shards); index < last; index = next.fetch_add(shards)) {
                        const auto& cell = cells[index];
                        stage(cell.version, cell.records, {}, {});
                    }
                }));
            }
            for (auto& job : jobs) job.get();
        });
    }
    writer.endInitialImport();
    for (std::size_t i = shard; i < cells.size(); i += shards) {
        if (writer.managedRecordOrder(cells[i].version) != cells[i].order)
            throw std::runtime_error("Record order mismatch for " + cells[i].version.member);
    }
}
} // namespace

int main(int argc, char** argv) try {
    if (argc != 6) throw std::invalid_argument("feature-writers INPUT.sqlite NEW_DIRECTORY SHARDS WORKERS parallel|stream");
    const unsigned shards = std::stoul(argv[3]), workers = std::stoul(argv[4]);
    const std::string mode = argv[5];
    if (!shards || workers > 64 || !workers || workers % shards || (mode != "parallel" && mode != "stream"))
        throw std::invalid_argument("Use 1-64 workers evenly divisible by shards and parallel or stream");
    const std::filesystem::path output(argv[2]);
    if (!std::filesystem::create_directory(output)) throw std::runtime_error("Output directory must be new");
    FeatureStore reader(argv[1], FeatureStore::Mode::readOnly);
    std::vector<Cell> cells;
    std::size_t count = 0;
    {
        auto db = sqlite::open(argv[1], SQLITE_OPEN_READONLY);
        sqlite::Statement rows(db.get(), "SELECT source,member,fingerprint,record_order,record_count "
                                         "FROM dataset WHERE managed<>0 ORDER BY id");
        while (rows.row()) {
            DatasetVersionRef version{rows.text(0), rows.text(1), rows.text(2)};
            cells.push_back({version, std::bit_cast<std::uint64_t>(rows.integer(3)), reader.records(version).value()});
            count += rows.integer(4);
        }
    }
    if (cells.empty()) throw std::runtime_error("No managed datasets");
    const auto start = std::chrono::steady_clock::now();
    std::vector<std::future<void>> jobs;
    for (unsigned i = 0; i < shards; ++i) {
        jobs.push_back(std::async(std::launch::async, [&, i] {
            writeShard(output, cells, i, shards, workers / shards, mode == "parallel");
        }));
    }
    for (auto& job : jobs) job.get();
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
    std::cout << "shards=" << shards << " workers=" << workers << " mode=" << mode
              << " verified=" << cells.size() << " records=" << count << " wall=" << elapsed.count() << '\n';
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
