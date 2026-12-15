// Linux benchmark. Link against each revision with build-read.sh SOURCE BUILD navigation.
// Usage: storage-navigation features.sqlite provider lon lat width [type]
#include "versions.hpp"
#include "util/xxhash64.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <set>

namespace {
using namespace chart;
using Clock = std::chrono::steady_clock;
sqlite3* connection;
struct Counters {
    long long prepares{}, steps{}, scans{}, sorts{};
    std::set<std::string> plans;
};
Counters* active;

int trace(unsigned, void*, void* ptr, void*) {
    auto* stmt = static_cast<sqlite3_stmt*>(ptr);
    active->steps += sqlite3_stmt_status(stmt, SQLITE_STMTSTATUS_VM_STEP, 1);
    active->scans += sqlite3_stmt_status(stmt, SQLITE_STMTSTATUS_FULLSCAN_STEP, 1);
    active->sorts += sqlite3_stmt_status(stmt, SQLITE_STMTSTATUS_SORT, 1);
    if (const auto* sql = sqlite3_sql(stmt); sql && std::string_view(sql).find("feature_extent") != std::string_view::npos)
        active->plans.insert(sql);
    return 0;
}

int cache(int op) {
    int value, high;
    if (sqlite3_db_status(connection, op, &value, &high, 1) != SQLITE_OK) throw std::runtime_error("db_status");
    return value;
}

void profile(std::string_view provider, std::string_view operation, const auto& run) {
    const auto expected = run();
    std::vector<double> times;
    for (int i = 0; i < 21; ++i) {
        const auto start = Clock::now();
        if (run() != expected) throw std::runtime_error("unstable results");
        times.push_back(std::chrono::duration<double, std::micro>(Clock::now() - start).count());
    }
    std::ranges::sort(times);
    // Profile one more invocation separately. Discard counters from timed pool reuses.
    for (auto* s = sqlite3_next_stmt(connection, nullptr); s; s = sqlite3_next_stmt(connection, s))
        for (int op : {SQLITE_STMTSTATUS_VM_STEP, SQLITE_STMTSTATUS_FULLSCAN_STEP, SQLITE_STMTSTATUS_SORT})
            sqlite3_stmt_status(s, op, 1);
    cache(SQLITE_DBSTATUS_CACHE_HIT);
    cache(SQLITE_DBSTATUS_CACHE_MISS);
    Counters stats;
    active = &stats;
    sqlite3_trace_v2(connection, SQLITE_TRACE_PROFILE, trace, nullptr);
    if (run() != expected) throw std::runtime_error("profile changed result");
    sqlite3_trace_v2(connection, 0, nullptr, nullptr);
    active = nullptr;
    std::cout << provider << '\t' << operation << '\t' << times[10] << '\t' << times[19] << '\t'
              << stats.steps << '\t' << stats.scans << '\t' << stats.sorts << '\t' << stats.prepares << '\t'
              << cache(SQLITE_DBSTATUS_CACHE_HIT) << '\t' << cache(SQLITE_DBSTATUS_CACHE_MISS)
              << '\t' << expected.first << '\t' << expected.second << '\n';
    for (const auto& sql : stats.plans) {
        sqlite3_stmt* raw{};
        if (sqlite3_prepare_v2(connection, ("EXPLAIN QUERY PLAN " + sql).c_str(), -1, &raw, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(connection));
        const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> plan(raw, sqlite3_finalize);
        while (sqlite3_step(raw) == SQLITE_ROW)
            std::cerr << provider << '\t' << operation << '\t' << sqlite3_column_text(raw, 3) << '\n';
    }
}
} // namespace

extern "C" int __real_sqlite3_prepare_v2(sqlite3*, const char*, int, sqlite3_stmt**, const char**);
extern "C" int __wrap_sqlite3_prepare_v2(sqlite3* db, const char* sql, int n, sqlite3_stmt** s, const char** tail) {
    connection = db;
    if (active) ++active->prepares;
    return __real_sqlite3_prepare_v2(db, sql, n, s, tail);
}

int main(int argc, char** argv) {
    if (argc != 6 && argc != 7) return 2;
    const double x = std::stod(argv[3]), y = std::stod(argv[4]), r = std::stod(argv[5]) / 2;
    const FeatureQueryExtent view{x-r, y-r, x+r, y+r};
    FeatureStore store(argv[1], FeatureStore::Mode::readOnly);
    const auto type = argc == 7 ? argv[6] : "";
    std::optional<SpatialQueryCursor> cursor;
    const auto page = [&](bool continuation, bool details) {
        Xxh64 digest;
        int count{};
        const auto add = [&](const IndexedFeature& hit) {
            for (auto* s : {&hit.summary.cell, &hit.summary.sourceId, &hit.summary.type, &hit.summary.name})
                digest.add(s->c_str(), s->size() + 1);
            if (!hit.geometry.empty()) digest.add(hit.geometry.data(), hit.geometry.size());
        };
        const auto scan = store.visitSpatialCandidates(view, type, continuation ? cursor : std::nullopt, 25, add,
            [&](const IndexedFeature& hit) {
                add(hit);
                ++count;
                if (details) {
                    const auto row = hit.details();
                    for (const auto& link : row.links) digest.add(&link.resolution, sizeof(link.resolution));
                }
                return true;
            });
        if (scan.cancelled || scan.catalogueChanged || scan.cursorScopeMismatch) throw std::runtime_error("scan");
        if (!continuation) cursor = scan.next;
        digest.add(&scan.coverageCandidateLimit, sizeof(bool));
        digest.add(&scan.candidateLimit, sizeof(bool));
        return std::pair{count, digest.value()};
    };
    std::cout << "provider\tquery\tp50_us\tp95_us\tvm\tfullscan\tsort\tprepare\thit\tmiss\trows\tdigest\n";
    profile(argv[2], "first", [&] { return page(false, false); });
    if (cursor) profile(argv[2], "next", [&] { return page(true, false); });
    profile(argv[2], "details", [&] { return page(false, true); });
    profile(argv[2], "text+bounds", [&] {
        const auto hits = store.search({"light", type, view, 25});
        Xxh64 digest;
        for (const auto& h : hits) digest.add(h.sourceId.c_str(), h.sourceId.size()+1);
        return std::pair{hits.size(), digest.value()};
    });
}
