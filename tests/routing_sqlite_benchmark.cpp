// g++ -std=c++20 -O2 tests/routing_sqlite_benchmark.cpp -lsqlite3 -o bench
// bench routing.sqlite fresh-output-file blob|rows
// Offline storage experiment. All input is read-only. Output is disposable.
#include <sqlite3.h>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

struct Database {
    sqlite3 *handle{};
    Database(const char *path, int mode) {
        if (sqlite3_open_v2(path, &handle, mode, nullptr) != SQLITE_OK)
            throw std::runtime_error("Cannot open database");
    }
    ~Database() { sqlite3_close(handle); }
    void exec(const char *sql) {
        if (sqlite3_exec(handle, sql, nullptr, nullptr, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(handle));
    }
    int misses() {
        int count{}, high{};
        if (sqlite3_db_status(handle, SQLITE_DBSTATUS_CACHE_MISS, &count, &high, 1) != SQLITE_OK)
            throw std::runtime_error("No page counters");
        return count;
    }
};
struct Statement {
    sqlite3_stmt *s{};
    Statement(Database &db, const char *sql) {
        if (sqlite3_prepare_v2(db.handle, sql, -1, &s, nullptr) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(db.handle));
    }
    ~Statement() { sqlite3_finalize(s); }
    bool row() {
        auto rc = sqlite3_step(s);
        if (rc == SQLITE_ROW)
            return true;
        if (rc != SQLITE_DONE || sqlite3_reset(s) != SQLITE_OK)
            throw std::runtime_error(sqlite3_errmsg(sqlite3_db_handle(s)));
        return false;
    }
    void bind(int n, sqlite3_int64 i) {
        if (sqlite3_bind_int64(s, n, i) != SQLITE_OK)
            throw std::runtime_error("Bind failed");
    }
};
using Clock = std::chrono::steady_clock;
double elapsed(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

int main(int argc, char **argv) try {
    if (argc != 4 || std::filesystem::exists(argv[2]) ||
        (std::string(argv[3]) != "blob" && std::string(argv[3]) != "rows"))
        throw std::runtime_error("Expected source, new target and blob or rows");
    bool compact = std::string(argv[3]) == "blob";
    Database input(argv[1], SQLITE_OPEN_READONLY);
    input.exec("PRAGMA trusted_schema=OFF");
    Statement read(input, "SELECT key,portals FROM mesh_v1 ORDER BY key");
    auto now = Clock::now();
    std::int64_t id{}, triangles{};
    {
        Database db(argv[2], SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        db.exec("PRAGMA page_size=4096; BEGIN; CREATE TABLE source(id INTEGER PRIMARY KEY,key TEXT,bytes BLOB);");
        if (!compact)
            db.exec("CREATE TABLE edge(source INTEGER,a INTEGER,b INTEGER);");
        Statement source(db, "INSERT INTO source VALUES(?,?,?)");
        Statement edge(db, compact ? "SELECT 1" : "INSERT INTO edge VALUES(?,?,?)");
        while (read.row()) {
            source.bind(1, ++id);
            if (sqlite3_bind_value(source.s, 2, sqlite3_column_value(read.s, 0)) != SQLITE_OK ||
                (compact && sqlite3_bind_value(source.s, 3, sqlite3_column_value(read.s, 1)) != SQLITE_OK))
                throw std::runtime_error("Source bind failed");
            source.row();
            auto n = sqlite3_column_bytes(read.s, 1);
            if (n <= 0 || n % 24)
                throw std::runtime_error("Invalid triangle batch");
            triangles += n / 24;
            if (compact)
                continue;
            auto p = static_cast<const unsigned char *>(sqlite3_column_blob(read.s, 1));
            // Pack each longitude/latitude pair as one 64-bit node ID.
            // Emit the three undirected edges of each triangle.
            for (int i = 0; i < n; i += 24) {
                sqlite3_uint64 node[3]{};
                for (int j = 0; j < 24; ++j)
                    node[j/8] |= sqlite3_uint64(p[i+j]) << (8*(j%8));
                for (int j = 0; j < 3; ++j) {
                    edge.bind(1, id);
                    edge.bind(2, node[j]);
                    edge.bind(3, node[(j+1)%3]);
                    edge.row();
                }
            }
        }
        if (!compact)
            db.exec("CREATE INDEX lookup ON edge(source)");
        db.exec("COMMIT");
    }
    std::cout << argv[3] << " triangles=" << triangles << " write_s=" << elapsed(now)
              << " bytes=" << std::filesystem::file_size(argv[2]);
    Database db(argv[2], SQLITE_OPEN_READONLY);
    db.exec("PRAGMA mmap_size=0; PRAGMA cache_size=-16384");
    Statement lookup(db, compact ? "SELECT bytes FROM source WHERE id=?" : "SELECT a,b FROM edge WHERE source=?");
    for (int pass = 0; pass < 2; ++pass) {
        db.misses();
        now = Clock::now();
        std::int64_t count{};
        for (int i = 1; i <= id; ++i) {
            lookup.bind(1, i);
            while (lookup.row()) {
                if (compact) {
                    if (!sqlite3_column_blob(lookup.s, 0))
                        throw std::runtime_error("Empty graph");
                    count += sqlite3_column_bytes(lookup.s, 0) / 8;
                } else {
                    sqlite3_column_int64(lookup.s, 0);
                    sqlite3_column_int64(lookup.s, 1);
                    ++count;
                }
            }
        }
        if (count != triangles * 3)
            throw std::runtime_error("Edge count mismatch");
        std::cout << " lookup_s=" << elapsed(now) << " misses=" << db.misses();
    }
    std::cout << '\n';
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
