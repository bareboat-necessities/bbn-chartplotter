/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "portrayal/area_geometry_cache.hpp"

#include "enc/portrayal_sqlite.hpp"
#include "scheduler/resource_manager.hpp"
#include "util/xxhash64.hpp"
#include "util/zstd_codec.hpp"

#include <openssl/evp.h>
#include <zstd.h>

#include <bit>
#include <cmath>
#include <cstring>
#include <optional>
#include <string_view>

namespace chart {
namespace {

using portrayal_sqlite::execute;
using portrayal_sqlite::Statement;

using Positions = std::array<AreaGeometryCache::Position, AreaGeometryCache::chunkVertices>;
constexpr std::size_t maxFrameBytes = ZSTD_COMPRESSBOUND(sizeof(Positions));
constexpr std::size_t pageBytes = 4 * 1024;
using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

struct Column {
    std::string_view name;
    std::string_view type;
    int key{};
};

constexpr std::array areaColumns{Column{"digest", "BLOB", 1}, Column{"lon", "REAL", 2},
    Column{"lat", "REAL", 3}, Column{"component", "INTEGER", 4}, Column{"count", "INTEGER"}};
constexpr std::array chunkColumns{Column{"digest", "BLOB", 1}, Column{"lon", "REAL", 2},
    Column{"lat", "REAL", 3}, Column{"component", "INTEGER", 4}, Column{"sequence", "INTEGER", 5},
    Column{"size", "INTEGER"}, Column{"checksum", "INTEGER"}, Column{"positions", "BLOB"}};

bool matchesSchema(sqlite3* db, const char* pragma, std::span<const Column> expected) {
    Statement columns(db, pragma);
    for (const auto& column : expected) {
        if (!columns.next() || columns.text(1) != column.name || columns.text(2) != column.type ||
            columns.integer(5) != column.key) return false;
    }
    return !columns.next();
}

std::int64_t checksum(const AreaGeometryCache::Digest& digest, EncOrigin origin, std::size_t component,
                      std::int64_t chunk, std::int64_t size, std::span<const std::uint8_t> bytes) {
    Xxh64 hash;
    hash.add(digest.data(), digest.size());
    for (const auto coordinate : {origin.longitude, origin.latitude}) {
        const auto normalized = coordinate == 0 ? 0.0 : coordinate;
        hash.add(&normalized, sizeof(normalized));
    }
    const std::array identifiers{static_cast<std::int64_t>(component), chunk, size};
    hash.add(identifiers.data(), sizeof(identifiers));
    hash.add(bytes.data(), bytes.size());
    return std::bit_cast<std::int64_t>(hash.value());
}

[[noreturn]] void error(sqlite3* db, const char* message) {
    const auto code = sqlite3_errcode(db);
    // Triangles are stored only after a lookup missed, so a duplicate key
    // means that a power loss kept part of an unsynchronized commit.
    throw AreaGeometryCache::Error(std::string("ENC area geometry: ") + message,
                                   code == SQLITE_NOTADB || code == SQLITE_CORRUPT || code == SQLITE_SCHEMA ||
                                   code == SQLITE_CONSTRAINT);
}

[[noreturn]] void corrupt() {
    throw AreaGeometryCache::Error("ENC area geometry: invalid triangle frame", true);
}

Database open(const std::filesystem::path& file) {
    sqlite3* raw{};
    const auto status = sqlite3_open_v2(chart::platform::narrow(file).c_str(), &raw,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_PRIVATECACHE | SQLITE_OPEN_NOFOLLOW, nullptr);
    Database db(raw, sqlite3_close);
    if (!db) throw std::bad_alloc();
    if (status != SQLITE_OK) error(db.get(), sqlite3_errmsg(raw));
    // Keep malformed database values from turning into large SQLite allocations.
    sqlite3_limit(raw, SQLITE_LIMIT_LENGTH, static_cast<int>(maxFrameBytes + 1024));
    return db;
}

} // namespace

struct AreaGeometryCache::State {
    explicit State(const std::filesystem::path& file, std::stop_token stop, const ResourceManager* resources)
        : stop(stop), db(open(file)) {
        if (resources) {
            auto charge = resources->tryReserve(ResourceKind::disk, 4 * pageBytes);
            if (!charge) throw Error("ENC area geometry: staging disk budget exceeded", false);
            disk = std::move(*charge);
        }
        sqlite3_progress_handler(db.get(), 1000, [](void* token) {
            return static_cast<int>(static_cast<std::stop_token*>(token)->stop_requested());
        }, &this->stop);
        run([&] {
            // The sidecar only saves triangulation work. Checksums, duplicate
            // keys and SQLite corruption errors make the caller delete and
            // rebuild it, so its commits skip the four syncs of a rollback journal.
            execute(db.get(),
                "PRAGMA page_size=4096; PRAGMA cache_size=-256; PRAGMA mmap_size=0; PRAGMA trusted_schema=OFF; "
                "PRAGMA synchronous=OFF; "
                // Publish a new schema and its triangle frames together. Otherwise
                // every cold cell requires two extra durable schema transactions.
                "BEGIN;"
                "CREATE TABLE IF NOT EXISTS areas("
                "digest BLOB,lon REAL,lat REAL,component INTEGER,count INTEGER,"
                "PRIMARY KEY(digest,lon,lat,component)) WITHOUT ROWID; "
                "CREATE TABLE IF NOT EXISTS chunks("
                "digest BLOB,lon REAL,lat REAL,component INTEGER,sequence INTEGER,size INTEGER,checksum INTEGER,positions BLOB,"
                "PRIMARY KEY(digest,lon,lat,component,sequence)) WITHOUT ROWID;");
        });
        if (!run([&] {
                return matchesSchema(db.get(), "PRAGMA table_info(areas)", areaColumns) &&
                       matchesSchema(db.get(), "PRAGMA table_info(chunks)", chunkColumns);
            })) {
            throw Error("ENC area geometry: incompatible sidecar schema", true);
        }
        run([&] {
            area.emplace(db.get(), "SELECT count FROM areas WHERE digest=? AND lon=? AND lat=? AND component=?");
            chunks.emplace(db.get(), "SELECT sequence,size,checksum,positions FROM chunks "
                                     "WHERE digest=? AND lon=? AND lat=? AND component=? ORDER BY sequence");
            insertChunk.emplace(db.get(), "INSERT INTO chunks VALUES(?,?,?,?,?,?,?,?)");
            insertArea.emplace(db.get(), "INSERT INTO areas VALUES(?,?,?,?,?)");
        });
    }

    auto run(const auto& operation) -> decltype(operation()) {
        try {
            return operation();
        } catch (const std::runtime_error& failure) {
            error(db.get(), failure.what());
        }
    }

    std::stop_token stop;
    ResourceReservation disk;
    Database db;
    std::optional<Statement> area, chunks, insertChunk, insertArea;
    Positions positions;
    std::size_t hits{}, writes{};
};

AreaGeometryCache::AreaGeometryCache(const std::filesystem::path& file, std::stop_token stop,
                                     const ResourceManager* resources)
    : file_(file), stop_(stop), resources_(resources) {
    // Validate existing caches immediately. For a new cell, create a database
    // only when the first reusable triangle actually arrives.
    if (std::filesystem::exists(file_)) openIfNeeded();
}

void AreaGeometryCache::openIfNeeded() {
    if (!state_) state_ = std::make_unique<State>(file_, stop_, resources_);
}

AreaGeometryCache::~AreaGeometryCache() = default;

AreaGeometryCache::Digest AreaGeometryCache::digest(std::span<const std::uint8_t> geometry) {
    Digest result;
    unsigned size{};
    if (EVP_Digest(geometry.data(), geometry.size(), result.data(), &size, EVP_sha256(), nullptr) != 1 ||
        size != result.size()) {
        throw Error("Cannot identify ENC area geometry", false);
    }
    return result;
}

bool AreaGeometryCache::replay(const Digest& digest, EncOrigin origin, std::size_t component, const Sink& sink) {
    if (!state_) return false;
    auto& state = *state_;
    bool present = false;
    sqlite3_int64 expected{};
    state_->run([&] {
        state.area->bind(std::span<const std::uint8_t>(digest), origin.longitude, origin.latitude, component);
        present = state.area->next();
        if (present) expected = state.area->integer(0);
        state.area->reset();
    });
    if (!present) return false;
    if (expected < 1) corrupt();
    state_->run([&] {
        state.chunks->bind(std::span<const std::uint8_t>(digest), origin.longitude, origin.latitude, component);
    });
    sqlite3_int64 sequence{};
    for (;;) {
        if (state.stop.stop_requested()) throw std::runtime_error("ENC portrayal canceled");
        bool more{};
        state_->run([&] { more = state.chunks->next(); });
        if (!more) break;
        const auto size = state.chunks->integer(1);
        const auto frame = state.chunks->blob(3);
        constexpr auto triangleBytes = static_cast<std::int64_t>(3 * sizeof(Position));
        if (state.chunks->integer(0) != sequence || sequence >= expected || frame.empty() || frame.size() > maxFrameBytes ||
            size <= 0 || size > static_cast<std::int64_t>(sizeof(Positions)) || size % triangleBytes != 0 ||
            state.chunks->integer(2) != checksum(digest, origin, component, sequence, size, frame)) corrupt();
        const auto bytes = static_cast<std::size_t>(size);
        const auto points = std::span(state.positions).first(bytes / sizeof(Position));
        try {
            const auto decoded = zstdDecompress(frame, bytes);
            std::memcpy(points.data(), decoded.data(), bytes);
        } catch (const std::runtime_error&) {
            corrupt();
        }
        for (const auto& [x, y] : points) {
            if (!std::isfinite(x) || !std::isfinite(y) || std::abs(x) > worldWidth || std::abs(y) > worldWidth) corrupt();
        }
        sink(points);
        ++sequence;
    }
    state.chunks->reset();
    if (sequence != expected) corrupt();
    ++state.hits;
    return true;
}

void AreaGeometryCache::append(const Digest& digest, EncOrigin origin, std::size_t component, std::size_t chunk,
                               std::span<const ChartVertex> vertices) {
    if (vertices.empty() || vertices.size() > chunkVertices || vertices.size() % 3) {
        throw std::logic_error("Invalid ENC area triangle batch");
    }
    openIfNeeded();
    auto& positions = state_->positions;
    for (std::size_t i = 0; i < vertices.size(); ++i) positions[i] = {vertices[i].x, vertices[i].y};
    const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(positions.data()),
                                 vertices.size() * sizeof(Position));
    const auto frame = [&] {
        try {
            return zstdCompress(bytes, 1);
        } catch (const std::runtime_error& failure) {
            throw Error(std::string("ENC area geometry: ") + failure.what(), false);
        }
    }();
    // Account for new pages and the rollback journal while the transaction is live.
    const auto pages = 2 + (frame.size() + pageBytes - 1) / pageBytes;
    if (!state_->disk.tryGrow(2 * pages * pageBytes)) {
        throw Error("ENC area geometry: staging disk budget exceeded", false);
    }
    const auto hash = checksum(digest, origin, component, static_cast<std::int64_t>(chunk),
                               static_cast<std::int64_t>(bytes.size()), frame);
    state_->run([&] {
        state_->insertChunk->run(std::span<const std::uint8_t>(digest), origin.longitude, origin.latitude,
                                 component, chunk, bytes.size(), hash, std::span<const std::uint8_t>(frame));
    });
}

void AreaGeometryCache::complete(const Digest& digest, EncOrigin origin, std::size_t component, std::size_t chunks) {
    openIfNeeded();
    state_->run([&] {
        state_->insertArea->run(std::span<const std::uint8_t>(digest), origin.longitude, origin.latitude, component, chunks);
    });
    ++state_->writes;
}

void AreaGeometryCache::commit() {
    if (state_) state_->run([&] { execute(state_->db.get(), "COMMIT;"); });
}

std::size_t AreaGeometryCache::hits() const { return state_ ? state_->hits : 0; }
std::size_t AreaGeometryCache::writes() const { return state_ ? state_->writes : 0; }

} // namespace chart
