// Linux fixture. Link with -Wl,--wrap=sqlite3_prepare_v2 against chart-data.
// Build with -DORIGINAL on c4ed98b. Argument is a fresh scratch database.
#include "charts/inventory_store.hpp"
#include <sqlite3.h>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <new>

static std::size_t prepares, allocations, bytes;
void* operator new(std::size_t n) {
    ++allocations;
    bytes += n;
    if (auto* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
extern "C" int __real_sqlite3_prepare_v2(sqlite3*, const char*, int, sqlite3_stmt**, const char**);
extern "C" int __wrap_sqlite3_prepare_v2(sqlite3* db, const char* sql, int n, sqlite3_stmt** s, const char** tail) {
    ++prepares;
    return __real_sqlite3_prepare_v2(db, sql, n, s, tail);
}

int main(int argc, char** argv) {
    using namespace chart;
    using Clock = std::chrono::steady_clock;
    if (argc != 2 || std::filesystem::exists(argv[1])) return 2;
    InventoryStore store(argv[1]);
    auto measure = [&](const char* name, auto fn) {
        prepares = allocations = bytes = 0;
        const auto start = Clock::now();
        const auto payload = fn();
        const auto ms = std::chrono::duration<double, std::milli>(Clock::now()-start).count();
        std::cout << name << '\t' << ms << '\t' << prepares << '\t' << allocations << '\t' << bytes << '\t' << payload << '\n';
    };
    for (const std::string phase : {"full", "unchanged", "incremental"}) measure(phase.c_str(), [&] {
        const auto build = [&] {
            std::vector<InventoryRevision> rows(1000);
            for (std::size_t i = 0; i < rows.size(); ++i) {
                auto& r = rows[i];
                r.identity = r.cell.cell = "fixture-" + std::to_string(i);
                r.cell.fingerprint = std::string(64, i == 0 && phase == "incremental" ? 'b' : 'a');
                r.polygons.push_back({{-74,40,-73,41}, std::vector<std::uint8_t>(4096, 1), false});
                r.polygons.push_back({{-73.9,40.1,-73.8,40.2}, std::vector<std::uint8_t>(512, 2), true});
            }
            return rows;
        };
        const auto version = phase == "incremental" ? "second" : "first";
#ifdef ORIGINAL
        store.replaceCatalogue("test", version, build(), {}, true);
#else
        store.refreshCatalogue("test", version, build, {}, true);
#endif
        return 0;
    });
    for (int i = 0; i < 2; ++i) measure(i ? "bounds" : "exact", [&] {
        const Bounds view{-74,40,-73,41};
#ifdef ORIGINAL
        auto rows = store.candidates("test", view);
#else
        auto rows = store.candidates("test", view, {}, i ? InventoryCoverage::bounds : InventoryCoverage::polygons);
#endif
        if (rows.size() != 1000 || rows[0].cell.fingerprint != std::string(64,'b')) throw std::runtime_error("revision");
        std::size_t n{};
        for (const auto& row : rows) {
            if (row.cell.coverage.size() != 1) throw std::runtime_error("bounds");
            for (const auto& poly : row.polygons) n += poly.wkb.size();
        }
        return n;
    });
}
