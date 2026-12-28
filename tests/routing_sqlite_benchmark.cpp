// g++ -std=c++20 -O2 -Isrc tests/routing_sqlite_benchmark.cpp -lsqlite3 -o bench
// bench /path/to/routing.sqlite
#include "routing/compact_store.hpp"
#include <chrono>
#include <filesystem>
#include <iostream>

int main(int argc, char** argv) try {
    if (argc != 2) return 2;
    auto db = sqlite::open(argv[1], SQLITE_OPEN_READONLY);
    auto start = std::chrono::steady_clock::now();
    const auto [outlines, triangles] = chart_api::chart::routing::compact::counts(db.get(), true);
    auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
    sqlite::Statement totals(db.get(), "SELECT count(*),sum(length(outline)),sum(length(mesh)) FROM geometry");
    if (!totals.row()) return 1;
    std::cout << "bytes=" << std::filesystem::file_size(argv[1]) << " rows=" << totals.integer(0)
              << " outlines=" << outlines << " outline_bytes=" << totals.integer(1)
              << " triangles=" << triangles << " mesh_bytes=" << totals.integer(2)
              << " verify_seconds=" << seconds << '\n';
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
