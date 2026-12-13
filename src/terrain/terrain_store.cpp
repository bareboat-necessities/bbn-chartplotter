/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/terrain_store.hpp"

#include "util/zstd_codec.hpp"

#include <sqlite3.h>
#include <zstd.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>

namespace chart {
namespace {

constexpr int applicationId = 0x42424e54; // BBNT
constexpr int schemaVersion = 2;
constexpr int maximumMetadataBytes = 1024;
constexpr std::size_t sampleCount = HeightTile::side * HeightTile::side;
constexpr std::uint8_t baseTile = 0;
constexpr std::uint8_t regionalTile = 1;
constexpr std::uint8_t regionalCopernicus30Tile = 2;
constexpr std::uint8_t regionalCopernicus90Tile = 3;
constexpr std::size_t basePayloadSize = 1 + sampleCount * 3;
constexpr std::size_t regionalPayloadSize = basePayloadSize + sampleCount * 2;
using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
using Compressor = std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)>;

[[noreturn]] void databaseError(sqlite3* db) {
    throw std::runtime_error(std::string("Normalized terrain database: ") + sqlite3_errmsg(db));
}

void check(sqlite3* db, int result) {
    if (result != SQLITE_OK) databaseError(db);
}

void execute(sqlite3* db, const char* sql) {
    check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
}

Statement prepare(sqlite3* db, const char* sql) {
    sqlite3_stmt* result{};
    const auto status = sqlite3_prepare_v2(db, sql, -1, &result, nullptr);
    Statement statement(result, sqlite3_finalize);
    check(db, status);
    return statement;
}

sqlite3_int64 integerQuery(sqlite3* db, const char* sql) {
    const auto query = prepare(db, sql);
    if (sqlite3_step(query.get()) != SQLITE_ROW) databaseError(db);
    return sqlite3_column_int64(query.get(), 0);
}

Database openDatabase(const char* filename, int flags) {
    sqlite3* connection{};
    const auto result = sqlite3_open_v2(filename, &connection, flags | SQLITE_OPEN_NOMUTEX, nullptr);
    Database db(connection, sqlite3_close);
    if (!db) throw std::runtime_error("Cannot allocate normalized terrain database connection");
    check(db.get(), result);
    check(db.get(), sqlite3_busy_timeout(db.get(), 250));
    sqlite3_limit(db.get(), SQLITE_LIMIT_LENGTH, 64 * 1024);
    execute(db.get(), "PRAGMA trusted_schema = OFF");
    return db;
}

Database openStore(const std::filesystem::path& path) {
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path());
    return openDatabase(path.c_str(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
}

void validateSchema(sqlite3* db) {
    if (integerQuery(db, "PRAGMA application_id") != applicationId ||
        integerQuery(db, "PRAGMA user_version") != schemaVersion) {
        throw std::runtime_error("Unsupported normalized terrain database");
    }
}

void initializeSchema(sqlite3* db) {
    if (integerQuery(db, "PRAGMA user_version") != 0) {
        validateSchema(db);
        return;
    }
    // Recheck under the write lock. Another process may initialize the store
    // while this process is opening it.
    execute(db, "BEGIN IMMEDIATE");
    if (integerQuery(db, "PRAGMA user_version") == 0 &&
        integerQuery(db, "PRAGMA application_id") == 0 &&
        integerQuery(db, "SELECT count(*) FROM sqlite_schema") == 0) {
        execute(db,
            "CREATE TABLE terrain_tiles ("
            " generation TEXT NOT NULL, zoom INTEGER NOT NULL, x INTEGER NOT NULL, y INTEGER NOT NULL,"
            " error REAL NOT NULL, source TEXT NOT NULL, version TEXT NOT NULL, datum TEXT NOT NULL,"
            " resolution REAL NOT NULL, uncertainty REAL NOT NULL, datum_status INTEGER NOT NULL,"
            " samples BLOB NOT NULL, UNIQUE(generation, zoom, x, y)"
            ") STRICT");
        execute(db, ("PRAGMA application_id = " + std::to_string(applicationId)).c_str());
        execute(db, ("PRAGMA user_version = " + std::to_string(schemaVersion)).c_str());
    }
    validateSchema(db);
    execute(db, "COMMIT");
}

std::optional<std::uint64_t> storedBytes(const std::filesystem::path& path) {
    std::error_code error;
    const auto bytes = std::filesystem::file_size(path, error);
    if (error == std::errc::no_such_file_or_directory) return std::nullopt;
    if (error) throw std::filesystem::filesystem_error("Cannot inspect normalized terrain file", path, error);
    return bytes;
}

std::string immutableSqliteUri(const std::filesystem::path& path) {
    constexpr char hexadecimal[] = "0123456789ABCDEF";
    std::string uri = "file:";
    const auto absolute = std::filesystem::absolute(path);
    for (const unsigned char ch : absolute.native()) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
            ch == '/' || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            uri.push_back(static_cast<char>(ch));
        } else {
            uri.push_back('%');
            uri.push_back(hexadecimal[ch >> 4]);
            uri.push_back(hexadecimal[ch & 15]);
        }
    }
    return uri + "?immutable=1";
}

bool configureCapacity(sqlite3* db, std::uint64_t maximumBytes) {
    const auto pageSize = static_cast<std::uint64_t>(integerQuery(db, "PRAGMA page_size"));
    const auto requestedPages = std::min<std::uint64_t>(maximumBytes / pageSize, 4294967294ULL);
    if (requestedPages == 0) return false;
    const auto pragma = "PRAGMA max_page_count = " + std::to_string(requestedPages);
    // A connection cannot shrink an already larger database by setting a lower cap.
    return static_cast<std::uint64_t>(integerQuery(db, pragma.c_str())) <= requestedPages;
}

class StatementUse {
public:
    explicit StatementUse(sqlite3_stmt* statement) : statement_(statement) {}
    ~StatementUse() {
        sqlite3_reset(statement_);
        sqlite3_clear_bindings(statement_);
    }
    StatementUse(const StatementUse&) = delete;
    StatementUse& operator=(const StatementUse&) = delete;

    void bind(int position, std::string_view text) const {
        check(sqlite3_db_handle(statement_), sqlite3_bind_text64(statement_, position,
            text.empty() ? "" : text.data(), text.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    }

    void bind(int position, int value) const {
        check(sqlite3_db_handle(statement_), sqlite3_bind_int(statement_, position, value));
    }

    void bind(int position, float value) const {
        check(sqlite3_db_handle(statement_), sqlite3_bind_double(statement_, position, value));
    }

    void bind(int position, std::span<const std::uint8_t> bytes) const {
        check(sqlite3_db_handle(statement_), sqlite3_bind_blob64(statement_, position, bytes.data(), bytes.size(),
            SQLITE_TRANSIENT));
    }

    int step() const { return sqlite3_step(statement_); }

private:
    sqlite3_stmt* statement_;
};

bool validKey(TerrainTileId id, std::string_view generation) {
    return validTerrainTileId(id) && !generation.empty() && generation.size() <= maximumMetadataBytes;
}

void bindKey(const StatementUse& statement, TerrainTileId id, std::string_view generation) {
    if (!validKey(id, generation)) {
        throw std::invalid_argument("Invalid normalized terrain tile key");
    }
    statement.bind(1, generation);
    statement.bind(2, id.zoom);
    statement.bind(3, id.x);
    statement.bind(4, id.y);
}

bool validMetadata(const HeightTile& tile) {
    const auto& source = tile.provenance;
    const auto validOptionalMeasure = [](float value) {
        return value == -1.0F || (std::isfinite(value) && value >= 0.0F);
    };
    const bool physical = source.datumStatus == TerrainDatumStatus::native ||
        source.datumStatus == TerrainDatumStatus::transformed;
    return std::isfinite(tile.maximumError) && tile.maximumError >= 0.0F &&
        !source.source.empty() && source.source.size() <= maximumMetadataBytes &&
        source.version.size() <= maximumMetadataBytes && source.datum.size() <= maximumMetadataBytes &&
        validOptionalMeasure(source.resolutionMetres) && validOptionalMeasure(source.uncertaintyMetres) &&
        source.datumStatus <= TerrainDatumStatus::unavailable && (!physical || !source.datum.empty());
}

bool readNumber(sqlite3_stmt* statement, int column, float& destination) {
    const auto type = sqlite3_column_type(statement, column);
    const double value = sqlite3_column_double(statement, column);
    if ((type != SQLITE_FLOAT && type != SQLITE_INTEGER) ||
        !std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max()) return false;
    destination = static_cast<float>(value);
    return true;
}

bool readText(sqlite3_stmt* statement, int column, std::string& destination) {
    if (sqlite3_column_type(statement, column) != SQLITE_TEXT) return false;
    const auto* value = sqlite3_column_text(statement, column);
    const int count = sqlite3_column_bytes(statement, column);
    if (!value || count > maximumMetadataBytes) return false;
    destination.assign(reinterpret_cast<const char*>(value), count);
    return true;
}

bool readInt(sqlite3_stmt* statement, int column, int& destination) {
    if (sqlite3_column_type(statement, column) != SQLITE_INTEGER) return false;
    const auto value = sqlite3_column_int64(statement, column);
    if (value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max()) return false;
    destination = static_cast<int>(value);
    return true;
}

bool unpackKey(sqlite3_stmt* statement, TerrainTileId& id) {
    std::string generation;
    return readInt(statement, 8, id.zoom) && readInt(statement, 9, id.x) && readInt(statement, 10, id.y) &&
        readText(statement, 11, generation) && validKey(id, generation);
}

bool unpackMetadata(sqlite3_stmt* statement, HeightTile& tile) {
    auto& source = tile.provenance;
    const auto status = sqlite3_column_int64(statement, 6);
    if (sqlite3_column_type(statement, 6) != SQLITE_INTEGER ||
        status < 0 || status > static_cast<int>(TerrainDatumStatus::unavailable)) return false;
    source.datumStatus = static_cast<TerrainDatumStatus>(status);
    return readNumber(statement, 0, tile.maximumError) && readText(statement, 1, source.source) &&
        readText(statement, 2, source.version) && readText(statement, 3, source.datum) &&
        readNumber(statement, 4, source.resolutionMetres) && readNumber(statement, 5, source.uncertaintyMetres) &&
        validMetadata(tile);
}

void packSamples(const HeightTile& tile, std::span<std::uint8_t> bytes) {
    bytes.front() = tile.regionalElevations.empty() ? baseTile : regionalTile;
    if (tile.landRefinement == TerrainLandRefinement::copernicus30) bytes.front() = regionalCopernicus30Tile;
    if (tile.landRefinement == TerrainLandRefinement::copernicus90) bytes.front() = regionalCopernicus90Tile;
    for (std::size_t i = 0; i < sampleCount; ++i) {
        const auto classification = tile.classification[i];
        if (classification > TerrainSurface::drying) {
            throw std::invalid_argument("Invalid normalized terrain surface classification");
        }
        const auto height = std::bit_cast<std::uint16_t>(tile.elevations[i]);
        const auto begin = 1 + 3 * i;
        bytes[begin] = static_cast<std::uint8_t>(height);
        bytes[begin + 1] = static_cast<std::uint8_t>(height >> 8);
        bytes[begin + 2] = static_cast<std::uint8_t>(classification);
    }
    for (std::size_t i = 0; i < tile.regionalElevations.size(); ++i) {
        const auto height = std::bit_cast<std::uint16_t>(tile.regionalElevations[i]);
        bytes[basePayloadSize + 2 * i] = static_cast<std::uint8_t>(height);
        bytes[basePayloadSize + 2 * i + 1] = static_cast<std::uint8_t>(height >> 8);
    }
}

bool unpackSamples(sqlite3_stmt* statement, HeightTile& tile) {
    if (sqlite3_column_type(statement, 7) != SQLITE_BLOB) return false;
    const auto count = sqlite3_column_bytes(statement, 7);
    const auto* data = static_cast<const std::uint8_t*>(sqlite3_column_blob(statement, 7));
    // The Zstandard frame header descriptor follows the four-byte magic
    // number. Bit 2 is the content checksum flag (RFC 8878 section 3.1.1.1.3).
    constexpr std::uint8_t contentChecksum = 1 << 2;
    if (!data || count <= 4 || static_cast<std::size_t>(count) > ZSTD_compressBound(regionalPayloadSize) ||
        (data[4] & contentChecksum) == 0) return false;
    const auto encoded = std::span(data, static_cast<std::size_t>(count));
    const auto payloadSize = ZSTD_getFrameContentSize(encoded.data(), encoded.size());
    if (payloadSize != basePayloadSize && payloadSize != regionalPayloadSize) return false;
    std::vector<std::uint8_t> bytes;
    try {
        bytes = zstdDecompress(encoded, static_cast<std::size_t>(payloadSize));
    } catch (const std::runtime_error&) {
        return false;
    }
    const auto kind = bytes.front();
    if (kind > regionalCopernicus90Tile ||
        bytes.size() != (kind == baseTile ? basePayloadSize : regionalPayloadSize)) return false;
    for (std::size_t i = 0; i < sampleCount; ++i) {
        const auto begin = 1 + 3 * i;
        const auto height = static_cast<std::uint16_t>(bytes[begin] | (bytes[begin + 1] << 8));
        tile.elevations[i] = std::bit_cast<std::int16_t>(height);
        const auto classification = static_cast<TerrainSurface>(bytes[begin + 2]);
        if (classification > TerrainSurface::drying) return false;
        tile.classification[i] = classification;
    }
    if (kind != baseTile) {
        tile.regionalElevations.resize(sampleCount);
        for (std::size_t i = 0; i < sampleCount; ++i) {
            const auto begin = basePayloadSize + 2 * i;
            const auto height = static_cast<std::uint16_t>(bytes[begin] | (bytes[begin + 1] << 8));
            tile.regionalElevations[i] = std::bit_cast<std::int16_t>(height);
        }
    }
    if (kind == regionalCopernicus30Tile) tile.landRefinement = TerrainLandRefinement::copernicus30;
    if (kind == regionalCopernicus90Tile) tile.landRefinement = TerrainLandRefinement::copernicus90;
    return true;
}

bool unpackTile(sqlite3_stmt* statement, HeightTile& tile) {
    return unpackMetadata(statement, tile) && unpackSamples(statement, tile);
}

} // namespace

struct TerrainStore::Impl {
    explicit Impl(const std::filesystem::path& path, std::uint64_t maximumBytes)
        : db(openStore(path)), compressor(ZSTD_createCCtx(), ZSTD_freeCCtx) {
        initializeSchema(db.get());
        execute(db.get(), "PRAGMA journal_mode = WAL");
        execute(db.get(), "PRAGMA synchronous = NORMAL");
        execute(db.get(), "PRAGMA wal_autocheckpoint = 128");
        execute(db.get(), "PRAGMA journal_size_limit = 1048576");
        writable = configureCapacity(db.get(), maximumBytes);
        if (!compressor || ZSTD_isError(ZSTD_CCtx_setParameter(compressor.get(), ZSTD_c_checksumFlag, 1))) {
            throw std::runtime_error("Cannot allocate normalized terrain compressor");
        }
        select = prepare(db.get(),
            "SELECT error, source, version, datum, resolution, uncertainty, datum_status, samples "
            "FROM terrain_tiles WHERE generation = ?1 AND zoom = ?2 AND x = ?3 AND y = ?4");
        publish = prepare(db.get(),
            "INSERT INTO terrain_tiles (generation, zoom, x, y, error, source, version, datum, resolution,"
            " uncertainty, datum_status, samples) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12)"
            " ON CONFLICT(generation, zoom, x, y) DO UPDATE SET error = excluded.error, source = excluded.source,"
            " version = excluded.version, datum = excluded.datum, resolution = excluded.resolution,"
            " uncertainty = excluded.uncertainty, datum_status = excluded.datum_status, samples = excluded.samples");
    }

    Database db;
    Compressor compressor;
    Statement select{nullptr, sqlite3_finalize};
    Statement publish{nullptr, sqlite3_finalize};
    bool writable{};
};

TerrainStore::TerrainStore(const std::filesystem::path& path, std::uint64_t maximumBytes)
    : impl_(std::make_unique<Impl>(path, maximumBytes)) {}

TerrainStore::~TerrainStore() = default;

std::optional<HeightTile> TerrainStore::read(TerrainTileId id, std::string_view generation) {
    auto* const query = impl_->select.get();
    const StatementUse use(query);
    bindKey(use, id, generation);
    const auto result = use.step();
    if (result == SQLITE_DONE) return std::nullopt;
    if (result != SQLITE_ROW) databaseError(impl_->db.get());

    HeightTile resultTile;
    resultTile.id = id;
    if (!unpackTile(query, resultTile)) return std::nullopt;
    return resultTile;
}

bool TerrainStore::write(std::string_view generation, const HeightTile& tile) {
    if (!validMetadata(tile)) throw std::invalid_argument("Invalid normalized terrain tile metadata");
    if (!tile.regionalElevations.empty() && tile.regionalElevations.size() != sampleCount) {
        throw std::invalid_argument("Invalid normalized regional sample count");
    }
    if (tile.landRefinement > TerrainLandRefinement::copernicus90 ||
        (tile.landRefinement != TerrainLandRefinement::none && tile.regionalElevations.empty())) {
        throw std::invalid_argument("Invalid normalized terrain land refinement");
    }
    std::array<std::uint8_t, regionalPayloadSize> bytes;
    auto payload = std::span(bytes).first(tile.regionalElevations.empty() ? basePayloadSize : regionalPayloadSize);
    packSamples(tile, payload);
    std::vector<std::uint8_t> encoded(ZSTD_compressBound(payload.size()));
    const auto size = ZSTD_compress2(impl_->compressor.get(), encoded.data(), encoded.size(),
        payload.data(), payload.size());
    if (ZSTD_isError(size)) throw std::runtime_error("Cannot compress normalized terrain tile");
    encoded.resize(size);

    const auto publish = [&] {
        const StatementUse use(impl_->publish.get());
        bindKey(use, tile.id, generation);
        if (!impl_->writable) return SQLITE_FULL;
        const auto& source = tile.provenance;
        use.bind(5, tile.maximumError);
        use.bind(6, source.source);
        use.bind(7, source.version);
        use.bind(8, source.datum);
        use.bind(9, source.resolutionMetres);
        use.bind(10, source.uncertaintyMetres);
        use.bind(11, static_cast<int>(source.datumStatus));
        use.bind(12, encoded);
        const auto result = use.step();
        if (result != SQLITE_DONE && result != SQLITE_FULL) databaseError(impl_->db.get());
        return result;
    };
    if (publish() == SQLITE_DONE) return true;
    if (!impl_->writable) return false;

    // Drop a bounded batch of the oldest persisted tiles. Reads leave no access
    // stamps, and samples already held by the streaming engine remain resident.
    execute(impl_->db.get(),
        "DELETE FROM terrain_tiles WHERE rowid IN (SELECT rowid FROM terrain_tiles ORDER BY rowid LIMIT 32)");
    return sqlite3_changes(impl_->db.get()) > 0 && publish() == SQLITE_DONE;
}

TerrainStoreStatus normalizedTerrainStatus(const std::filesystem::path& cacheDirectory, bool verify) {
    if (cacheDirectory.empty()) return {};
    const auto path = cacheDirectory / terrainStoreCacheDirectory / normalizedTerrainDatabaseName;
    const auto databaseBytes = storedBytes(path);
    if (!databaseBytes) return {};
    const auto walBytes = storedBytes(path.string() + "-wal").value_or(0);
    const bool liveWal = walBytes != 0;
    if (liveWal && !storedBytes(path.string() + "-shm").value_or(0)) {
        throw std::runtime_error("Normalized terrain WAL requires SQLite recovery before inspection");
    }

    // Opening a checkpointed WAL database normally creates SQLite sidecars,
    // even with SQLITE_OPEN_READONLY. Immutable mode reads the existing main
    // file directly. Active WAL databases need the normal reader's snapshot.
    const auto filename = liveWal ? path.string() : immutableSqliteUri(path);
    const auto db = openDatabase(filename.c_str(), SQLITE_OPEN_READONLY | (liveWal ? 0 : SQLITE_OPEN_URI));
    execute(db.get(), "PRAGMA query_only = ON; BEGIN");
    validateSchema(db.get());
    TerrainStoreStatus status{.bytes = *databaseBytes + walBytes};
    if (verify) {
        const auto query = prepare(db.get(),
            "SELECT error, source, version, datum, resolution, uncertainty, datum_status, samples, "
            "zoom, x, y, generation FROM terrain_tiles");
        int step;
        while ((step = sqlite3_step(query.get())) == SQLITE_ROW) {
            HeightTile tile;
            ++status.rows;
            if (!unpackKey(query.get(), tile.id) || !unpackTile(query.get(), tile)) ++status.invalid;
        }
        if (step != SQLITE_DONE) databaseError(db.get());
    } else {
        status.rows = static_cast<std::uint64_t>(integerQuery(db.get(), "SELECT count(*) FROM terrain_tiles"));
    }
    execute(db.get(), "COMMIT");
    return status;
}

TerrainPruneResult pruneNormalizedTerrain(const std::filesystem::path& cacheDirectory, std::uint64_t maximumBytes) {
    if (cacheDirectory.empty()) return {};
    const auto path = cacheDirectory / terrainStoreCacheDirectory / normalizedTerrainDatabaseName;
    const auto bytes = storedBytes(path);
    if (!bytes) return {};
    const auto wal = path.string() + "-wal";
    const auto before = *bytes + storedBytes(wal).value_or(0);
    if (before <= maximumBytes) return {};

    const auto connection = openDatabase(path.c_str(), SQLITE_OPEN_READWRITE);
    auto* const db = connection.get();
    validateSchema(db);
    check(db, sqlite3_wal_checkpoint_v2(db, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr));
    const auto pageSize = static_cast<std::uint64_t>(integerQuery(db, "PRAGMA page_size"));
    const auto usedPages = [db] {
        return static_cast<std::uint64_t>(integerQuery(db, "PRAGMA page_count") -
                                          integerQuery(db, "PRAGMA freelist_count"));
    };
    const auto targetPages = std::max<std::uint64_t>(3, maximumBytes / pageSize);
    TerrainPruneResult result;
    execute(db, "BEGIN IMMEDIATE");
    while (usedPages() > targetPages) {
        execute(db, "DELETE FROM terrain_tiles WHERE rowid IN ("
                    "SELECT rowid FROM terrain_tiles WHERE zoom > 0 ORDER BY zoom DESC, rowid LIMIT 32)");
        auto removed = sqlite3_changes(db);
        if (!removed) {
            // Keep the most recently written root even for very small quotas.
            execute(db, "DELETE FROM terrain_tiles WHERE rowid IN ("
                        "SELECT rowid FROM terrain_tiles WHERE zoom = 0 AND rowid < "
                        "(SELECT max(rowid) FROM terrain_tiles WHERE zoom = 0) ORDER BY rowid LIMIT 32)");
            removed = sqlite3_changes(db);
        }
        if (!removed) break;
        result.rows += static_cast<std::uint64_t>(removed);
    }
    execute(db, "COMMIT");
    execute(db, "VACUUM");
    check(db, sqlite3_wal_checkpoint_v2(db, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr));
    const auto after = storedBytes(path).value_or(0) + storedBytes(wal).value_or(0);
    if (before > after) result.bytes = before - after;
    return result;
}

} // namespace chart
