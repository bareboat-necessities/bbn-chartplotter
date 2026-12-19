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
#include <fstream>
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

template<class Query>
void measure(std::string_view name, Query query) {
    using namespace std::chrono;
    std::vector<double> ms;
    std::size_t matches{};
    for (int i = 0; i < 35; ++i) {
        const auto start = steady_clock::now();
        const auto count = query(i % 5);
        if (i < 5) continue;
        ms.push_back(duration<double, std::milli>(steady_clock::now() - start).count());
        matches += count;
    }
    std::sort(ms.begin(), ms.end());
    std::cout << name << " matches=" << matches << " median_ms=" << (ms[14] + ms[15]) / 2
              << " p95_ms=" << ms[28] << std::endl;
}

void japanQueries(const std::filesystem::path& file) {
    FeatureStore reader(file, FeatureStore::Mode::readOnly);
    const auto extent = [](int k) {
        const double x = 139.70 + k * .02;
        return FeatureQueryExtent{x, 35.51, x + .04, 35.55};
    };
    measure("box", [&](int k) { return reader.search({{}, {}, extent(k), 50}).size(); });
    measure("text", [&](int) { return reader.search({"Tokyo", {}, {}, 50}).size(); });
    measure("scan", [&](int k) {
        unsigned n{};
        const auto result = reader.visitSpatialCandidates(extent(k), {}, {}, 50, [](const auto&) {},
            [&](const auto&) { ++n; return true; });
        if (result.cancelled || result.catalogueChanged) throw std::runtime_error("Unstable inventory");
        return n;
    });
    measure("nearby", [&](int k) { return reader.nearby(extent(k).west, 35.53, 1., {}, 50).size(); });
}

} // namespace

int main(int argc, char** argv) try {
    if (argc == 3 && std::string_view(argv[1]) == "--query-japan") {
        japanQueries(argv[2]);
        return 0;
    }
    if (argc != 7) throw std::invalid_argument("feature-writers INPUT.sqlite NEW_DIRECTORY SHARDS WORKERS parallel|stream REGIONS.tsv");
    const unsigned shards = std::stoul(argv[3]), workers = std::stoul(argv[4]);
    const std::string mode = argv[5];
    if (!shards || workers > 64 || !workers || shards > 8 || (mode != "parallel" && mode != "stream"))
        throw std::invalid_argument("Use 1-64 workers and 1-8 shards and parallel or stream");
    const std::filesystem::path output(argv[2]);
    if (!std::filesystem::create_directory(output)) throw std::runtime_error("Output directory must be new");
    FeatureStore reader(argv[1], FeatureStore::Mode::readOnly);
    std::vector<Cell> cells;
    std::size_t count = 0;
    unsigned parts = 0;
    for (unsigned part = 0; part <= parts; ++part) {
        auto path = std::string(argv[1]);
        if (part) path += ".part-" + std::to_string(part - 1) + ".sqlite";
        auto db = sqlite::open(path.c_str(), SQLITE_OPEN_READONLY);
        if (!part) {
            sqlite::Statement schema(db.get(), "SELECT 1 FROM sqlite_schema WHERE name='feature_layout'");
            if (schema.row()) {
                sqlite::Statement countRows(db.get(), "SELECT count FROM feature_layout");
                if (!countRows.row() || countRows.integer(0) < 2 || countRows.integer(0) > 8)
                    throw std::runtime_error("Invalid feature shard count");
                parts = countRows.integer(0);
                continue;
            }
        }
        sqlite::Statement rows(db.get(), "SELECT source,member,fingerprint,record_order,record_count "
                                         "FROM dataset WHERE managed<>0 ORDER BY id");
        while (rows.row()) {
            DatasetVersionRef version{rows.text(0), rows.text(1), rows.text(2)};
            cells.push_back({version, std::bit_cast<std::uint64_t>(rows.integer(3)), reader.records(version).value()});
            count += rows.integer(4);
        }
    }
    if (parts) {
        // Avoid feeding all the cells of a single input shard to a group.
        std::sort(cells.begin(), cells.end(), [](const auto& a, const auto& b) {
            return a.version.fingerprint < b.version.fingerprint;
        });
    }
    if (cells.empty()) throw std::runtime_error("No managed datasets");
    std::ifstream input(argv[6]);
    std::vector<FeatureRegion> regions;
    FeatureRegion region;
    while (input >> region.key >> region.longitude >> region.latitude >> region.weight)
        regions.push_back(region);
    if (!input.eof() || regions.empty()) throw std::runtime_error("Invalid regional weights");
    const auto file = output / "features.sqlite";
    const auto authority = output / "inventory.sqlite";
    InventoryStore inventory(authority);
    const auto start = std::chrono::steady_clock::now();
    {
        FeatureStore writer(file, FeatureStore::Mode::readWrite,
            {.pageCacheKiB = 32768, .inventory = authority, .parallelEncoding = mode == "parallel",
             .profile = true, .shards = shards, .regions = regions});
        if (!writer.beginInitialImport()) throw std::runtime_error("Expected a fresh index");
        for (std::size_t first = 0; first < cells.size(); first += 192) {
            const auto last = std::min(cells.size(), first + 192);
            writer.stageGroup([&](const auto& stage) {
                std::atomic_size_t next{first};
                std::vector<std::future<void>> jobs;
                for (unsigned i = 0; i < workers; ++i) {
                    jobs.push_back(std::async(std::launch::async, [&] {
                        for (auto index = next++; index < last; index = next++) {
                            const auto& cell = cells[index];
                            stage(cell.version, cell.records, {}, {});
                        }
                    }));
                }
                for (auto& job : jobs) job.get();
            });
        }
        writer.endInitialImport();
    }
    FeatureStore reopened(file, FeatureStore::Mode::readOnly);
    for (const auto& cell : cells)
        if (reopened.managedRecordOrder(cell.version) != cell.order)
            throw std::runtime_error("Record order mismatch for " + cell.version.member);
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
    std::cout << "shards=" << shards << " workers=" << workers << " mode=" << mode
              << " verified=" << cells.size() << " records=" << count << " wall=" << elapsed.count() << '\n';
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
