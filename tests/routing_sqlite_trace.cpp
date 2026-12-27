// Optional Linux benchmark instrument for dynamically linked SQLite.
// No SQL text, parameter values, filenames or chart data are logged.
#include <sqlite3.h>
#include <atomic>
#include <cstdio>

namespace {
std::atomic<unsigned long long> connections{}, closed{}, statements{}, hits{}, misses{};

int observe(unsigned kind, void *, void *handle, void *) {
    if (kind == SQLITE_TRACE_STMT)
        ++statements;
    if (kind == SQLITE_TRACE_CLOSE) {
        auto *db = static_cast<sqlite3 *>(handle);
        int value{}, unused{};
        if (sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_HIT, &value, &unused, 0) == SQLITE_OK && value > 0)
            hits += value;
        if (sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_MISS, &value, &unused, 0) == SQLITE_OK && value > 0)
            misses += value;
        ++closed;
    }
    return 0;
}

int instrument(sqlite3 *db, char **, const sqlite3_api_routines *) {
    ++connections;
    return sqlite3_trace_v2(db, SQLITE_TRACE_STMT | SQLITE_TRACE_CLOSE, observe, nullptr);
}

__attribute__((constructor)) void start() {
    sqlite3_auto_extension(reinterpret_cast<void (*)()>(instrument));
}

__attribute__((destructor)) void report() {
    if (connections)
        std::fprintf(stderr, "SQLite connections=%llu closed=%llu statements=%llu hits=%llu misses=%llu\n",
                     connections.load(), closed.load(), statements.load(), hits.load(), misses.load());
}
} // namespace
