/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "terrain/terrain_store.hpp"
#include "charts/pack_roots.hpp"
#include "terrain/pack_index.hpp"
#include "terrain/pack_grid.hpp"
#include <mutex>
#include <shared_mutex>

#include "terrain/terrain_trace.hpp"
#include "util/zstd_codec.hpp"
#include "serde/binary.hpp"

#include "sqlite/sqlite.hpp"
#include <zstd.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>

namespace chart {
namespace {

constexpr int applicationId = 0x42424e54; // BBNT
constexpr int schemaVersion = 3;
constexpr int maximumMetadataBytes = 1024;
constexpr std::uint64_t walLimit = 2ULL << 20;
constexpr std::size_t maximumBatch = 16;
constexpr std::size_t maximumTouches = 64;
constexpr int maximumCertificates = 8192;
// Older certificates measured only centered differences. Reject them
// without invalidating the normalized height tiles.
constexpr std::uint8_t gradientVersion = 2;
constexpr std::size_t certificateFixedPayloadSize =
    2 + 7 * sizeof(std::uint64_t) + 3 * sizeof(std::uint32_t) + sizeof(std::uint16_t);
constexpr std::size_t sampleCount = HeightTile::side * HeightTile::side;
constexpr std::size_t basePayloadSize = 3 + sampleCount * 3;
constexpr std::size_t gridEnd(TerrainLayout layout) {
    return layout == TerrainLayout::pack ? 3 + pack_grid::size : basePayloadSize;
}
constexpr TerrainLayout layoutFor(std::string_view generation) {
    return generation == terrainPackGeneration ? TerrainLayout::pack : TerrainLayout::cache;
}
constexpr std::size_t maximumPayloadSize = basePayloadSize + sampleCount +
    HeightTile::maximumContributors * (3 * (2 + maximumMetadataBytes) + 11);
using Database = sqlite::Connection;
using Statement = sqlite::Prepared;
using Compressor = std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)>;
using Clock = std::chrono::system_clock;

sqlite3_int64 nowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(Clock::now().time_since_epoch()).count();
}

class DatabaseError : public std::runtime_error {
public:
    explicit DatabaseError(sqlite3* db)
        : std::runtime_error(std::string("Normalized terrain database: ") + sqlite3_errmsg(db)),
          status(sqlite3_errcode(db)) {}

    int status;
};

[[noreturn]] void databaseError(sqlite3* db) {
    throw DatabaseError(db);
}

void check(sqlite3* db, int result) {
    if (result != SQLITE_OK) databaseError(db);
}

void execute(sqlite3* db, const char* sql) {
    check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
}

class Transaction {
public:
    explicit Transaction(sqlite3* db, bool allowBusy = false) : db_(db) {
        const auto result = sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
        if (allowBusy && (result == SQLITE_BUSY || result == SQLITE_LOCKED)) return;
        check(db_, result);
        started_ = true;
    }
    ~Transaction() {
        if (started_ && !sqlite3_get_autocommit(db_)) sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    void commit() const { execute(db_, "COMMIT"); }
    [[nodiscard]] explicit operator bool() const { return started_; }

private:
    sqlite3* db_;
    bool started_{};
};

Statement prepare(sqlite3* db, const char* sql) {
    try { return sqlite::prepare(db, sql); }
    catch (const sqlite::Error&) { databaseError(db); }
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
    sqlite3_limit(db.get(), SQLITE_LIMIT_LENGTH, 128 * 1024);
    execute(db.get(), "PRAGMA trusted_schema = OFF");
    return db;
}

Database openStore(const std::filesystem::path& path) {
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path());
    return openDatabase(chart::platform::narrow(path).c_str(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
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
    if (integerQuery(db, "PRAGMA application_id") == 0 &&
        integerQuery(db, "SELECT count(*) FROM sqlite_schema") == 0) {
        // SQLite requires this before the first write transaction.
        execute(db, "PRAGMA auto_vacuum = INCREMENTAL");
    }
    // Recheck under the write lock. Another process may initialize the store
    // while this process is opening it.
    const Transaction transaction(db);
    if (integerQuery(db, "PRAGMA user_version") == 0 &&
        integerQuery(db, "PRAGMA application_id") == 0 &&
        integerQuery(db, "SELECT count(*) FROM sqlite_schema") == 0) {
        execute(db,
            "CREATE TABLE terrain_tiles ("
            " id INTEGER PRIMARY KEY AUTOINCREMENT, revision INTEGER NOT NULL DEFAULT 0,"
            " generation TEXT NOT NULL, zoom INTEGER NOT NULL, x INTEGER NOT NULL, y INTEGER NOT NULL,"
            " error REAL NOT NULL, source TEXT NOT NULL, version TEXT NOT NULL, datum TEXT NOT NULL,"
            " resolution REAL NOT NULL, uncertainty REAL NOT NULL, datum_status INTEGER NOT NULL,"
            " effective_resolution REAL NOT NULL,"
            " samples BLOB NOT NULL, UNIQUE(generation, zoom, x, y)"
            ") STRICT;"
            "CREATE TABLE terrain_activity ("
            " id INTEGER PRIMARY KEY REFERENCES terrain_tiles(id) ON DELETE CASCADE,"
            " last_access INTEGER NOT NULL, accesses INTEGER NOT NULL DEFAULT 1, cost_ms INTEGER NOT NULL,"
            " prepared INTEGER NOT NULL, protected INTEGER NOT NULL"
            ") STRICT");
        execute(db, ("PRAGMA application_id = " + std::to_string(applicationId)).c_str());
        execute(db, ("PRAGMA user_version = " + std::to_string(schemaVersion)).c_str());
    }
    validateSchema(db);
    transaction.commit();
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
    for (const unsigned char ch : absolute.generic_u8string()) {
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

bool usesWal(sqlite3* db) {
    const auto query = prepare(db, "PRAGMA journal_mode");
    if (sqlite3_step(query.get()) != SQLITE_ROW) databaseError(db);
    const auto* mode = reinterpret_cast<const char*>(sqlite3_column_text(query.get(), 0));
    return mode && std::string_view(mode) == "wal";
}

// Writers may initialize concurrently. An inspector must not choose an
// immutable snapshot between file creation and WAL initialization.
std::shared_mutex schemaPublication;

bool configureStore(sqlite3* db, std::uint64_t maximumBytes) {
    const std::shared_lock opening(schemaPublication);
    using namespace std::chrono_literals;
    auto delay = 2ms;
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    for (;;) {
        try {
            initializeSchema(db);
            // Setting the journal mode can need an exclusive lock while
            // simultaneous cold connections are configuring the database.
            if (!usesWal(db)) execute(db, "PRAGMA journal_mode = WAL");
            execute(db, "PRAGMA synchronous = NORMAL; PRAGMA foreign_keys = ON; "
                        "PRAGMA wal_autocheckpoint = 128; PRAGMA journal_size_limit = 1048576");
            return configureCapacity(db, maximumBytes);
        } catch (const DatabaseError& error) {
            const auto status = error.status & 0xff;
            if ((status != SQLITE_BUSY && status != SQLITE_LOCKED) ||
                std::chrono::steady_clock::now() >= deadline) throw;
        }
        std::this_thread::sleep_for(delay);
        delay = std::min(delay * 2, 32ms);
    }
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

    void bind(int position, sqlite3_int64 value) const {
        check(sqlite3_db_handle(statement_), sqlite3_bind_int64(statement_, position, value));
    }

    void bind(int position, float value) const {
        check(sqlite3_db_handle(statement_), sqlite3_bind_double(statement_, position, value));
    }

    void bind(int position, std::span<const std::uint8_t> bytes) const {
        // Encoded entries outlive this use, including the reset and clear.
        check(sqlite3_db_handle(statement_), sqlite3_bind_blob64(statement_, position, bytes.data(), bytes.size(),
            SQLITE_STATIC));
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

bool validMeasure(float value) {
    return value == -1.0F || (std::isfinite(value) && value >= 0.0F);
}

bool validDatum(TerrainDatumStatus status, std::string_view datum) {
    const bool physical = status == TerrainDatumStatus::native || status == TerrainDatumStatus::transformed;
    return status <= TerrainDatumStatus::unavailable && (!physical || !datum.empty());
}

bool validMetadata(const HeightTile& tile) {
    const auto& source = tile.provenance;
    return std::isfinite(tile.maximumError) && tile.maximumError >= 0.0F &&
        !source.source.empty() && source.source.size() <= maximumMetadataBytes &&
        source.version.size() <= maximumMetadataBytes && source.datum.size() <= maximumMetadataBytes &&
        validMeasure(source.resolutionMetres) && validMeasure(source.uncertaintyMetres) &&
        validMeasure(source.effectiveResolutionMetres) && validDatum(source.datumStatus, source.datum);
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

bool readText(sqlite3_stmt* statement, int column, SharedName& destination) {
    if (sqlite3_column_type(statement, column) != SQLITE_TEXT) return false;
    const auto* data = sqlite3_column_text(statement, column);
    const int count = sqlite3_column_bytes(statement, column);
    if (!data || count > maximumMetadataBytes) return false;
    destination = std::string_view(reinterpret_cast<const char*>(data), count);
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
    return readInt(statement, 9, id.zoom) && readInt(statement, 10, id.x) && readInt(statement, 11, id.y) &&
        readText(statement, 12, generation) && validKey(id, generation);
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
        readNumber(statement, 7, source.effectiveResolutionMetres) &&
        validMetadata(tile);
}

bool validContributions(const HeightTile& tile) {
    if (tile.contributions.size() > HeightTile::maximumContributors ||
        (!tile.sampleSources.empty() && tile.sampleSources.size() != sampleCount)) return false;
    std::array<std::uint16_t, HeightTile::maximumContributors> sampleCounts{};
    for (const auto source : tile.sampleSources) {
        if (source == HeightTile::unknownSource) continue;
        if (source >= tile.contributions.size()) return false;
        ++sampleCounts[source];
    }
    for (std::size_t index = 0; index < tile.contributions.size(); ++index) {
        const auto& contribution = tile.contributions[index];
        if (contribution.source.empty() || contribution.source.size() > maximumMetadataBytes ||
            !contribution.generation.validLength(maximumMetadataBytes) ||
            contribution.datum.size() > maximumMetadataBytes ||
            !validMeasure(contribution.nativeResolutionMetres) || !validMeasure(contribution.uncertaintyMetres) ||
            !validDatum(contribution.datumStatus, contribution.datum) || contribution.sampleCount > sampleCount ||
            (!tile.sampleSources.empty() && sampleCounts[index] != contribution.sampleCount)) return false;
    }
    return true;
}

using serde::append;

void appendText(std::vector<std::uint8_t>& bytes, std::string_view value) {
    append(bytes, static_cast<std::uint16_t>(value.size()));
    bytes.insert(bytes.end(), value.begin(), value.end());
}

class PayloadReader {
public:
    explicit PayloadReader(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}

    template<serde::Scalar T>
    bool read(T& value) { return serde::readLittle(bytes_, value); }

    bool read(SharedName& value) {
        std::string_view text;
        if (!read(text)) return false;
        value = text;
        return true;
    }

    bool read(TerrainGeneration& value) {
        std::string_view text;
        if (!read(text)) return false;
        value = TerrainGeneration::decode(text);
        return true;
    }

    bool read(std::string_view& value) {
        std::uint16_t count{};
        if (!read(count) || count > maximumMetadataBytes || bytes_.size() < count) return false;
        value = std::string_view(reinterpret_cast<const char*>(bytes_.data()), count);
        bytes_ = bytes_.subspan(count);
        return true;
    }

    [[nodiscard]] std::span<const std::uint8_t> remaining() const { return bytes_; }

private:
    std::span<const std::uint8_t> bytes_;
};

void packSamples(const HeightTile& tile, std::vector<std::uint8_t>& bytes, TerrainLayout layout) {
    bytes.resize(gridEnd(layout));
    bytes.reserve(gridEnd(layout) + tile.sampleSources.size());
    bytes[0] = static_cast<std::uint8_t>(tile.landRefinement);
    bytes[1] = static_cast<std::uint8_t>(tile.contributions.size());
    bytes[2] = !tile.sampleSources.empty();
    if (layout == TerrainLayout::pack) {
        pack_grid::encode(tile, std::span(bytes).subspan(3));
    } else for (std::size_t i = 0; i < sampleCount; ++i) {
        const auto classification = tile.classification[i];
        if (classification > TerrainSurface::drying) {
            throw std::invalid_argument("Invalid normalized terrain surface classification");
        }
        const auto height = std::bit_cast<std::uint16_t>(tile.elevations[i]);
        const auto begin = 3 + 3 * i;
        bytes[begin] = static_cast<std::uint8_t>(height);
        bytes[begin + 1] = static_cast<std::uint8_t>(height >> 8);
        bytes[begin + 2] = static_cast<std::uint8_t>(classification);
    }
    for (const auto& contribution : tile.contributions) {
        appendText(bytes, contribution.source);
        appendText(bytes, contribution.generation.text());
        appendText(bytes, contribution.datum);
        append(bytes, std::bit_cast<std::uint32_t>(contribution.nativeResolutionMetres));
        append(bytes, std::bit_cast<std::uint32_t>(contribution.uncertaintyMetres));
        append(bytes, static_cast<std::uint8_t>(contribution.datumStatus));
        append(bytes, contribution.sampleCount);
    }
    bytes.insert(bytes.end(), tile.sampleSources.begin(), tile.sampleSources.end());
}

bool unpackSamples(sqlite3_stmt* statement, HeightTile& tile, TerrainLayout layout) {
    if (sqlite3_column_type(statement, 8) != SQLITE_BLOB) return false;
    const auto count = sqlite3_column_bytes(statement, 8);
    const auto* data = static_cast<const std::uint8_t*>(sqlite3_column_blob(statement, 8));
    // The Zstandard frame header follows the four-byte magic. Bit 2 is its
    // checksum flag (RFC 8878 section 3.1.1.1.3).
    constexpr std::uint8_t contentChecksum = 1 << 2;
    if (!data || count <= 4 || static_cast<std::size_t>(count) > ZSTD_compressBound(maximumPayloadSize) ||
        (data[4] & contentChecksum) == 0) return false;
    const auto encoded = std::span(data, static_cast<std::size_t>(count));
    const auto payloadSize = ZSTD_getFrameContentSize(encoded.data(), encoded.size());
    if (payloadSize < gridEnd(layout) || payloadSize > maximumPayloadSize) return false;
    std::vector<std::uint8_t> bytes;
    try {
        bytes = zstdDecompress(encoded, static_cast<std::size_t>(payloadSize));
    } catch (const std::runtime_error&) {
        return false;
    }
    const auto refinement = static_cast<TerrainLandRefinement>(bytes[0]);
    const auto contributors = bytes[1];
    const auto mapped = bytes[2];
    if (refinement > TerrainLandRefinement::copernicus90 || contributors > HeightTile::maximumContributors ||
        mapped > 1) return false;
    tile.landRefinement = refinement;
    if (layout == TerrainLayout::pack) {
        if (!pack_grid::decode(std::span(bytes).subspan(3,pack_grid::size),tile)) return false;
    } else for (std::size_t i = 0; i < sampleCount; ++i) {
        const auto begin = 3 + 3 * i;
        const auto height = static_cast<std::uint16_t>(bytes[begin] | (bytes[begin + 1] << 8));
        const auto classification = static_cast<TerrainSurface>(bytes[begin + 2]);
        if (classification > TerrainSurface::drying) return false;
        tile.elevations[i] = std::bit_cast<std::int16_t>(height);
        tile.classification[i] = classification;
    }
    PayloadReader reader(std::span<const std::uint8_t>(bytes).subspan(gridEnd(layout)));
    tile.contributions.resize(contributors);
    for (auto& contribution : tile.contributions) {
        std::uint8_t status{};
        if (!reader.read(contribution.source) || !reader.read(contribution.generation) ||
            !reader.read(contribution.datum) || !reader.read(contribution.nativeResolutionMetres) ||
            !reader.read(contribution.uncertaintyMetres) || !reader.read(status) ||
            !reader.read(contribution.sampleCount)) return false;
        contribution.datumStatus = static_cast<TerrainDatumStatus>(status);
    }
    const auto sources = reader.remaining();
    if (sources.size() != (mapped ? sampleCount : 0)) return false;
    tile.sampleSources.assign(sources.begin(), sources.end());
    return validContributions(tile);
}

bool unpackTile(sqlite3_stmt* statement, HeightTile& tile, TerrainLayout layout) {
    return unpackMetadata(statement, tile) && unpackSamples(statement, tile, layout);
}

constexpr std::array certificateMeasures{
    &TerrainSurfaceApproximation::maximumError, &TerrainSurfaceApproximation::rmsError,
    &TerrainSurfaceApproximation::maximumParentSpan, &TerrainSurfaceApproximation::minimumMagnitude,
    &TerrainSurfaceApproximation::maximumMagnitude, &TerrainSurfaceApproximation::maximumSlope,
    &TerrainSurfaceApproximation::maximumSlopeError,
};

bool validCertificate(const TerrainSurfaceApproximation& error) {
    return (error.surface == TerrainSurface::land || error.surface == TerrainSurface::water) &&
        std::ranges::all_of(certificateMeasures, [&](const auto field) {
            const auto value = error.*field;
            return std::isfinite(value) && value >= 0;
        }) &&
        error.minimumMagnitude <= error.maximumMagnitude && error.maximumMagnitude <= 32767 &&
        error.maximumError <= error.maximumMagnitude - error.minimumMagnitude &&
        error.maximumParentSpan <= error.maximumMagnitude - error.minimumMagnitude &&
        (error.surface != TerrainSurface::water || error.minimumMagnitude >= 5);
}

std::optional<TerrainSurfaceApproximation> unpackCertificate(sqlite3_stmt* statement, int column,
                                                              TerrainTileId id, std::string_view generation) {
    if (sqlite3_column_type(statement, column) != SQLITE_BLOB) return {};
    const auto count = sqlite3_column_bytes(statement, column);
    const auto* data = static_cast<const std::uint8_t*>(sqlite3_column_blob(statement, column));
    const auto payloadSize = certificateFixedPayloadSize + generation.size();
    if (!data || count <= 4 || static_cast<std::size_t>(count) > ZSTD_compressBound(payloadSize) ||
        (data[4] & (1 << 2)) == 0) return {};
    std::vector<std::uint8_t> bytes;
    try {
        bytes = zstdDecompress(std::span(data, static_cast<std::size_t>(count)), payloadSize);
    } catch (const std::runtime_error&) {
        return {};
    }
    PayloadReader reader(bytes);
    std::uint32_t zoom{}, x{}, y{};
    std::string_view payloadGeneration;
    if (!reader.read(zoom) || !reader.read(x) || !reader.read(y) || !reader.read(payloadGeneration) ||
        zoom != static_cast<std::uint32_t>(id.zoom) || x != static_cast<std::uint32_t>(id.x) ||
        y != static_cast<std::uint32_t>(id.y) || payloadGeneration != generation) return {};
    std::uint8_t surface{};
    TerrainSurfaceApproximation error;
    std::uint8_t version{};
    if (!reader.read(version) || version != gradientVersion || !reader.read(surface)) return {};
    error.surface = static_cast<TerrainSurface>(surface);
    for (const auto field : certificateMeasures) {
        if (!reader.read(error.*field)) return {};
    }
    return reader.remaining().empty() && validCertificate(error) ? std::optional{error} : std::nullopt;
}

} // namespace

namespace {

constexpr const char* tileFields =
    "error, source, version, datum, resolution, uncertainty, datum_status, effective_resolution, samples";

enum class PublishResult { written, full, deferred };

struct EncodedTile {
    const TerrainCacheEntry* entry{};
    std::vector<std::uint8_t> owned; // Empty if the producer encoded the samples.
    std::span<const std::uint8_t> samples;
};

Compressor sampleCompressor() {
    Compressor result(ZSTD_createCCtx(), ZSTD_freeCCtx);
    if (!result || ZSTD_isError(ZSTD_CCtx_setParameter(result.get(), ZSTD_c_checksumFlag, 1))) {
        throw std::runtime_error("Cannot allocate normalized terrain compressor");
    }
    return result;
}

std::vector<std::uint8_t> encodeSamples(const HeightTile& tile, ZSTD_CCtx* compressor, std::vector<std::uint8_t>& scratch, TerrainLayout layout) {
    const auto started = terrain_trace::now();
    if (!validMetadata(tile) || !validContributions(tile) || tile.landRefinement > TerrainLandRefinement::copernicus90) {
        throw std::invalid_argument("Invalid normalized terrain tile metadata");
    }
    packSamples(tile, scratch, layout);
    std::vector<std::uint8_t> samples(ZSTD_compressBound(scratch.size()));
    const auto size = ZSTD_compress2(compressor, samples.data(), samples.size(), scratch.data(), scratch.size());
    if (ZSTD_isError(size)) throw std::runtime_error("Cannot compress normalized terrain tile");
    samples.resize(size);
    terrain_trace::duration("normalized_cache_compression", started, tile.id, size);
    return samples;
}

std::string evictionOrder(bool useFocus) {
    // Bounded bonuses keep valuable tiles longer while old activity ages out.
    // Prefer the current write's neighborhood, treating the world as wrapped.
    std::string sql = useFocus ?
        "WITH positions AS (SELECT id, zoom, ((2*x+1) * 16) >> zoom AS column, "
        "((2*y+1) * 16) >> zoom AS row FROM terrain_tiles) "
        "SELECT t.id FROM positions AS t JOIN terrain_activity AS a ON a.id = t.id " :
        "SELECT t.id FROM terrain_tiles AS t JOIN terrain_activity AS a ON a.id = t.id ";
    sql +=
        "WHERE a.protected = 0 ORDER BY a.last_access + "
        "min(a.accesses, 16) * 900 + min(a.cost_ms, 1440) * 5 + a.prepared * 1800 + "
        "CASE WHEN t.zoom = 0 THEN 28800 ELSE max(0, 5 - t.zoom) * 600 END ";
    if (useFocus) {
        sql += "+ "
            "max(0, 900 - 150 * (min(abs(column - ?1), 32 - abs(column - ?1)) + abs(row - ?2))) ";
    }
    return sql + (useFocus ? ", t.id LIMIT ?3" : ", t.id LIMIT ?1");
}

} // namespace

struct TerrainStore::Impl {
    NameDictionary names;
    explicit Impl(const std::filesystem::path& path, std::uint64_t maximumBytes)
        : db(openStore(path)), walPath(path.string() + "-wal"), compressor(sampleCompressor()) {
        const terrain_trace::Scope setup("normalized_cache_setup");
        writable = configureStore(db.get(), maximumBytes);
        const auto selector = std::string("SELECT ") + tileFields + ", id, revision "
            "FROM terrain_tiles WHERE generation = ?1 AND zoom = ?2 AND x = ?3 AND y = ?4";
        select = prepare(db.get(), selector.c_str());
        publish = prepare(db.get(),
            "INSERT INTO terrain_tiles (generation, zoom, x, y, error, source, version, datum, resolution,"
            " uncertainty, datum_status, effective_resolution, samples)"
            " VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13)"
            " ON CONFLICT(generation, zoom, x, y) DO UPDATE SET error = excluded.error, source = excluded.source,"
            " version = excluded.version, datum = excluded.datum, resolution = excluded.resolution,"
            " uncertainty = excluded.uncertainty, datum_status = excluded.datum_status,"
            " effective_resolution = excluded.effective_resolution, samples = excluded.samples,"
            " revision = revision + 1 RETURNING id");
        activity = prepare(db.get(),
            "INSERT INTO terrain_activity (id, last_access, cost_ms, prepared, protected) VALUES (?1, ?2, ?3, ?4, ?5)"
            " ON CONFLICT(id) DO UPDATE SET last_access = max(last_access, excluded.last_access),"
            " cost_ms = max(cost_ms, excluded.cost_ms), prepared = max(prepared, excluded.prepared),"
            " protected = max(protected, excluded.protected)");
        releaseFallback = prepare(db.get(),
            "UPDATE terrain_activity SET protected = 0 WHERE protected = 1 AND id IN "
            "(SELECT id FROM terrain_tiles WHERE id != ?1 AND zoom = ?2 AND x = ?3 AND y = ?4)");
        markAccess = prepare(db.get(),
            "UPDATE terrain_activity SET accesses = min(32, ?3 + "
            " max(0, accesses - max(0, ?2 - last_access) / 21600)), last_access = max(last_access, ?2)"
            " WHERE id = ?1");
        removeCorrupt = prepare(db.get(), "DELETE FROM terrain_tiles WHERE id = ?1 AND revision = ?2");
        const auto evictSql = "DELETE FROM terrain_tiles WHERE id IN (" + evictionOrder(true) + ")";
        evict = prepare(db.get(), evictSql.c_str());
    }

    [[nodiscard]] bool walHasSpace() const {
        return storedBytes(walPath).value_or(0) < walLimit;
    }

    [[nodiscard]] bool ensureWalSpace(bool prepared = false) const {
        if (walHasSpace()) return true;
        // An existing reader can keep old WAL frames alive. Skip cache writes
        // until that reader leaves instead of blocking or growing without limit.
        check(db.get(), sqlite3_busy_timeout(db.get(), prepared ? 100 : 0));
        const int result = sqlite3_wal_checkpoint_v2(db.get(), "main", SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr);
        check(db.get(), sqlite3_busy_timeout(db.get(), 250));
        if (result == SQLITE_BUSY || result == SQLITE_LOCKED) return false;
        check(db.get(), result);
        return true;
    }

    void flushTouches() {
        for (const auto& [id, access] : touches) {
            const StatementUse update(markAccess.get());
            update.bind(1, id);
            update.bind(2, access.when);
            update.bind(3, access.count);
            if (update.step() != SQLITE_DONE) databaseError(db.get());
        }
    }

    void persistTouches() noexcept {
        if (touches.empty()) return;
        // Access tracking is opportunistic, including on worker shutdown.
        // Never wait for another process to finish with this cache.
        sqlite3_busy_timeout(db.get(), 0);
        try {
            if (walHasSpace()) {
                const Transaction transaction(db.get());
                if (walHasSpace()) {
                    flushTouches();
                    transaction.commit();
                    touches.clear();
                }
            }
        } catch (const std::exception&) {
        }
        sqlite3_busy_timeout(db.get(), 250);
        nextTouchWrite = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    }

    void touch(sqlite3_int64 id) {
        const auto now = std::chrono::steady_clock::now();
        if (touches.size() >= maximumTouches && now >= nextTouchWrite) persistTouches();
        const auto found = touches.find(id);
        if (found == touches.end() && touches.size() >= maximumTouches) return;
        auto& access = touches[id];
        access.when = nowSeconds();
        access.count = std::min(32, access.count + 1);
    }

    void discard(sqlite3_int64 id, sqlite3_int64 revision) {
        if (!ensureWalSpace()) return;
        const Transaction transaction(db.get(), true);
        if (!transaction || !walHasSpace()) return;
        const StatementUse remove(removeCorrupt.get());
        remove.bind(1, id);
        remove.bind(2, revision);
        const auto result = remove.step();
        if (result == SQLITE_FULL) return;
        if (result != SQLITE_DONE) databaseError(db.get());
        transaction.commit();
        touches.erase(id);
    }

    EncodedTile encode(const TerrainCacheEntry& entry) {
        if (!validKey(entry.tile.id, entry.generation)) throw std::invalid_argument("Invalid normalized terrain tile key");
        const auto layout = layoutFor(entry.generation);
        if (entry.samples) {
            if (entry.samples->layout_ != layout) throw std::invalid_argument("Mismatched terrain sample layout");
            return {&entry, {}, entry.samples->bytes_};
        }
        auto samples = encodeSamples(entry.tile, compressor.get(), scratch, layout);
        const std::span<const std::uint8_t> view(samples);
        return {&entry, std::move(samples), view}; // Moving the vector keeps its storage.
    }

    bool writeTile(const EncodedTile& encoded, sqlite3_int64 now) {
        const auto& [generation, tile, retention, prepared] = *encoded.entry;
        sqlite3_int64 id{};
        {
            const StatementUse use(publish.get());
            bindKey(use, tile.id, generation);
            const auto& source = tile.provenance;
            use.bind(5, tile.maximumError);
            use.bind(6, source.source);
            use.bind(7, source.version);
            use.bind(8, source.datum);
            use.bind(9, source.resolutionMetres);
            use.bind(10, source.uncertaintyMetres);
            use.bind(11, static_cast<int>(source.datumStatus));
            use.bind(12, source.effectiveResolutionMetres);
            use.bind(13, encoded.samples);
            const auto result = use.step();
            if (result == SQLITE_FULL) return false;
            if (result != SQLITE_ROW) databaseError(db.get());
            id = sqlite3_column_int64(publish.get(), 0);
            const auto done = use.step();
            if (done == SQLITE_FULL) return false;
            if (done != SQLITE_DONE) databaseError(db.get());
        }
        const bool protect = retention.protectFallback && tile.id.zoom <= 1;
        {
            const StatementUse use(activity.get());
            use.bind(1, id);
            use.bind(2, now);
            use.bind(3, static_cast<int>(std::min(1440U, retention.reconstructionMilliseconds)));
            use.bind(4, static_cast<int>(retention.prepared));
            use.bind(5, static_cast<int>(protect));
            const auto result = use.step();
            if (result == SQLITE_FULL) return false;
            if (result != SQLITE_DONE) databaseError(db.get());
        }
        if (protect) {
            const StatementUse use(releaseFallback.get());
            use.bind(1, id);
            use.bind(2, tile.id.zoom);
            use.bind(3, tile.id.x);
            use.bind(4, tile.id.y);
            const auto result = use.step();
            if (result == SQLITE_FULL) return false;
            if (result != SQLITE_DONE) databaseError(db.get());
        }
        return true;
    }

    PublishResult publishBatch(std::span<const EncodedTile> entries, bool reclaim) {
        const terrain_trace::Scope publication("normalized_cache_transaction");
        const bool prepared = std::ranges::any_of(entries, [](const auto& entry) {
            return entry.entry->retention.prepared;
        });
        if (!ensureWalSpace(prepared)) return PublishResult::deferred;
        const auto waiting = terrain_trace::now();
        const Transaction transaction(db.get(), true);
        terrain_trace::duration("normalized_cache_write_lock_wait", waiting);
        if (!transaction || !walHasSpace()) return PublishResult::deferred;
        const bool flush = reclaim || touches.size() == maximumTouches;
        if (flush) flushTouches();
        if (reclaim) {
            const StatementUse use(evict.get());
            const auto id = entries.back().entry->tile.id;
            use.bind(1, ((2 * id.x + 1) * 16) >> id.zoom);
            use.bind(2, ((2 * id.y + 1) * 16) >> id.zoom);
            use.bind(3, static_cast<int>(2 * entries.size() + 1));
            if (use.step() != SQLITE_DONE) databaseError(db.get());
            if (!sqlite3_changes(db.get())) return PublishResult::full;
        }
        const auto now = nowSeconds();
        for (const auto& entry : entries) {
            if (!writeTile(entry, now)) return PublishResult::full;
        }
        transaction.commit();
        if (flush) touches.clear();
        return PublishResult::written;
    }

    std::size_t persist(std::span<const EncodedTile> entries, std::span<std::uint8_t> admitted) {
        auto result = publishBatch(entries, false);
        if (result == PublishResult::full) result = publishBatch(entries, true);
        if (result == PublishResult::written) {
            std::ranges::fill(admitted, 1);
            return entries.size();
        }
        if (result == PublishResult::deferred || entries.size() == 1) return 0;
        const auto split = entries.size() / 2;
        const auto admittedSplit = admitted.empty() ? 0 : split;
        const auto first = persist(entries.first(split), admitted.first(admittedSplit));
        return first + persist(entries.subspan(split), admitted.subspan(admittedSplit));
    }

    struct Access {
        sqlite3_int64 when{};
        int count{};
    };

    Database db;
    std::filesystem::path walPath;
    Compressor compressor;
    Statement select{nullptr, sqlite3_finalize};
    Statement publish{nullptr, sqlite3_finalize};
    Statement activity{nullptr, sqlite3_finalize};
    Statement releaseFallback{nullptr, sqlite3_finalize};
    Statement markAccess{nullptr, sqlite3_finalize};
    Statement removeCorrupt{nullptr, sqlite3_finalize};
    Statement evict{nullptr, sqlite3_finalize};
    std::map<sqlite3_int64, Access> touches;
    std::chrono::steady_clock::time_point nextTouchWrite{};
    std::vector<std::uint8_t> scratch;
    bool writable{};
};

TerrainSamples::TerrainSamples(const HeightTile& tile, TerrainLayout layout) : layout_(layout) {
    thread_local const Compressor compressor = sampleCompressor();
    thread_local std::vector<std::uint8_t> scratch;
    bytes_ = encodeSamples(tile, compressor.get(), scratch, layout);
}

TerrainStore::TerrainStore(const std::filesystem::path& path, std::uint64_t maximumBytes)
    : impl_(std::make_unique<Impl>(path, maximumBytes)) {}

TerrainStore::~TerrainStore() { impl_->persistTouches(); }

std::optional<HeightTile> TerrainStore::read(TerrainTileId id, std::string_view generation) {
    HeightTile tile;
    tile.id = id;
    sqlite3_int64 row{}, revision{};
    bool valid{};
    {
        auto* const query = impl_->select.get();
        const StatementUse use(query);
        bindKey(use, id, generation);
        const auto started = terrain_trace::now();
        const auto result = use.step();
        terrain_trace::duration("normalized_cache_lookup", started, id, result == SQLITE_ROW);
        if (result == SQLITE_DONE) return std::nullopt;
        if (result != SQLITE_ROW) databaseError(impl_->db.get());
        row = sqlite3_column_int64(query, 9);
        revision = sqlite3_column_int64(query, 10);
        const terrain_trace::Scope decoding("normalized_cache_decode", id);
        NameScope names(impl_->names);
        valid = unpackTile(query, tile, layoutFor(generation));
    }
    if (!valid) {
        impl_->discard(row, revision);
        return std::nullopt;
    }
    impl_->touch(row);
    return tile;
}

bool TerrainStore::write(std::string_view generation, const HeightTile& tile, TerrainCacheWrite retention) {
    const TerrainCacheEntry entry{generation, tile, retention};
    return writeBatch(std::span(&entry, 1)) != 0;
}

std::size_t TerrainStore::writeBatch(std::span<const TerrainCacheEntry> entries, std::span<std::uint8_t> admitted) {
    if (!admitted.empty() && admitted.size() != entries.size()) {
        throw std::invalid_argument("Normalized terrain batch admission count does not match the batch");
    }
    std::ranges::fill(admitted, 0);
    if (!impl_->writable) return 0;
    std::size_t written = 0;
    std::vector<EncodedTile> encoded;
    encoded.reserve(std::min(maximumBatch, entries.size()));
    while (!entries.empty()) {
        const auto count = std::min(maximumBatch, entries.size());
        encoded.clear();
        for (const auto& entry : entries.first(count)) encoded.push_back(impl_->encode(entry));
        const auto admittedCount = admitted.empty() ? 0 : count;
        written += impl_->persist(encoded, admitted.first(admittedCount));
        entries = entries.subspan(count);
        admitted = admitted.subspan(admittedCount);
    }
    return written;
}

void TerrainStore::readCertificates(TerrainErrorCertificates& certificates) {
    certificates.edges.clear();
    const auto db = impl_->db.get();
    if (integerQuery(db, "SELECT count(*) FROM sqlite_schema WHERE type = 'table' AND name = 'terrain_certificates_v1'") != 1) {
        return;
    }
    const auto query = prepare(db, "SELECT generation, zoom, x, y, bounds FROM terrain_certificates_v1"
                                   " ORDER BY id DESC LIMIT ?1");
    const StatementUse use(query.get());
    use.bind(1, maximumCertificates);
    int result;
    while ((result = use.step()) == SQLITE_ROW) {
        TerrainTileId id;
        std::string generation;
        if (!readInt(query.get(), 1, id.zoom) || !readInt(query.get(), 2, id.x) || !readInt(query.get(), 3, id.y) ||
            !readText(query.get(), 0, generation) || !validKey(id, generation) || id.zoom == 0 ||
            certificates.generations[id.zoom] != generation) continue;
        if (const auto error = unpackCertificate(query.get(), 4, id, generation)) {
            certificates.edges.insert_or_assign(id, *error);
        }
    }
    if (result != SQLITE_DONE) databaseError(db);
}

bool TerrainStore::writeCertificates(std::span<const TerrainCertificateEntry> entries) {
    if (entries.empty()) return true;
    if (!impl_->writable || !impl_->ensureWalSpace()) return false;
    const auto db = impl_->db.get();
    const Transaction transaction(db, true);
    if (!transaction || !impl_->walHasSpace()) return false;
    execute(db, "CREATE TABLE IF NOT EXISTS terrain_certificates_v1 ("
                " id INTEGER PRIMARY KEY, generation TEXT NOT NULL, zoom INTEGER NOT NULL,"
                " x INTEGER NOT NULL, y INTEGER NOT NULL, bounds BLOB NOT NULL,"
                " UNIQUE(generation, zoom, x, y)) STRICT");
    const auto insert = prepare(db, "INSERT OR REPLACE INTO terrain_certificates_v1"
                                    " (generation, zoom, x, y, bounds) VALUES (?1, ?2, ?3, ?4, ?5)");
    for (const auto& entry : entries) {
        if (!validKey(entry.id, entry.generation) || entry.id.zoom == 0 || !validCertificate(entry.error)) continue;
        std::vector<std::uint8_t> payload;
        payload.reserve(certificateFixedPayloadSize + entry.generation.size());
        append(payload, static_cast<std::uint32_t>(entry.id.zoom));
        append(payload, static_cast<std::uint32_t>(entry.id.x));
        append(payload, static_cast<std::uint32_t>(entry.id.y));
        appendText(payload, entry.generation);
        append(payload, gradientVersion);
        append(payload, static_cast<std::uint8_t>(entry.error.surface));
        for (const auto field : certificateMeasures) append(payload, std::bit_cast<std::uint64_t>(entry.error.*field));
        std::vector<std::uint8_t> encoded(ZSTD_compressBound(payload.size()));
        const auto size = ZSTD_compress2(impl_->compressor.get(), encoded.data(), encoded.size(), payload.data(), payload.size());
        if (ZSTD_isError(size)) return false;
        const StatementUse use(insert.get());
        bindKey(use, entry.id, entry.generation);
        use.bind(5, std::span(encoded).first(size));
        const auto result = use.step();
        if (result == SQLITE_FULL) return false;
        if (result != SQLITE_DONE) databaseError(db);
    }
    const auto trim = prepare(db, "DELETE FROM terrain_certificates_v1 WHERE id <= "
                                  "(SELECT id FROM terrain_certificates_v1 ORDER BY id DESC LIMIT 1 OFFSET ?1)");
    const StatementUse use(trim.get());
    use.bind(1, maximumCertificates);
    const auto result = use.step();
    if (result == SQLITE_FULL) return false;
    if (result != SQLITE_DONE) databaseError(db);
    transaction.commit();
    return true;
}

std::vector<HeightTile> readPackagedTerrain(const std::filesystem::path& path, std::string_view generation) {
    NameScope names;
    const terrain_trace::Scope decode("packaged_terrain_decode");
    const auto db = openDatabase(chart::platform::narrow(immutableSqliteUri(path)).c_str(), SQLITE_OPEN_READONLY | SQLITE_OPEN_URI);
    validateSchema(db.get());
    const auto sql = std::string("SELECT ") + tileFields + ", zoom, x, y, generation "
        "FROM terrain_tiles WHERE generation = ?1 ORDER BY zoom, y, x LIMIT 6";
    const auto query = prepare(db.get(), sql.c_str());
    const StatementUse use(query.get());
    use.bind(1, generation);
    std::vector<HeightTile> tiles;
    tiles.reserve(5);
    int result{};
    while ((result = use.step()) == SQLITE_ROW) {
        HeightTile tile;
        const auto index = static_cast<int>(tiles.size()) - 1;
        const auto expected = index < 0 ? TerrainTileId{} : TerrainTileId{1, index % 2, index / 2};
        if (index >= 4 || !unpackKey(query.get(), tile.id) || tile.id != expected || !unpackTile(query.get(), tile, TerrainLayout::cache) ||
            std::ranges::find(tile.elevations, HeightTile::noData) != tile.elevations.end()) return {};
        tiles.push_back(std::move(tile));
    }
    if (result != SQLITE_DONE) databaseError(db.get());
    if (tiles.size() != 5) return {};
    return tiles;
}

// A small per-worker pool keeps the serial SQLite handles private. An index
// of contiguous runs rules out other regions before opening their databases.
static std::shared_ptr<const HeightTile> lookupTerrain(TerrainTileId id, bool* regional,
        std::filesystem::path* chart = nullptr, bool worldOnly = false) {
    struct Region {
        std::filesystem::path root;
        TerrainPackIndex runs;
        bool world;
        std::filesystem::path chart;
    };
    struct Reader {
        std::filesystem::path root;
        Database db;
        Statement query{nullptr, sqlite3_finalize};
        explicit Reader(const std::filesystem::path& path)
            : root(path), db(openDatabase(immutableSqliteUri(root / terrainStoreCacheDirectory / "pack.sqlite3").c_str(),
                                           SQLITE_OPEN_READONLY | SQLITE_OPEN_URI)) {
            validateSchema(db.get());
            execute(db.get(), "PRAGMA cache_size=-256");
            query = prepare(db.get(), (std::string("SELECT ") + tileFields +
                " FROM terrain_tiles WHERE generation=?1 AND zoom=?2 AND x=?3 AND y=?4").c_str());
        }
    };
    // A worker keeps its SQLite statements private. All workers share
    // the immutable indexes until the registry publishes another generation.
    using Regions = std::vector<Region>;
    static std::mutex rebuild;
    static std::size_t published{};
    static std::shared_ptr<const Regions> shared;
    thread_local std::size_t snapshot{};
    thread_local std::shared_ptr<const Regions> regions;
    thread_local std::array<std::unique_ptr<Reader>, 2> pool;
    const auto generation = packGeneration();
    if (generation != snapshot) {
        std::lock_guard lock(rebuild);
        if (published != generation) {
            auto next = std::make_shared<Regions>();
            const auto roots = packRoots();
            for (const auto& root : roots) {
                auto name = root.parent_path().filename().string();
                if (!name.ends_with("-3d")) continue;
                name.resize(name.size()-3);
                std::filesystem::path paired;
                if (name != "world") {
                    for (const auto& candidate : roots) {
                        if (candidate.parent_path().filename() != name) continue;
                        std::error_code ec;
                        if (std::filesystem::is_regular_file(candidate/"depths.sqlite",ec) &&
                            std::filesystem::is_regular_file(candidate/"features.sqlite",ec)) paired = candidate;
                        break;
                    }
                }
                next->push_back({root,TerrainPackIndex(root / terrainStoreCacheDirectory / "runs.txt"),
                                 name == "world",std::move(paired)});
            }
            // Preserve revision order within each group. The global base always comes last.
            std::stable_partition(next->begin(), next->end(), [](const Region& r) { return !r.world; });
            shared = std::move(next);
            published = generation;
        }
        regions = shared;
        pool = {};
        snapshot = generation;
    }
    if (!regions) return {};
    for (const auto& region : *regions) {
        if (!region.world && (worldOnly || ((regional || chart) && region.chart.empty()))) continue;
        if (!region.runs.contains(id.zoom,id.x,id.y)) continue;
        if (chart) *chart = region.chart;
        if (regional) {
            *regional = !region.world;
            return {};
        }
        if (!pool.front() || pool.front()->root != region.root) {
            if (!pool.back() || pool.back()->root != region.root)
                pool.back() = std::make_unique<Reader>(region.root);
            pool.front().swap(pool.back());
        }
        auto* query = pool.front()->query.get();
        const StatementUse use(query);
        bindKey(use,id,terrainPackGeneration);
        auto tile = std::make_shared<HeightTile>();
        tile->id = id;
        if (use.step() != SQLITE_ROW || !unpackTile(query,*tile,TerrainLayout::pack))
            throw std::runtime_error("Damaged terrain pack tile");
        return tile;
    }
    return {};
}

bool installedRegionalTerrain(TerrainTileId id) {
    bool regional{};
    lookupTerrain(id, &regional);
    return regional;
}

std::shared_ptr<const HeightTile> installedTerrain(TerrainTileId id) {
    return lookupTerrain(id, nullptr);
}

std::shared_ptr<const HeightTile> installedDisplayTerrain(TerrainTileId id, std::filesystem::path& chart) {
    chart.clear();
    return lookupTerrain(id, nullptr, &chart);
}

std::shared_ptr<const HeightTile> installedWorldTerrain(TerrainTileId id) {
    // The full world pyramid ends at z9. Never substitute another region.
    if (!validTerrainTileId(id)) return {};
    while (id.zoom > 9) id = {id.zoom-1, id.x/2, id.y/2};
    return lookupTerrain(id, nullptr, nullptr, true);
}

TerrainStoreStatus normalizedTerrainStatus(
    const std::filesystem::path& cacheDirectory, bool verify, TerrainInspection mode) {
    if (cacheDirectory.empty()) return {};
    const auto path = cacheDirectory / terrainStoreCacheDirectory / normalizedTerrainDatabaseName;
    std::unique_lock inspecting(schemaPublication);
    const auto databaseBytes = storedBytes(path);
    if (!databaseBytes || !*databaseBytes) return {};
    const auto wal = storedBytes(path.string() + "-wal");
    const auto walBytes = wal.value_or(0);
    const auto shared = storedBytes(path.string() + "-shm");
    if (mode == TerrainInspection::passive && walBytes && !shared.value_or(0) && storedBytes(path.string() + "-wal").value_or(0)) {
        throw std::runtime_error("Normalized terrain WAL requires SQLite recovery before inspection");
    }

    // The first schema commit uses a rollback journal, before WAL mode
    // starts. Even an empty WAL can belong to a live writer. Let SQLite
    // obtain its read lock in both cases. Preserve sidecar-free idle reads.
    const bool active = mode == TerrainInspection::concurrent || wal || shared ||
                        storedBytes(path.string() + "-journal");
    const auto filename = active ? path.string() : immutableSqliteUri(path);
    const auto db = openDatabase(chart::platform::narrow(filename).c_str(), SQLITE_OPEN_READONLY | (active ? 0 : SQLITE_OPEN_URI));
    execute(db.get(), "PRAGMA query_only = ON; BEGIN");
    TerrainStoreStatus status{.bytes = *databaseBytes + walBytes};
    // Opening a new store creates its file before the schema transaction
    // commits. Treat that exact empty snapshot as not yet populated. Do not
    // hide incompatible or unrelated databases.
    const auto version = integerQuery(db.get(), "PRAGMA user_version");
    if (active) inspecting.unlock(); // BEGIN has now acquired the SQLite snapshot.
    if (version == 0 &&
        integerQuery(db.get(), "PRAGMA application_id") == 0 &&
        integerQuery(db.get(), "SELECT count(*) FROM sqlite_schema") == 0) {
        execute(db.get(), "COMMIT");
        return status;
    }
    validateSchema(db.get());
    if (verify) {
        const auto sql = std::string("SELECT ") + tileFields + ", zoom, x, y, generation FROM terrain_tiles";
        const auto query = prepare(db.get(), sql.c_str());
        int step;
        while ((step = sqlite3_step(query.get())) == SQLITE_ROW) {
            HeightTile tile;
            ++status.rows;
            if (!unpackKey(query.get(), tile.id) || !unpackTile(query.get(), tile, TerrainLayout::cache)) ++status.invalid;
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

    const auto connection = openDatabase(chart::platform::narrow(path).c_str(), SQLITE_OPEN_READWRITE);
    auto* const db = connection.get();
    validateSchema(db);
    execute(db, "PRAGMA foreign_keys = ON; PRAGMA synchronous = NORMAL; PRAGMA wal_autocheckpoint = 128");
    check(db, sqlite3_wal_checkpoint_v2(db, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr));
    const auto pageSize = static_cast<std::uint64_t>(integerQuery(db, "PRAGMA page_size"));
    const auto usedPages = [db] {
        return static_cast<std::uint64_t>(integerQuery(db, "PRAGMA page_count") -
                                          integerQuery(db, "PRAGMA freelist_count"));
    };
    const auto targetPages = maximumBytes / pageSize;
    TerrainPruneResult result;
    if (usedPages() > targetPages) execute(db, "DROP TABLE IF EXISTS terrain_certificates_v1");
    // Rank only once per bounded writer transaction. A large tile can
    // satisfy the quota by itself, so check live pages after every delete.
    constexpr int batch = 64;
    const auto ranked = prepare(db, evictionOrder(false).c_str());
    const auto erase = prepare(db, "DELETE FROM terrain_tiles WHERE id=?1");
    while (usedPages() > targetPages) {
        const Transaction transaction(db);
        std::array<sqlite3_int64, batch> victims;
        int count{};
        {
            const StatementUse rows(ranked.get());
            rows.bind(1, batch);
            int status;
            while ((status = rows.step()) == SQLITE_ROW) victims.at(count++) = sqlite3_column_int64(ranked.get(), 0);
            if (status != SQLITE_DONE) databaseError(db);
        }
        int removed{};
        for (int i = 0; i < count && usedPages() > targetPages; ++i) {
            const StatementUse remove(erase.get());
            remove.bind(1, victims[i]);
            if (remove.step() != SQLITE_DONE) databaseError(db);
            removed += sqlite3_changes(db);
        }
        if (!removed) break;
        transaction.commit();
        result.rows += static_cast<std::uint64_t>(removed);
    }
    // Compact in place in bounded transactions instead of copying the store
    // into a temporary database with VACUUM.
    auto freePages = integerQuery(db, "PRAGMA freelist_count");
    while (freePages != 0) {
        execute(db, "PRAGMA incremental_vacuum(128)");
        const auto remaining = integerQuery(db, "PRAGMA freelist_count");
        if (remaining >= freePages) break;
        freePages = remaining;
    }
    check(db, sqlite3_wal_checkpoint_v2(db, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr));
    const auto after = storedBytes(path).value_or(0) + storedBytes(wal).value_or(0);
    if (before > after) result.bytes = before - after;
    return result;
}

} // namespace chart
