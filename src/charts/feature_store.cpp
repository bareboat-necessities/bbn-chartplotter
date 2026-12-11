/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store.hpp"
#include "charts/spatial_partition.hpp"
#include "enc/feature_model_codec.hpp"
#include "scheduler/resource_manager.hpp"
#include "util/xxhash64.hpp"

#include <cpl_string.h>
#include <ogr_geometry.h>
#include <ogr_spatialref.h>
#include <sqlite3.h>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <charconv>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <limits>
#include <mutex>
#include <numbers>
#include <numeric>
#include <span>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <tuple>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace chart {
namespace {

constexpr int applicationId = 0x42424E46; // BBNF
constexpr int schemaVersion = 5;
static_assert(static_cast<int>(RecordKind::feature) == 0 && static_cast<int>(RecordKind::information) == 1 &&
              static_cast<int>(RecordKind::spatial) == 2);
constexpr double radians = std::numbers::pi / 180;
constexpr double earthRadiusMetres = 6371008.8;
constexpr double metresPerNm = 1852;

[[noreturn]] void databaseError(sqlite3* db, std::string_view action) {
    throw std::runtime_error(std::string(action) + ": " + sqlite3_errmsg(db));
}

void execute(sqlite3* db, const char* sql) {
    if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) databaseError(db, "Chart feature database");
}

class Transaction {
public:
    explicit Transaction(sqlite3* db, bool immediate = true) : db_(db) {
        execute(db_, immediate ? "BEGIN IMMEDIATE" : "BEGIN");
    }
    ~Transaction() {
        if (active_) sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    void commit() {
        execute(db_, "COMMIT");
        active_ = false;
    }

private:
    sqlite3* db_;
    bool active_{true};
};

class Statement {
public:
    Statement(sqlite3* db, const std::string& sql) : db_(db) {
        if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &statement_, nullptr) != SQLITE_OK) {
            databaseError(db_, "Prepare feature query");
        }
    }
    ~Statement() { sqlite3_finalize(statement_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    void bind(int index, std::string_view value) const {
        check(sqlite3_bind_text64(statement_, index, value.empty() ? "" : value.data(), value.size(),
                                  SQLITE_TRANSIENT, SQLITE_UTF8));
    }
    void bind(int index, sqlite3_int64 value) const { check(sqlite3_bind_int64(statement_, index, value)); }
    void bind(int index, double value) const { check(sqlite3_bind_double(statement_, index, value)); }
    void bind(int index, const std::vector<std::uint8_t>& value) const {
        check(sqlite3_bind_blob64(statement_, index, value.data(), value.size(), SQLITE_TRANSIENT));
    }
    bool row() const {
        const auto status = sqlite3_step(statement_);
        if (status == SQLITE_ROW) return true;
        if (status == SQLITE_DONE) return false;
        databaseError(db_, "Run feature query");
    }
    void run() const {
        if (row()) throw std::runtime_error("Unexpected result from chart feature write");
        reset();
    }
    void reset() const {
        check(sqlite3_reset(statement_));
        check(sqlite3_clear_bindings(statement_));
    }
    [[nodiscard]] sqlite3_int64 integer(int index) const { return sqlite3_column_int64(statement_, index); }
    [[nodiscard]] double real(int index) const { return sqlite3_column_double(statement_, index); }
    [[nodiscard]] bool null(int index) const { return sqlite3_column_type(statement_, index) == SQLITE_NULL; }
    [[nodiscard]] std::string text(int index) const {
        const auto* result = reinterpret_cast<const char*>(sqlite3_column_text(statement_, index));
        return result ? std::string(result, sqlite3_column_bytes(statement_, index)) : std::string{};
    }
    [[nodiscard]] std::span<const std::uint8_t> bytes(int index) const {
        const auto* result = static_cast<const std::uint8_t*>(sqlite3_column_blob(statement_, index));
        return result ? std::span(result, static_cast<std::size_t>(sqlite3_column_bytes(statement_, index)))
                      : std::span<const std::uint8_t>{};
    }
    [[nodiscard]] std::vector<std::uint8_t> blob(int index) const {
        const auto* result = static_cast<const std::uint8_t*>(sqlite3_column_blob(statement_, index));
        return result ? std::vector(result, result + sqlite3_column_bytes(statement_, index))
                      : std::vector<std::uint8_t>{};
    }

private:
    void check(int status) const {
        if (status != SQLITE_OK) databaseError(db_, "Bind feature query");
    }
    sqlite3* db_;
    sqlite3_stmt* statement_{};
};

sqlite3_int64 scalar(sqlite3* db, const char* sql) {
    const Statement statement(db, sql);
    return statement.row() ? statement.integer(0) : 0;
}

int readSchemaVersion(sqlite3* db) {
    const auto version = scalar(db, "PRAGMA user_version");
    if (scalar(db, "PRAGMA application_id") != applicationId || version < 1 || version > schemaVersion) {
        throw std::runtime_error("Unrecognized chart feature database or schema version");
    }
    return static_cast<int>(version);
}

int initialize(sqlite3* db, FeatureStore::Mode mode) {
    if (mode == FeatureStore::Mode::readOnly) {
        return readSchemaVersion(db);
    }
    // Schema migrations preserve the row IDs shared by the dataset model,
    // feature table, R-tree and full-text index.
    execute(db, "PRAGMA foreign_keys = OFF");
    {
        Transaction transaction(db);
        if (scalar(db, "PRAGMA application_id") == 0 && scalar(db, "PRAGMA user_version") == 0 &&
            scalar(db, "SELECT count(*) FROM sqlite_schema") == 0) {
            execute(db, R"sql(
                CREATE TABLE dataset (
                    id INTEGER PRIMARY KEY, source TEXT NOT NULL, member TEXT NOT NULL, fingerprint TEXT NOT NULL,
                    cell TEXT NOT NULL, standard TEXT NOT NULL, edition TEXT NOT NULL, update_number TEXT NOT NULL,
                    producer TEXT NOT NULL, horizontal_crs TEXT NOT NULL, depth_units TEXT NOT NULL,
                    elevation_units TEXT NOT NULL, depth_datum TEXT NOT NULL, elevation_datum TEXT NOT NULL,
                    compilation_scale INTEGER NOT NULL, usage_band INTEGER NOT NULL, source_attributes TEXT NOT NULL,
                    UNIQUE (source, member)
                );
                CREATE TABLE feature (
                    id INTEGER PRIMARY KEY, dataset_id INTEGER NOT NULL REFERENCES dataset(id) ON DELETE CASCADE,
                    source_id TEXT NOT NULL, type TEXT NOT NULL, source_type TEXT NOT NULL, name TEXT NOT NULL,
                    attributes TEXT NOT NULL, source_attributes TEXT NOT NULL, geometry BLOB,
                    scale_minimum REAL NOT NULL, scale_maximum REAL NOT NULL,
                    west REAL, south REAL, east REAL, north REAL,
                    UNIQUE (dataset_id, source_id)
                );
                CREATE INDEX feature_type ON feature (type);
                CREATE INDEX feature_source_type ON feature (source_type);
                CREATE VIRTUAL TABLE feature_extent USING rtree(id, west, east, south, north);
                CREATE VIRTUAL TABLE feature_text USING fts5(type, source_type, name, attributes);
            )sql");
            execute(db, ("PRAGMA application_id = " + std::to_string(applicationId)).c_str());
            execute(db, "PRAGMA user_version = 1");
        }
        if (readSchemaVersion(db) == 1) {
            execute(db, R"sql(
                CREATE TABLE dataset_model (
                    dataset_id INTEGER PRIMARY KEY REFERENCES dataset(id) ON DELETE CASCADE,
                    source_attributes BLOB NOT NULL, record_count INTEGER NOT NULL
                );
                CREATE TABLE dataset_record (
                    dataset_id INTEGER NOT NULL REFERENCES dataset_model(dataset_id) ON DELETE CASCADE,
                    ordinal INTEGER NOT NULL, record_kind INTEGER NOT NULL CHECK (record_kind IN (0, 1, 2)),
                    source_id TEXT NOT NULL, source_type TEXT NOT NULL, type TEXT NOT NULL, conversion TEXT NOT NULL,
                    feature_id INTEGER REFERENCES feature(id) ON DELETE CASCADE,
                    geometry BLOB, payload BLOB NOT NULL,
                    PRIMARY KEY (dataset_id, ordinal)
                ) WITHOUT ROWID;
                CREATE INDEX dataset_record_identity ON dataset_record (dataset_id, record_kind, source_id, source_type);
                CREATE INDEX dataset_record_feature ON dataset_record (feature_id) WHERE feature_id IS NOT NULL;
                CREATE TABLE dataset_link (
                    dataset_id INTEGER NOT NULL, record_ordinal INTEGER NOT NULL, ordinal INTEGER NOT NULL,
                    target_kind INTEGER NOT NULL CHECK (target_kind IN (0, 1, 2)), target_layer TEXT NOT NULL,
                    target_id TEXT NOT NULL, association TEXT NOT NULL, role TEXT NOT NULL,
                    PRIMARY KEY (dataset_id, record_ordinal, ordinal),
                    FOREIGN KEY (dataset_id, record_ordinal) REFERENCES dataset_record(dataset_id, ordinal)
                        ON DELETE CASCADE
                ) WITHOUT ROWID;
                CREATE INDEX dataset_link_target ON dataset_link (dataset_id, target_kind, target_id, target_layer);
                PRAGMA user_version = 2;
            )sql");
        }
        if (readSchemaVersion(db) == 2) {
            execute(db, R"sql(
                CREATE TABLE dataset_generation (
                    id INTEGER PRIMARY KEY, source TEXT NOT NULL, member TEXT NOT NULL, fingerprint TEXT NOT NULL,
                    cell TEXT NOT NULL, standard TEXT NOT NULL, edition TEXT NOT NULL, update_number TEXT NOT NULL,
                    producer TEXT NOT NULL, horizontal_crs TEXT NOT NULL, depth_units TEXT NOT NULL,
                    elevation_units TEXT NOT NULL, depth_datum TEXT NOT NULL, elevation_datum TEXT NOT NULL,
                    compilation_scale INTEGER NOT NULL, usage_band INTEGER NOT NULL, source_attributes TEXT NOT NULL,
                    managed INTEGER NOT NULL DEFAULT 0, UNIQUE (source, member, fingerprint)
                );
                INSERT INTO dataset_generation SELECT d.*, 0 FROM dataset d;
                DROP TABLE dataset;
                ALTER TABLE dataset_generation RENAME TO dataset;
                CREATE TABLE generation_inventory_path (path TEXT NOT NULL);
                PRAGMA user_version = 3;
            )sql");
        }
        if (readSchemaVersion(db) == 3) {
            execute(db, R"sql(
                CREATE TABLE feature_v4 (
                    id INTEGER PRIMARY KEY, dataset_id INTEGER NOT NULL REFERENCES dataset(id) ON DELETE CASCADE,
                    source_id TEXT NOT NULL, type TEXT NOT NULL, source_type TEXT NOT NULL, name TEXT NOT NULL,
                    attributes TEXT NOT NULL, source_attributes TEXT NOT NULL, geometry BLOB,
                    scale_minimum REAL NOT NULL, scale_maximum REAL NOT NULL,
                    west REAL, south REAL, east REAL, north REAL
                );
                INSERT INTO feature_v4 SELECT * FROM feature;
                DROP TABLE feature;
                ALTER TABLE feature_v4 RENAME TO feature;
                CREATE INDEX feature_type ON feature (type);
                CREATE INDEX feature_source_type ON feature (source_type);
                CREATE INDEX feature_source_id ON feature (dataset_id, source_id);
                PRAGMA user_version = 4;
            )sql");
            const Statement check(db, "PRAGMA foreign_key_check");
            if (check.row()) throw std::runtime_error("Invalid chart feature references during schema migration");
        }
        if (readSchemaVersion(db) == 4) {
            execute(db, R"sql(
                CREATE INDEX feature_osm_identity ON feature (source_id, dataset_id)
                    WHERE source_id GLOB 'openseamap:*';
                PRAGMA user_version = 5;
            )sql");
        }
        transaction.commit();
    }
    execute(db, "PRAGMA foreign_keys = ON");
    execute(db, "PRAGMA journal_mode = WAL");
    execute(db, "PRAGMA synchronous = FULL");
    return schemaVersion;
}

void setDatasetView(sqlite3* db, bool attached) {
    execute(db, "DROP VIEW IF EXISTS temp.visible_dataset");
    if (!attached) {
        execute(db, "CREATE TEMP VIEW visible_dataset AS SELECT * FROM main.dataset");
        return;
    }
    execute(db, R"sql(
        CREATE TEMP VIEW visible_dataset AS SELECT d.* FROM main.dataset d
        WHERE EXISTS (
            SELECT 1 FROM generation_inventory.head h JOIN generation_inventory.revision r ON h.active = r.id
            WHERE h.collection = 'installed' AND r.source = d.source AND r.member = d.member
              AND r.fingerprint = d.fingerprint
        ) OR (d.managed <> 1 AND NOT EXISTS (
            SELECT 1 FROM generation_inventory.head h JOIN generation_inventory.revision r ON h.active = r.id
            WHERE h.collection = 'installed' AND r.source = d.source AND r.member = d.member
        ) AND (d.member='' OR NOT EXISTS (
            SELECT 1 FROM generation_inventory.catalogue c WHERE c.collection='local-archive:' || d.source
        )))
    )sql");
}

// Take the inventory snapshot first. Every generation referenced by that
// snapshot was durably staged before the head changed, so the later feature
// snapshot can always see its rows.
class ActiveRead {
public:
    ActiveRead(sqlite3* db, bool attached, std::stop_token stop = {}) : db_(db) {
        if (stop.stop_requested()) {
            db_ = nullptr;
            return;
        }
        if (!attached) {
            execute(db_, "BEGIN");
            try {
                const Statement data(db_, "SELECT id FROM main.dataset LIMIT 1");
                static_cast<void>(data.row());
            } catch (...) {
                close();
                throw;
            }
            return;
        }
        const auto lock = std::string(sqlite3_db_filename(db_, "generation_inventory")) + ".read.lock";
        const auto lease = ::open(lock.c_str(), O_RDONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (lease < 0) throw std::system_error(errno, std::generic_category(), "Open inventory snapshot lock");
        try {
            const int mode = LOCK_SH | (stop.stop_possible() ? LOCK_NB : 0);
            while (::flock(lease, mode) != 0) {
                const int failure = errno;
                if (stop.stop_requested()) {
                    ::close(lease);
                    db_ = nullptr;
                    return;
                }
                if (failure == EINTR) continue;
                if (stop.stop_possible() && failure == EWOULDBLOCK) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    continue;
                }
                throw std::system_error(failure, std::generic_category(), "Lock inventory snapshot");
            }
            execute(db_, "BEGIN");
            const Statement head(db_, "SELECT active FROM generation_inventory.head LIMIT 1");
            static_cast<void>(head.row());
            const Statement data(db_, "SELECT id FROM main.dataset LIMIT 1");
            static_cast<void>(data.row());
        } catch (...) {
            ::close(lease);
            close();
            throw;
        }
        ::close(lease);
    }
    ActiveRead(ActiveRead&& other) noexcept : db_(std::exchange(other.db_, nullptr)) {}
    ActiveRead& operator=(ActiveRead&&) = delete;
    ~ActiveRead() { close(); }

    void close() noexcept {
        if (auto* db = std::exchange(db_, nullptr)) sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    }

private:
    sqlite3* db_;
};

void quoted(std::string& result, std::string_view text) {
    constexpr std::string_view hex = "0123456789abcdef";
    result += '"';
    for (unsigned char character : text) {
        if (character == '"' || character == '\\') {
            result += '\\';
        } else if (character < 0x20) {
            result += "\\u00";
            result += hex[character >> 4];
            result += hex[character & 0xf];
            continue;
        }
        result += static_cast<char>(character);
    }
    result += '"';
}

template<class T>
void jsonValue(std::string& result, const T& value) {
    if constexpr (std::is_same_v<T, std::string>) {
        quoted(result, value);
    } else if constexpr (std::is_same_v<T, std::monostate>) {
        result += "null";
    } else if constexpr (std::is_same_v<T, bool>) {
        result += value ? "true" : "false";
    } else if constexpr (std::is_arithmetic_v<T>) {
        char text[64];
        const auto converted = std::to_chars(std::begin(text), std::end(text), value);
        if (std::isfinite(value) && converted.ec == std::errc{}) result.append(text, converted.ptr);
        else result += "null";
    } else {
        result += '[';
        bool comma = false;
        for (const auto& item : value) {
            if (comma) result += ',';
            jsonValue(result, item);
            comma = true;
        }
        result += ']';
    }
}

std::string attributesJson(const std::vector<FeatureAttribute>& attributes) {
    std::string result{"{"};
    for (const auto& attribute : attributes) {
        if (result.size() > 1) result += ',';
        quoted(result, attribute.code);
        result += ':';
        std::visit([&](const auto& value) { jsonValue(result, value); }, attribute.value);
    }
    result += '}';
    return result;
}

using feature_model_codec::Bytes;
using feature_model_codec::ModelReader;
using feature_model_codec::ModelWriter;
using feature_model_codec::decode;
using feature_model_codec::invalidModel;

RecordKind recordKind(sqlite3_int64 value) {
    if (value < 0 || value > static_cast<sqlite3_int64>(RecordKind::spatial)) invalidModel();
    return static_cast<RecordKind>(value);
}

std::string nameOf(const ChartFeature& feature) {
    for (const auto* attributes : {&feature.attributes, &feature.sourceAttributes}) {
        for (const auto& attribute : *attributes) {
            if (attribute.code != "OBJNAM" && attribute.code != "NOBJNM" &&
                attribute.code != "featureName" && attribute.code != "name" &&
                attribute.code != "featureName.name" && attribute.code != "featureName/name" &&
                !attribute.code.starts_with("featureName.name[")) continue;
            if (const auto* name = std::get_if<std::string>(&attribute.value); name && !name->empty()) return *name;
            if (const auto* names = std::get_if<std::vector<std::string>>(&attribute.value);
                names && !names->empty()) return names->front();
        }
    }
    return {};
}

bool validExtent(const FeatureQueryExtent& extent) {
    return extent.west >= -180 && extent.west <= 180 && extent.east >= -180 && extent.east <= 180 &&
           extent.south >= -90 && extent.north <= 90 && extent.south <= extent.north;
}

std::optional<FeatureQueryExtent> extentOf(const ChartFeature& feature) {
    if (!feature.bounds) return std::nullopt;
    const auto& bounds = *feature.bounds;
    const FeatureQueryExtent extent{bounds.minX, bounds.minY, bounds.maxX, bounds.maxY};
    if (!validExtent(extent) || extent.west > extent.east) return std::nullopt;
    return extent;
}

FeatureSearchResult summary(const Statement& result) {
    return {result.text(0), result.text(1), result.text(2), result.text(3), result.text(4), result.text(5),
            result.text(6), result.null(7) ? std::nullopt : std::optional{FeatureQueryExtent{
                result.real(7), result.real(8), result.real(9), result.real(10)}}, result.text(11)};
}

constexpr std::string_view summaries = "d.source, d.member, d.cell, f.source_id, f.type, f.source_type, f.name, "
                                       "f.west, f.south, f.east, f.north, d.fingerprint";
constexpr std::string_view features = " FROM feature f JOIN dataset d ON d.id = f.dataset_id ";

std::string phrase(std::string_view text) {
    std::string result{"\""};
    for (char character : text) {
        if (character == '"') result += '"';
        result += character;
    }
    return result + '"';
}

// Parameters are numbered the same way across optional clauses. SQLite allows
// a numbered parameter to follow an unused position.
std::string matching(const FeatureSearch& query, std::string_view additionalJoin = {}, bool active = true,
                     bool wrappedGeometry = false) {
    std::string result(features);
    if (active) result += " JOIN visible_dataset v ON v.id = d.id";
    result += additionalJoin;
    if (query.extent) result += " JOIN feature_extent e ON e.id = f.id";
    if (!query.text.empty()) result += " JOIN feature_text t ON t.rowid = f.id";
    result += " WHERE 1";
    if (query.extent) {
        result += " AND e.north >= ?1 AND e.south <= ?2";
        result += query.extent->west <= query.extent->east
            ? (wrappedGeometry ? " AND ((e.east >= ?3 AND e.west <= ?4) OR e.east - e.west > 180)"
                               : " AND e.east >= ?3 AND e.west <= ?4")
            : (wrappedGeometry ? " AND (e.east >= ?3 OR e.west <= ?4 OR e.east - e.west > 180)"
                               : " AND (e.east >= ?3 OR e.west <= ?4)");
    }
    if (!query.type.empty()) result += " AND (f.type = ?5 OR f.source_type = ?5)";
    if (!query.text.empty()) result += " AND feature_text MATCH ?6";
    if (active) {
        // Resolve copies of one OSM object across overlapping active extracts.
        // Inspection by dataset and source ID still exposes each copy's provenance.
        result += R"sql( AND (d.standard <> 'OpenSeaMap/OSM' OR NOT (
            f.source_id GLOB 'openseamap:node:*' OR f.source_id GLOB 'openseamap:way:*' OR
            f.source_id GLOB 'openseamap:relation:*') OR NOT EXISTS (
            SELECT 1 FROM feature duplicate JOIN visible_dataset other ON other.id = duplicate.dataset_id
            WHERE duplicate.source_id GLOB 'openseamap:*' AND duplicate.source_id = f.source_id
                AND other.standard = 'OpenSeaMap/OSM' AND other.id <> d.id)sql";
        constexpr std::string_view sourceVersion = "coalesce(CAST(json_extract(f.source_attributes, '$.osmVersion') AS INTEGER), 0)";
        constexpr std::string_view otherVersion = "coalesce(CAST(json_extract(duplicate.source_attributes, '$.osmVersion') AS INTEGER), 0)";
        result += " AND (" + std::string(otherVersion) + " > " + std::string(sourceVersion) +
                  " OR (" + std::string(otherVersion) + " = " + std::string(sourceVersion) + " AND other.id > d.id";
        if (query.extent) {
            result += " AND duplicate.north >= ?1 AND duplicate.south <= ?2";
            result += query.extent->west <= query.extent->east ? " AND duplicate.east >= ?3 AND duplicate.west <= ?4"
                                                               : " AND (duplicate.east >= ?3 OR duplicate.west <= ?4)";
        }
        result += "))))";
    }
    return result;
}

void bindQuery(const Statement& rows, const FeatureSearch& query) {
    if (query.extent) {
        rows.bind(1, query.extent->south);
        rows.bind(2, query.extent->north);
        rows.bind(3, query.extent->west);
        rows.bind(4, query.extent->east);
    }
    if (!query.type.empty()) rows.bind(5, query.type);
    if (!query.text.empty()) rows.bind(6, phrase(query.text));
}

void removeDatasets(sqlite3* db, std::string_view condition, std::string_view source, std::string_view second) {
    const auto selected = "SELECT id FROM dataset WHERE source = ?1 AND " + std::string(condition);
    const auto rows = "SELECT id FROM feature WHERE dataset_id IN (" + selected + ')';
    for (const auto& sql : {"DELETE FROM feature_extent WHERE id IN (" + rows + ')',
                            "DELETE FROM feature_text WHERE rowid IN (" + rows + ')',
                            "DELETE FROM dataset WHERE id IN (" + selected + ')'}) {
        const Statement remove(db, sql);
        remove.bind(1, source);
        remove.bind(2, second);
        remove.run();
    }
}

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Chart feature operation canceled");
}

bool completeGeneration(sqlite3* db, std::string_view source, std::string_view member,
                        std::string_view fingerprint, bool managedOnly = false) {
    // An OpenSeaMap extract outside the old footprint could stage zero records.
    // It could not publish a mesh or an inventory head without geometry, so a
    // retry under expanded coverage can use the same fingerprint.
    const auto query = std::string(R"sql(
        SELECT 1 FROM dataset d JOIN dataset_model m ON m.dataset_id = d.id
        WHERE d.source = ?1 AND d.member = ?2 AND d.fingerprint = ?3
          AND (d.standard <> ?4 OR m.record_count > 0)
    )sql") + (managedOnly ? " AND d.managed <> 0" : "");
    const Statement existing(db, query);
    existing.bind(1, source);
    existing.bind(2, member);
    existing.bind(3, fingerprint);
    existing.bind(4, chartStandardName(EncStandard::openSeaMap));
    return existing.row();
}

// A slightly larger radius for the spherical index envelope covers the
// ellipsoid used by the azimuthal distance query. The final check uses metres.
FeatureQueryExtent searchExtent(double lon, double lat, double metres) {
    const auto radius = std::min(metres * 1.01 / earthRadiusMetres, std::numbers::pi);
    const auto south = std::max(-90.0, lat - radius / radians);
    const auto north = std::min(90.0, lat + radius / radians);
    if (south <= -90 || north >= 90) return {-180, south, 180, north};
    const auto longitude = std::asin(std::clamp(std::sin(radius) / std::cos(lat * radians), 0.0, 1.0)) / radians;
    return {std::remainder(lon - longitude, 360), south, std::remainder(lon + longitude, 360), north};
}

// Holding this row open keeps record and link reads in one SQLite snapshot.
class DatasetSnapshot {
public:
    DatasetSnapshot(sqlite3* db, bool supportsModel, std::string_view source, std::string_view member,
                    std::optional<std::string_view> fingerprint = {})
        : row_(db, std::string(R"sql(
             SELECT d.id, d.fingerprint, d.standard, d.cell, d.edition, d.update_number, d.producer,
                 d.horizontal_crs, d.depth_units, d.elevation_units, d.depth_datum, d.elevation_datum,
                 d.compilation_scale, d.usage_band,
        )sql") + (supportsModel ? "m.record_count, m.source_attributes, length(m.source_attributes) FROM dataset d "
                                    "LEFT JOIN dataset_model m ON m.dataset_id = d.id"
                                  : "NULL, NULL, NULL FROM dataset d") +
             (fingerprint ? "" : " JOIN visible_dataset v ON v.id = d.id") +
             " WHERE d.source = ?1 AND d.member = ?2 AND (?3 IS NULL OR d.fingerprint = ?3)"),
          source_(source), member_(member) {
        row_.bind(1, source);
        row_.bind(2, member);
        if (fingerprint) row_.bind(3, *fingerprint);
        available_ = row_.row();
    }

    bool available() const { return available_; }
    sqlite3_int64 id() const { return row_.integer(0); }
    std::optional<std::size_t> recordCount() const {
        if (!available_ || row_.null(14)) return std::nullopt;
        const auto count = row_.integer(14);
        if (count < 0 || static_cast<std::uint64_t>(count) > std::numeric_limits<std::size_t>::max()) invalidModel();
        return static_cast<std::size_t>(count);
    }
    std::size_t sourceAttributeBytes() const { return static_cast<std::size_t>(row_.integer(16)); }
    DatasetMetadata metadata(bool includeSourceAttributes = true) const {
        const auto name = row_.text(2);
        constexpr std::array standards{EncStandard::s57, EncStandard::s101, EncStandard::openSeaMap};
        const auto standard = std::ranges::find(standards, name, chartStandardName);
        if (standard == standards.end()) invalidModel();
        DatasetMetadata metadata{*standard,
            row_.text(3), row_.text(4), row_.text(5), row_.text(6), row_.text(7), row_.text(8), row_.text(9),
            row_.text(10), row_.text(11), asUnsigned(12), asUnsigned(13), {}};
        if (includeSourceAttributes && !row_.null(15)) {
            const auto payload = row_.blob(15);
            ModelReader reader(payload);
            metadata.sourceAttributes = reader.attributes();
            reader.finish();
        }
        return metadata;
    }
    StoredDatasetMetadata summary(bool includeSourceAttributes = true) const {
        return {{std::string(source_), std::string(member_), row_.text(1)}, metadata(includeSourceAttributes), recordCount()};
    }

private:
    unsigned asUnsigned(int column) const {
        const auto value = row_.integer(column);
        if (value < 0 || value > std::numeric_limits<unsigned>::max()) invalidModel();
        return static_cast<unsigned>(value);
    }

    Statement row_;
    std::string_view source_;
    std::string_view member_;
    bool available_{};
};

constexpr std::string_view recordSelect = R"sql(
    SELECT r.ordinal, r.record_kind, r.source_id, r.source_type, r.type, r.conversion,
        r.payload, coalesce(f.geometry, r.geometry)
    FROM dataset_record r LEFT JOIN feature f ON f.id = r.feature_id WHERE r.dataset_id = ?1
)sql";

ChartFeature readRecord(const Statement& row) {
    ChartFeature record;
    record.kind = recordKind(row.integer(1));
    record.sourceId = row.text(2);
    record.sourceType = row.text(3);
    record.type = row.text(4);
    record.conversion = row.text(5);
    if (!row.null(6)) decode(record, row.blob(6));
    record.geometry = row.blob(7);
    return record;
}

FeatureLink readLink(const Statement& row) {
    return {recordKind(row.integer(2)), row.text(3), row.text(4), row.text(5), row.text(6)};
}

constexpr std::string_view linksSelect = R"sql(
    SELECT record_ordinal, ordinal, target_kind, target_layer, target_id, association, role
    FROM dataset_link WHERE dataset_id = ?1
)sql";

template <class Consume>
void replayRecords(sqlite3* db, const DatasetSnapshot& snapshot, std::size_t count,
                   const Consume& consume, std::stop_token stop = {}, std::optional<RecordKind> kind = {},
                   std::span<const std::string_view> sourceTypes = {},
                   ChartRecordLinks associations = ChartRecordLinks::required, std::stop_token replayStop = {}) {
    const auto checkReplayStop = [&] {
        checkStop(stop);
        checkStop(replayStop);
    };
    checkReplayStop();
    std::string filter = kind ? " AND r.record_kind = ?2" : "";
    const int firstType = kind ? 3 : 2;
    if (!sourceTypes.empty()) {
        if (sourceTypes.size() > static_cast<std::size_t>(sqlite3_limit(db, SQLITE_LIMIT_VARIABLE_NUMBER, -1) - firstType + 1)) {
            throw std::invalid_argument("Too many source record types for feature replay");
        }
        filter += " AND r.source_type IN (";
        for (int i = 0; i < static_cast<int>(sourceTypes.size()); ++i) {
            if (i != 0) filter += ',';
            filter += '?' + std::to_string(firstType + i);
        }
        filter += ')';
    }
    const auto bind = [&](const Statement& statement) {
        statement.bind(1, snapshot.id());
        if (kind) statement.bind(2, static_cast<sqlite3_int64>(*kind));
        for (int i = 0; i < static_cast<int>(sourceTypes.size()); ++i) statement.bind(firstType + i, sourceTypes[i]);
    };
    std::size_t expected = count;
    if (!filter.empty()) {
        // Ordinals are unique in this generation. Their endpoints and total
        // still have to describe the complete sequence during filtered replay.
        const Statement cardinality(db, "SELECT count(*), count(CASE WHEN 1" + filter + R"sql( THEN 1 END),
                coalesce(min(ordinal), 0), coalesce(max(ordinal), -1)
            FROM dataset_record r WHERE dataset_id = ?1
        )sql");
        bind(cardinality);
        const auto total = static_cast<sqlite3_int64>(count);
        if (!cardinality.row() || cardinality.integer(0) != total || cardinality.integer(2) != 0 ||
            cardinality.integer(3) != total - 1) invalidModel();
        expected = static_cast<std::size_t>(cardinality.integer(1));
        checkReplayStop();
    }
    const Statement records(db, std::string(recordSelect) + filter + " ORDER BY r.ordinal");
    bind(records);
    std::optional<Statement> links;
    if (associations == ChartRecordLinks::required) {
        links.emplace(db, std::string(linksSelect) + (!filter.empty() ? R"sql(
            AND EXISTS (SELECT 1 FROM dataset_record r WHERE r.dataset_id = dataset_link.dataset_id
                        AND r.ordinal = dataset_link.record_ordinal
        )sql" + filter + ')' : "") + " ORDER BY record_ordinal, ordinal");
        bind(*links);
    }
    bool hasLink = links && links->row();
    sqlite3_int64 previousOrdinal = -1;
    std::size_t visited = 0;
    while (records.row()) {
        checkReplayStop();
        const auto recordOrdinal = records.integer(0);
        if (visited >= expected || recordOrdinal <= previousOrdinal ||
            static_cast<std::uint64_t>(recordOrdinal) >= count ||
            (filter.empty() && recordOrdinal != static_cast<sqlite3_int64>(visited))) invalidModel();
        auto record = readRecord(records);
        while (hasLink && links->integer(0) == recordOrdinal) {
            checkReplayStop();
            if (links->integer(1) != static_cast<sqlite3_int64>(record.links.size())) invalidModel();
            record.links.push_back(readLink(*links));
            hasLink = links->row();
        }
        if (hasLink && links->integer(0) < recordOrdinal) invalidModel();
        consume(std::move(record), static_cast<std::size_t>(recordOrdinal) + 1);
        previousOrdinal = recordOrdinal;
        ++visited;
    }
    checkReplayStop();
    if (visited != expected || hasLink) invalidModel();
}

std::optional<ChartDataset> loadDataset(sqlite3* db, const DatasetSnapshot& snapshot) {
    const auto count = snapshot.recordCount();
    if (!count) return std::nullopt;
    ChartDataset dataset{snapshot.metadata(), {}};
    replayRecords(db, snapshot, *count, [&](ChartFeature&& record, std::size_t) {
        dataset.features.push_back(std::move(record));
    });
    return dataset;
}

struct RecordLocator {
    LinkResolution resolution{LinkResolution::missing};
    sqlite3_int64 ordinal{};
    std::string sourceType;
};

class RecordLookup {
public:
    RecordLookup(sqlite3* db, sqlite3_int64 datasetId)
        : datasetId_(datasetId), key_(db, R"sql(
            SELECT ordinal, source_type FROM dataset_record
            WHERE dataset_id = ?1 AND record_kind = ?2 AND source_id = ?3 AND (?4 IS NULL OR source_type = ?4)
            LIMIT 2
          )sql"), record_(db, std::string(recordSelect) + " AND r.ordinal = ?2"),
          links_(db, std::string(linksSelect) + " AND record_ordinal = ?2 ORDER BY ordinal") {}

    RecordLocator locate(RecordKind kind, std::string_view id, std::string_view type) const {
        key_.bind(1, datasetId_);
        key_.bind(2, static_cast<sqlite3_int64>(kind));
        key_.bind(3, id);
        if (!type.empty()) key_.bind(4, type);
        RecordLocator result;
        if (key_.row()) {
            result = {LinkResolution::resolved, key_.integer(0), key_.text(1)};
            if (key_.row()) result = {LinkResolution::ambiguous, 0, {}};
        }
        key_.reset();
        return result;
    }

    std::vector<FeatureLink> links(sqlite3_int64 ordinal) const {
        links_.bind(1, datasetId_);
        links_.bind(2, ordinal);
        std::vector<FeatureLink> result;
        while (links_.row()) {
            if (links_.integer(1) != static_cast<sqlite3_int64>(result.size())) invalidModel();
            result.push_back(readLink(links_));
        }
        links_.reset();
        return result;
    }

    ResolvedFeatureLink resolveLink(FeatureLink link) const {
        const auto found = locate(link.kind, link.targetId, link.targetLayer);
        std::optional<ChartRecordKey> target;
        if (found.resolution == LinkResolution::resolved) target = {link.kind, link.targetId, found.sourceType};
        return {std::move(link), found.resolution, std::move(target)};
    }

    std::vector<ResolvedFeatureLink> resolveLinks(sqlite3_int64 ordinal) const {
        auto outgoing = links(ordinal);
        std::vector<ResolvedFeatureLink> result;
        result.reserve(outgoing.size());
        for (auto& link : outgoing) result.push_back(resolveLink(std::move(link)));
        return result;
    }

    ChartFeature record(sqlite3_int64 ordinal, bool includeLinks = true) const {
        record_.bind(1, datasetId_);
        record_.bind(2, ordinal);
        if (!record_.row()) invalidModel();
        auto result = readRecord(record_);
        record_.reset();
        if (includeLinks) result.links = links(ordinal);
        return result;
    }

private:
    sqlite3_int64 datasetId_;
    Statement key_;
    Statement record_;
    Statement links_;
};

std::unique_ptr<OGRGeometry> readGeometry(std::span<const std::uint8_t> geometry) {
    if (geometry.empty()) return {};
    OGRGeometry* raw{};
    const auto error = OGRGeometryFactory::createFromWkb(geometry.data(), nullptr, &raw, geometry.size(), wkbVariantIso);
    if (error != OGRERR_NONE) return {};
    return std::unique_ptr<OGRGeometry>(raw);
}

std::unique_ptr<OGRGeometry> extentGeometry(FeatureQueryExtent extent) {
    if (extent.west == extent.east && extent.south == extent.north) {
        return std::make_unique<OGRPoint>(extent.west, extent.south);
    }
    if (extent.west == extent.east || extent.south == extent.north) {
        auto line = std::make_unique<OGRLineString>();
        line->addPoint(extent.west, extent.south);
        line->addPoint(extent.east, extent.north);
        return line;
    }
    OGRLinearRing ring;
    ring.addPoint(extent.west, extent.south);
    ring.addPoint(extent.east, extent.south);
    ring.addPoint(extent.east, extent.north);
    ring.addPoint(extent.west, extent.north);
    ring.closeRings();
    auto polygon = std::make_unique<OGRPolygon>();
    if (polygon->addRing(&ring) != OGRERR_NONE) throw std::runtime_error("Cannot construct feature search extent");
    return polygon;
}

class GeometryExtent {
public:
    enum class Longitude { wrapped, continuous };

    explicit GeometryExtent(FeatureQueryExtent extent, Longitude longitude = Longitude::wrapped) {
        if (!OGRGeometryFactory::haveGEOS()) throw std::runtime_error("Exact spatial queries require GDAL with GEOS");
        if (longitude == Longitude::continuous) {
            if (extent.west > extent.east) extent.east += 360;
            longitudeReference_ = std::midpoint(extent.west, extent.east);
            first_ = extentGeometry(extent);
            second_ = extentGeometry({extent.west - 360, extent.south, extent.east - 360, extent.north});
            third_ = extentGeometry({extent.west + 360, extent.south, extent.east + 360, extent.north});
            return;
        }
        if (extent.west <= extent.east) {
            first_ = extentGeometry(extent);
        } else {
            first_ = extentGeometry({extent.west, extent.south, 180, extent.north});
            second_ = extentGeometry({-180, extent.south, extent.east, extent.north});
        }
        wrapOptions_.SetNameValue("WRAPDATELINE", "YES");
    }

    std::optional<bool> intersects(std::span<const std::uint8_t> geometry) {
        auto candidate = readGeometry(geometry);
        if (!candidate) return std::nullopt;
        if (candidate->IsEmpty()) return false;
        if (candidate->hasCurveGeometry()) {
            candidate.reset(candidate->getLinearGeometry());
            if (!candidate) return std::nullopt;
        }
        if (longitudeReference_) {
            // Match the partition's shortest-edge unwrapping and adjacent world copies.
            const auto aligned = unwrapSpatialGeometry(*candidate, *longitudeReference_);
            if (!aligned) return std::nullopt;
            return first_->Intersects(aligned.get()) || second_->Intersects(aligned.get()) ||
                third_->Intersects(aligned.get());
        }
        OGREnvelope bounds;
        candidate->getEnvelope(&bounds);
        if (bounds.MinX < -170 && bounds.MaxX > 170) {
            auto wrapped = std::unique_ptr<OGRGeometry>(
                OGRGeometryFactory::transformWithOptions(candidate.get(), nullptr, wrapOptions_.List(), wrapCache_));
            if (wrapped) candidate = std::move(wrapped);
        }
        return first_->Intersects(candidate.get()) || (second_ && second_->Intersects(candidate.get()));
    }

private:
    std::optional<double> longitudeReference_;
    std::unique_ptr<OGRGeometry> first_;
    std::unique_ptr<OGRGeometry> second_;
    std::unique_ptr<OGRGeometry> third_;
    CPLStringList wrapOptions_;
    OGRGeometryFactory::TransformWithOptionsCache wrapCache_;
};

} // namespace

struct FeatureStore::Impl {
    const std::uint64_t connectionId = [] {
        static std::atomic<std::uint64_t> next{};
        return ++next;
    }();
    std::shared_ptr<ResourceManager> resources;
    std::size_t pageCacheKiB;
    ResourceReservation pageCache, inventoryCache;
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database{nullptr, sqlite3_close};
    mutable std::mutex mutex;
    mutable int version{};
    std::filesystem::path inventoryPath;
    bool attached{};

    Impl(const std::filesystem::path& path, Mode mode, const Options& options, bool exactVersionsOnly = false)
        : resources(options.resources), pageCacheKiB(options.pageCacheKiB) {
        if (options.pageCacheKiB == 0 || options.pageCacheKiB > std::numeric_limits<int>::max() ||
            options.pageCacheKiB > std::numeric_limits<std::size_t>::max() / 1024) {
            throw std::invalid_argument("SQLite page cache must be a positive number of KiB");
        }
        if (resources) {
            auto charge = resources->tryReserve(ResourceKind::featureIndex, options.pageCacheKiB * 1024);
            if (!charge) throw ResourcePressure("Chart feature SQLite page cache");
            pageCache = std::move(*charge);
        }
        sqlite3* handle{};
        const int flags = mode == Mode::readOnly ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
        // Public operations serialize this connection with mutex. Record replays
        // open an independent connection owned by their calling thread.
        const auto opened = sqlite3_open_v2(path.c_str(), &handle, flags | SQLITE_OPEN_NOMUTEX, nullptr);
        database.reset(handle);
        if (!database) throw std::runtime_error("Could not allocate chart feature database");
        if (opened != SQLITE_OK) databaseError(handle, "Open chart feature database");
        sqlite3_busy_timeout(handle, 2000);
        version = initialize(handle, mode);
        execute(handle, ("PRAGMA cache_size = -" + std::to_string(options.pageCacheKiB)).c_str());
        execute(handle, "PRAGMA temp_store = FILE");
        if (exactVersionsOnly) return;
        if (version >= 3) {
            const Statement path(handle, "SELECT path FROM generation_inventory_path");
            if (path.row()) inventoryPath = path.text(0);
        }
        if (inventoryPath.empty()) setDatasetView(handle, false);
        else attachInventory();
    }

    void attachInventory() {
        if (resources) {
            auto charge = resources->tryReserve(ResourceKind::featureIndex, 256 * 1024);
            if (!charge) throw ResourcePressure("Attached generation inventory SQLite page cache");
            inventoryCache = std::move(*charge);
        }
        auto* db = database.get();
        if (!std::filesystem::is_regular_file(inventoryPath)) {
            throw std::runtime_error("Chart generation inventory is unavailable: " + inventoryPath.string());
        }
        const Statement attach(db, "ATTACH DATABASE ?1 AS generation_inventory");
        attach.bind(1, inventoryPath.string());
        attach.run();
        execute(db, "PRAGMA generation_inventory.cache_size=-256");
        setDatasetView(db, true);
        attached = true;
    }

    // Keep the feature snapshot that established that there was no binding.
    // Otherwise a writer could bind and stage rows between this check and
    // the lookup through the standalone view.
    ActiveRead beginVisibleRead(std::stop_token stop = {}) {
        auto* db = database.get();
        ActiveRead read(db, attached, stop);
        if (attached || stop.stop_requested()) return read;
        if (version < 3) version = readSchemaVersion(db);
        if (version < 3) return read;
        {
            const Statement path(db, "SELECT path FROM generation_inventory_path");
            if (!path.row()) return read;
            inventoryPath = path.text(0);
        }
        read.close();
        attachInventory();
        return ActiveRead(db, true, stop);
    }

    // Called with mutex held. A read-only v1 connection can outlive migration
    // and should see new models after the writing connection commits.
    bool supportsModel() const {
        if (version == 1) version = readSchemaVersion(database.get());
        return version >= 2;
    }
};

FeatureStore::FeatureStore(const std::filesystem::path& database, Mode mode)
    : FeatureStore(database, mode, Options{}) {}

FeatureStore::FeatureStore(const std::filesystem::path& database, Mode mode, Options options)
    : impl_(std::make_unique<Impl>(database, mode, options)) {}

FeatureStore::~FeatureStore() = default;

bool FeatureStore::contains(std::string_view source, std::string_view member, std::string_view fingerprint) const {
    const std::lock_guard lock(impl_->mutex);
    return impl_->supportsModel() && completeGeneration(impl_->database.get(), source, member, fingerprint);
}

bool FeatureStore::containsManaged(const DatasetVersionRef& version) const {
    const std::lock_guard lock(impl_->mutex);
    return impl_->version >= 3 &&
        completeGeneration(impl_->database.get(), version.source, version.member, version.fingerprint, true);
}

void FeatureStore::replace(std::string_view source, std::string_view member, std::string_view fingerprint,
                           const ChartDataset& dataset, std::stop_token stop) {
    write({std::string(source), std::string(member), std::string(fingerprint)}, chartRecords(dataset), false, stop);
}

void FeatureStore::bindInventory(const std::filesystem::path& inventory) {
    const std::lock_guard lock(impl_->mutex);
    const auto path = std::filesystem::canonical(inventory);
    if (impl_->attached) {
        if (impl_->inventoryPath != path) {
            throw std::runtime_error("Chart feature database already belongs to a different generation inventory");
        }
        return;
    }
    auto* db = impl_->database.get();
    {
        Transaction transaction(db);
        const Statement stored(db, "SELECT path FROM generation_inventory_path");
        if (stored.row()) {
            if (stored.text(0) != path.string()) throw std::runtime_error("Chart feature inventory changed");
        } else {
            const Statement bind(db, "INSERT INTO generation_inventory_path VALUES (?1)");
            bind.bind(1, path.string());
            bind.run();
        }
        transaction.commit();
    }
    impl_->inventoryPath = path;
    impl_->attachInventory();
}

void FeatureStore::stage(const DatasetVersionRef& version, const ChartDataset& dataset, std::stop_token stop) {
    stage(version, chartRecords(dataset), stop);
}

FeatureStore::StageResult FeatureStore::stage(const DatasetVersionRef& version, const ChartRecordSource& source,
                                             std::stop_token stop) {
    return write(version, source, true, stop);
}

FeatureStore::StageResult FeatureStore::write(const DatasetVersionRef& version, const ChartRecordSource& records,
                                             bool managed, std::stop_token stop) {
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    if (managed && !impl_->attached) throw std::logic_error("Bind a generation inventory before staging charts");
    const auto& [source, member, fingerprint] = version;
    auto* db = impl_->database.get();
    Transaction transaction(db, false);
    // Start the main WAL write before reading completeness. BEGIN IMMEDIATE
    // would also reserve a writer on the attached inventory during indexing.
    execute(db, "UPDATE main.dataset SET managed=managed WHERE 0");
    if (completeGeneration(db, source, member, fingerprint)) {
        if (managed) {
            // Adopt exact legacy rows without hiding previously visible data
            // while the first inventory head is being prepared.
            const Statement adopt(db, "UPDATE dataset SET managed=2 WHERE managed=0 AND "
                                      "source=?1 AND member=?2 AND fingerprint=?3");
            adopt.bind(1, source);
            adopt.bind(2, member);
            adopt.bind(3, fingerprint);
            adopt.run();
            checkStop(stop);
            transaction.commit();
        }
        return StageResult::retained;
    }
    if (!managed) {
        if (impl_->attached) throw std::logic_error("Direct replacement is unavailable for a generation-managed index");
        removeDatasets(db, "member = ?2 AND managed=0", source, member);
    } else {
        const Statement incomplete(db, "DELETE FROM feature_extent WHERE id IN (SELECT f.id FROM feature f "
            "JOIN dataset d ON d.id=f.dataset_id WHERE d.source=?1 AND d.member=?2 AND d.fingerprint=?3)");
        const Statement incompleteText(db, "DELETE FROM feature_text WHERE rowid IN (SELECT f.id FROM feature f "
            "JOIN dataset d ON d.id=f.dataset_id WHERE d.source=?1 AND d.member=?2 AND d.fingerprint=?3)");
        const Statement incompleteDataset(db, "DELETE FROM dataset WHERE source=?1 AND member=?2 AND fingerprint=?3");
        for (const auto* remove : {&incomplete, &incompleteText, &incompleteDataset}) {
            remove->bind(1, source);
            remove->bind(2, member);
            remove->bind(3, fingerprint);
            remove->run();
        }
    }
    const Statement insertDataset(db, R"sql(
        INSERT INTO dataset (source, member, fingerprint, cell, standard, edition, update_number, producer,
            horizontal_crs, depth_units, elevation_units, depth_datum, elevation_datum, compilation_scale,
            usage_band, source_attributes, managed)
        VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17)
    )sql");
    const auto& meta = records.metadata;
    insertDataset.bind(1, source);
    insertDataset.bind(2, member);
    insertDataset.bind(3, fingerprint);
    insertDataset.bind(4, meta.cell);
    insertDataset.bind(5, chartStandardName(meta.standard));
    insertDataset.bind(6, meta.edition);
    insertDataset.bind(7, meta.update);
    insertDataset.bind(8, meta.producer);
    insertDataset.bind(9, meta.horizontalCrs);
    insertDataset.bind(10, meta.depthUnits);
    insertDataset.bind(11, meta.elevationUnits);
    insertDataset.bind(12, meta.depthDatum);
    insertDataset.bind(13, meta.elevationDatum);
    insertDataset.bind(14, static_cast<sqlite3_int64>(meta.compilationScale));
    insertDataset.bind(15, static_cast<sqlite3_int64>(meta.usageBand));
    insertDataset.bind(16, attributesJson(meta.sourceAttributes));
    insertDataset.bind(17, static_cast<sqlite3_int64>(managed));
    insertDataset.run();
    const auto datasetId = sqlite3_last_insert_rowid(db);
    ModelWriter metadata;
    metadata.attributes(meta.sourceAttributes);
    const Statement insertModel(db, "INSERT INTO dataset_model VALUES (?1, ?2, 0)");
    insertModel.bind(1, datasetId);
    insertModel.bind(2, std::move(metadata).take());
    insertModel.run();
    const Statement insertRecord(db, R"sql(
        INSERT INTO dataset_record (dataset_id, ordinal, record_kind, source_id, source_type, type, conversion,
            feature_id, geometry, payload) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10)
    )sql");
    const Statement insertLink(db, R"sql(
        INSERT INTO dataset_link (dataset_id, record_ordinal, ordinal, target_kind, target_layer, target_id,
            association, role) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)
    )sql");
    const Statement insertFeature(db, R"sql(
        INSERT INTO feature (dataset_id, source_id, type, source_type, name, attributes, source_attributes,
            geometry, scale_minimum, scale_maximum, west, south, east, north)
        VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14)
    )sql");
    const Statement insertExtent(db, "INSERT INTO feature_extent VALUES (?1, ?2, ?3, ?4, ?5)");
    const Statement insertText(db, "INSERT INTO feature_text(rowid, type, source_type, name, attributes) "
                                   "VALUES (?1, ?2, ?3, ?4, ?5)");
    ModelWriter recordPayload;
    const auto indexFeature = [&](const ChartFeature& feature) {
        const auto name = nameOf(feature);
        const auto attributes = attributesJson(feature.attributes);
        const auto sourceAttributes = attributesJson(feature.sourceAttributes);
        const auto extent = extentOf(feature);
        insertFeature.bind(1, datasetId);
        insertFeature.bind(2, feature.sourceId);
        insertFeature.bind(3, feature.type);
        insertFeature.bind(4, feature.sourceType);
        insertFeature.bind(5, name);
        insertFeature.bind(6, attributes);
        insertFeature.bind(7, sourceAttributes);
        insertFeature.bind(8, feature.geometry);
        insertFeature.bind(9, std::isfinite(feature.scaleMinimum) ? feature.scaleMinimum : 0.);
        insertFeature.bind(10, std::isfinite(feature.scaleMaximum) ? feature.scaleMaximum : 0.);
        if (extent) {
            insertFeature.bind(11, extent->west);
            insertFeature.bind(12, extent->south);
            insertFeature.bind(13, extent->east);
            insertFeature.bind(14, extent->north);
        }
        insertFeature.run();
        const auto id = sqlite3_last_insert_rowid(db);
        if (extent) {
            insertExtent.bind(1, id);
            insertExtent.bind(2, extent->west);
            insertExtent.bind(3, extent->east);
            insertExtent.bind(4, extent->south);
            insertExtent.bind(5, extent->north);
            insertExtent.run();
        }
        insertText.bind(1, id);
        insertText.bind(2, feature.type);
        insertText.bind(3, feature.sourceType);
        insertText.bind(4, name);
        insertText.bind(5, attributes + ' ' + sourceAttributes);
        insertText.run();
        return id;
    };
    sqlite3_int64 ordinal = 0;
    records.replay([&](const ChartFeature& record) {
        checkStop(stop);
        if (ordinal == std::numeric_limits<sqlite3_int64>::max()) invalidModel();
        insertRecord.bind(1, datasetId);
        insertRecord.bind(2, ordinal);
        insertRecord.bind(3, static_cast<sqlite3_int64>(record.kind));
        insertRecord.bind(4, record.sourceId);
        insertRecord.bind(5, record.sourceType);
        insertRecord.bind(6, record.type);
        insertRecord.bind(7, record.conversion);
        if (record.kind == RecordKind::feature) {
            // The searchable row already holds the exact WKB, including Z.
            insertRecord.bind(8, indexFeature(record));
        } else {
            insertRecord.bind(9, record.geometry);
        }
        recordPayload.clear();
        feature_model_codec::writeFeatureModel(recordPayload, record);
        insertRecord.bind(10, recordPayload.data());
        insertRecord.run();
        for (std::size_t linkOrdinal = 0; linkOrdinal < record.links.size(); ++linkOrdinal) {
            checkStop(stop);
            const auto& link = record.links[linkOrdinal];
            insertLink.bind(1, datasetId);
            insertLink.bind(2, ordinal);
            insertLink.bind(3, static_cast<sqlite3_int64>(linkOrdinal));
            insertLink.bind(4, static_cast<sqlite3_int64>(link.kind));
            insertLink.bind(5, link.targetLayer);
            insertLink.bind(6, link.targetId);
            insertLink.bind(7, link.association);
            insertLink.bind(8, link.role);
            insertLink.run();
        }
        ++ordinal;
    });
    checkStop(stop);
    const Statement count(db, "UPDATE dataset_model SET record_count=?2 WHERE dataset_id=?1");
    count.bind(1, datasetId);
    count.bind(2, ordinal);
    count.run();
    transaction.commit();
    return StageResult::written;
}

void FeatureStore::removeOlderMembers(std::string_view source, std::string_view fingerprint) {
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    Transaction transaction(db, false);
    removeDatasets(db, "fingerprint <> ?2 AND managed=0", source, fingerprint);
    transaction.commit();
}

bool FeatureStore::collectRetired(std::string_view fingerprint) {
    const std::lock_guard lock(impl_->mutex);
    if (!impl_->attached) throw std::logic_error("A generation inventory is required to collect indexed charts");
    auto* db = impl_->database.get();
    Transaction transaction(db, false);
    const Statement keep(db, R"sql(
        SELECT 1 FROM generation_inventory.head h JOIN generation_inventory.revision r
        ON r.id=h.active OR r.id=h.previous WHERE h.collection='installed' AND r.fingerprint=?1 LIMIT 1
    )sql");
    keep.bind(1, fingerprint);
    if (keep.row()) return false;
    // An adopted legacy dataset remains a usable fallback until its first
    // managed successor becomes active, even if that preparation is abandoned.
    const std::string selected = R"sql(
        SELECT d.id FROM dataset d WHERE d.fingerprint=?1 AND (d.managed=1 OR (d.managed=2 AND (EXISTS (
            SELECT 1 FROM generation_inventory.head h JOIN generation_inventory.revision r ON h.active=r.id
            WHERE h.collection='installed' AND r.source=d.source AND r.member=d.member
        ) OR (d.member<>'' AND EXISTS (
            SELECT 1 FROM generation_inventory.catalogue c WHERE c.collection='local-archive:' || d.source
        )))))
    )sql";
    const std::string records = "SELECT id FROM feature WHERE dataset_id IN (" + selected + ')';
    for (const auto& sql : {"DELETE FROM feature_extent WHERE id IN (" + records + ')',
                           "DELETE FROM feature_text WHERE rowid IN (" + records + ')',
                           "DELETE FROM dataset WHERE id IN (" + selected + ')'}) {
        const Statement remove(db, sql);
        remove.bind(1, fingerprint);
        remove.run();
    }
    const Statement remaining(db, "SELECT 1 FROM dataset WHERE managed<>0 AND fingerprint=?1 LIMIT 1");
    remaining.bind(1, fingerprint);
    const bool collected = !remaining.row();
    transaction.commit();
    return collected;
}

std::vector<FeatureSearchResult> FeatureStore::search(const FeatureSearch& query) const {
    if (query.extent && !validExtent(*query.extent)) throw std::invalid_argument("Invalid feature search extent");
    const std::lock_guard lock(impl_->mutex);
    const auto active = impl_->beginVisibleRead();
    const auto order = query.text.empty() ? " ORDER BY d.cell, f.source_id, f.id" :
                                          " ORDER BY rank, d.cell, f.source_id, f.id";
    const Statement rows(impl_->database.get(), "SELECT " + std::string(summaries) + matching(query) + order + " LIMIT ?7");
    bindQuery(rows, query);
    rows.bind(7, static_cast<sqlite3_int64>(std::min<std::size_t>(query.limit, std::numeric_limits<sqlite3_int64>::max())));
    std::vector<FeatureSearchResult> result;
    while (rows.row()) result.push_back(summary(rows));
    return result;
}

std::optional<StoredFeature> FeatureStore::feature(std::string_view source, std::string_view member,
                                                   std::string_view sourceId) const {
    const std::lock_guard lock(impl_->mutex);
    const auto active = impl_->beginVisibleRead();
    const Statement row(impl_->database.get(), "SELECT " + std::string(summaries) +
        ", f.attributes, f.source_attributes, f.geometry, f.scale_minimum, f.scale_maximum" + std::string(features) +
        " JOIN visible_dataset v ON v.id=d.id WHERE d.source = ?1 AND d.member = ?2 AND f.source_id = ?3 LIMIT 2");
    row.bind(1, source);
    row.bind(2, member);
    row.bind(3, sourceId);
    if (!row.row()) return std::nullopt;
    StoredFeature result{summary(row), row.text(12), row.text(13), row.blob(14), row.real(15), row.real(16)};
    if (row.row()) return std::nullopt;
    return result;
}

std::optional<ChartDataset> FeatureStore::dataset(std::string_view source, std::string_view member) const {
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const auto active = impl_->beginVisibleRead();
    return loadDataset(db, DatasetSnapshot(db, impl_->supportsModel(), source, member));
}

std::optional<StoredDatasetMetadata> FeatureStore::metadata(std::string_view source, std::string_view member) const {
    const std::lock_guard lock(impl_->mutex);
    const auto active = impl_->beginVisibleRead();
    const DatasetSnapshot snapshot(impl_->database.get(), impl_->supportsModel(), source, member);
    if (!snapshot.available()) return std::nullopt;
    return snapshot.summary();
}

std::optional<StoredDatasetMetadata> FeatureStore::metadata(const DatasetVersionRef& version) const {
    const std::lock_guard lock(impl_->mutex);
    const DatasetSnapshot snapshot(impl_->database.get(), impl_->supportsModel(), version.source, version.member,
                                   version.fingerprint);
    if (!snapshot.available()) return std::nullopt;
    return snapshot.summary();
}

std::optional<ChartDataset> FeatureStore::dataset(const DatasetVersionRef& version) const {
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    return loadDataset(db, DatasetSnapshot(db, impl_->supportsModel(), version.source, version.member,
                                           version.fingerprint));
}

std::optional<ChartRecordSource> FeatureStore::records(const DatasetVersionRef& version, std::stop_token stop,
                                                      std::size_t reservedCacheKiB) const {
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->supportsModel(), version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    const auto* filename = sqlite3_db_filename(db, "main");
    if (!filename || !*filename) throw std::logic_error("Record replay requires a file-backed feature store");
    const Options options = reservedCacheKiB ? Options{std::min(impl_->pageCacheKiB, reservedCacheKiB), {}}
                                             : Options{impl_->pageCacheKiB, impl_->resources};
    const auto replay = [version, stop, path = std::filesystem::path(filename), options](
                            const auto& consume, std::optional<RecordKind> kind = {},
                            std::span<const std::string_view> sourceTypes = {},
                            ChartRecordLinks associations = ChartRecordLinks::required, std::stop_token replayStop = {}) {
        checkStop(stop);
        checkStop(replayStop);
        // Run long record scans on their own bounded read connection. Consumers
        // may stage another generation in the source store during replay.
        const Impl reader(path, Mode::readOnly, options, true);
        const auto db = reader.database.get();
        const DatasetSnapshot snapshot(db, reader.supportsModel(), version.source, version.member, version.fingerprint);
        const auto count = snapshot.recordCount();
        if (!count) throw std::runtime_error("Chart feature records were retired before replay");
        replayRecords(db, snapshot, *count, consume, stop, kind, sourceTypes, associations, replayStop);
    };
    return ChartRecordSource{snapshot.metadata(),
        [replay](const ChartRecordConsumer& consume) {
            replay([&](const ChartFeature& record, std::size_t) { consume(record); });
        },
        [replay](RecordKind kind, const IndexedChartRecordConsumer& consume) { replay(consume, kind); },
        [replay](std::span<const std::string_view> types, ChartRecordLinks associations,
                 const IndexedChartRecordConsumer& consume, std::stop_token replayStop) {
            replay(consume, std::nullopt, types, associations, replayStop);
        }};
}

std::optional<ChartFeature> FeatureStore::record(const DatasetVersionRef& version, const ChartRecordKey& key) const {
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->supportsModel(), version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    const RecordLookup lookup(db, snapshot.id());
    const auto found = lookup.locate(key.kind, key.sourceId, key.sourceType);
    if (found.resolution != LinkResolution::resolved) return std::nullopt;
    return lookup.record(found.ordinal);
}

std::optional<ChartFeature> FeatureStore::metadataRecord(const DatasetVersionRef& version,
    const ChartRecordKey& key, ResourceReservation& workspace, std::stop_token stop) const {
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->supportsModel(), version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    const RecordLookup lookup(db, snapshot.id());
    const auto found = lookup.locate(key.kind, key.sourceId, key.sourceType);
    if (found.resolution != LinkResolution::resolved) return std::nullopt;
    const Statement size(db, R"sql(
        SELECT length(r.payload), coalesce(length(f.geometry), length(r.geometry), 0),
            length(CAST(r.source_id AS BLOB)) + length(CAST(r.source_type AS BLOB)) +
            length(CAST(r.type AS BLOB)) + length(CAST(r.conversion AS BLOB))
        FROM dataset_record r LEFT JOIN feature f ON f.id = r.feature_id
        WHERE r.dataset_id = ?1 AND r.ordinal = ?2
    )sql");
    size.bind(1, snapshot.id());
    size.bind(2, found.ordinal);
    if (!size.row()) return std::nullopt;
    // Includes OGR/GEOS representations of spatial primitives retained while
    // resolving the observation as well as the decoded normalized record.
    const auto bytes = 2048 + 16 * size.integer(0) + 12 * size.integer(1) + 2 * size.integer(2);
    constexpr std::size_t maximum = 1024 * 1024;
    if (bytes < 0 || static_cast<std::uint64_t>(bytes) > maximum ||
        !workspace.tryGrow(static_cast<std::size_t>(bytes))) {
        throw ResourcePressure("Linked chart metadata working memory");
    }
    checkStop(stop);
    return lookup.record(found.ordinal, false);
}

std::optional<ChartFeature> FeatureStore::recordAtOrdinal(const DatasetVersionRef& version, std::size_t ordinal) const {
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->supportsModel(), version.source, version.member, version.fingerprint);
    const auto count = snapshot.recordCount();
    if (!count || ordinal >= *count) return std::nullopt;
    return RecordLookup(db, snapshot.id()).record(static_cast<sqlite3_int64>(ordinal));
}

std::optional<std::vector<ResolvedFeatureLink>> FeatureStore::resolveLinks(const DatasetVersionRef& version,
                                                                          const ChartRecordKey& key) const {
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->supportsModel(), version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    const RecordLookup lookup(db, snapshot.id());
    const auto source = lookup.locate(key.kind, key.sourceId, key.sourceType);
    if (source.resolution != LinkResolution::resolved) return std::nullopt;
    return lookup.resolveLinks(source.ordinal);
}

std::optional<std::vector<ResolvedFeatureLink>> FeatureStore::resolveLinks(const DatasetVersionRef& version,
                                                                          std::size_t ordinal) const {
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->supportsModel(), version.source, version.member, version.fingerprint);
    const auto count = snapshot.recordCount();
    if (!count || ordinal >= *count) return std::nullopt;
    return RecordLookup(db, snapshot.id()).resolveLinks(static_cast<sqlite3_int64>(ordinal));
}

std::optional<StoredInspection> FeatureStore::inspect(const DatasetVersionRef& version,
    std::size_t ordinal, std::optional<std::size_t> firstLink, std::size_t byteBudget, std::stop_token stop,
    InspectionLinkFilter filter, bool includeGeometry) const {
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    struct EndRead {
        sqlite3* db;
        ~EndRead() { sqlite3_progress_handler(db, 0, nullptr, nullptr); }
    } endRead{db};
    sqlite3_progress_handler(db, 256, [](void* data) {
        return static_cast<int>(static_cast<const std::stop_token*>(data)->stop_requested());
    }, &stop);
    const DatasetSnapshot snapshot(db, impl_->supportsModel(), version.source, version.member, version.fingerprint);
    const auto count = snapshot.recordCount();
    if (!count || ordinal >= *count) return std::nullopt;

    StoredInspection result;
    const auto admit = [&](std::size_t bytes, std::size_t factor = 1) {
        if (bytes > (byteBudget - result.bytesUsed) / factor) {
            result.limited = true;
            return false;
        }
        result.bytesUsed += bytes * factor;
        return true;
    };
    // Check SQLite lengths before copying an optional payload out of its
    // row. Include headroom for decoded attributes and GDAL/overlay geometry.
    const Statement size(db, R"sql(
        SELECT length(r.payload), coalesce(length(f.geometry), length(r.geometry), 0),
            length(CAST(r.source_id AS BLOB)) + length(CAST(r.source_type AS BLOB)) +
            length(CAST(r.type AS BLOB)) + length(CAST(r.conversion AS BLOB))
        FROM dataset_record r LEFT JOIN feature f ON f.id = r.feature_id
        WHERE r.dataset_id = ?1 AND r.ordinal = ?2
    )sql");
    const Statement record(db, R"sql(
        SELECT r.ordinal, r.record_kind, r.source_id, r.source_type, r.type, r.conversion,
            CASE WHEN ?3 THEN r.payload END, CASE WHEN ?4 THEN coalesce(f.geometry, r.geometry) END
        FROM dataset_record r LEFT JOIN feature f ON f.id = r.feature_id
        WHERE r.dataset_id = ?1 AND r.ordinal = ?2
    )sql");
    const auto read = [&](sqlite3_int64 identity, bool includeGeometry) -> std::optional<InspectionRecord> {
        checkStop(stop);
        size.bind(1, snapshot.id());
        size.bind(2, identity);
        if (!size.row()) invalidModel();
        const auto payloadBytes = static_cast<std::size_t>(size.integer(0));
        const auto geometryBytes = static_cast<std::size_t>(size.integer(1));
        const auto headerBytes = static_cast<std::size_t>(size.integer(2));
        size.reset();
        if (!admit(sizeof(InspectionRecord) + 128) || !admit(headerBytes, 2)) return std::nullopt;
        const bool attributes = admit(payloadBytes, 16);
        const bool geometry = includeGeometry && admit(geometryBytes, 12);
        record.bind(1, snapshot.id());
        record.bind(2, identity);
        record.bind(3, static_cast<sqlite3_int64>(attributes));
        record.bind(4, static_cast<sqlite3_int64>(geometry));
        if (!record.row()) invalidModel();
        auto feature = readRecord(record);
        record.reset();
        auto name = nameOf(feature);
        return InspectionRecord{std::move(feature), std::move(name), !attributes,
                                includeGeometry && !geometry && geometryBytes > 0};
    };

    if (!firstLink) {
        result.record = read(static_cast<sqlite3_int64>(ordinal), includeGeometry);
        result.datasetAttributesOmitted = !admit(snapshot.sourceAttributeBytes(), 16);
        result.dataset = snapshot.summary(!result.datasetAttributesOmitted);
        return result;
    }

    result.dataset = snapshot.summary(false);
    constexpr std::size_t pageSize = 16;
    if (*firstLink > static_cast<std::size_t>(std::numeric_limits<sqlite3_int64>::max())) return result;
    const RecordLookup lookup(db, snapshot.id());
    const Statement links(db, R"sql(
        SELECT record_ordinal, ordinal, target_kind, target_layer, target_id, association, role,
            length(CAST(target_layer AS BLOB)) + length(CAST(target_id AS BLOB)) +
            length(CAST(association AS BLOB)) + length(CAST(role AS BLOB))
        FROM dataset_link WHERE dataset_id = ?1 AND record_ordinal = ?2 AND ordinal >= ?3
            AND (?5 = 0 OR target_kind IN (1, 2) OR target_layer IN ('M_SREL', 'QualityOfSurvey'))
        ORDER BY ordinal LIMIT ?4
    )sql");
    links.bind(1, snapshot.id());
    links.bind(2, static_cast<sqlite3_int64>(ordinal));
    links.bind(3, static_cast<sqlite3_int64>(*firstLink));
    links.bind(4, static_cast<sqlite3_int64>(pageSize + 1));
    const bool metadata = filter == InspectionLinkFilter::metadata;
    links.bind(5, static_cast<sqlite3_int64>(metadata));
    std::size_t examined{};
    while (links.row()) {
        checkStop(stop);
        if (links.integer(1) < 0) invalidModel();
        if (examined++ == pageSize) {
            result.nextLink = static_cast<std::size_t>(links.integer(1));
            break;
        }
        if (!admit(sizeof(InspectionLink) * 2 + sizeof(std::size_t) * 12) ||
            !admit(static_cast<std::size_t>(links.integer(7)), 2)) continue;
        auto link = readLink(links);
        const auto target = lookup.locate(link.kind, link.targetId, link.targetLayer);
        InspectionLink item{std::move(link), target.resolution, {}, {}};
        if (target.resolution == LinkResolution::resolved) {
            item.targetOrdinal = static_cast<std::size_t>(target.ordinal);
            item.target = read(target.ordinal, metadata && item.link.kind == RecordKind::spatial);
        }
        result.links.push_back(std::move(item));
    }
    return result;
}

std::optional<ChartDataset> FeatureStore::subset(const DatasetVersionRef& version, FeatureQueryExtent extent,
                                                 std::size_t limit, std::stop_token stop) const {
    if (!validExtent(extent)) throw std::invalid_argument("Invalid feature search extent");
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->supportsModel(), version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    ChartDataset result{snapshot.metadata(), {}};
    if (limit == 0) return result;

    GeometryExtent shape(extent);
    std::vector<sqlite3_int64> pending;
    std::unordered_set<sqlite3_int64> selected;
    {
        const FeatureSearch query{{}, {}, extent};
        const Statement candidates(db, "SELECT r.ordinal, f.id" + matching(query,
            " JOIN dataset_record r ON r.feature_id = f.id", false) + " AND d.id = ?7 ORDER BY r.ordinal");
        // Keep the spatial ordering step small even when the matching records
        // have large WKB and only a few exact intersections are requested.
        const Statement geometry(db, "SELECT geometry FROM feature WHERE id = ?1");
        bindQuery(candidates, query);
        candidates.bind(7, snapshot.id());
        while (pending.size() < limit && candidates.row()) {
            checkStop(stop);
            geometry.bind(1, candidates.integer(1));
            if (!geometry.row()) invalidModel();
            const bool matches = shape.intersects(geometry.blob(0)).value_or(false);
            geometry.reset();
            if (matches) {
                const auto ordinal = candidates.integer(0);
                pending.push_back(ordinal);
                selected.insert(ordinal);
            }
        }
    }

    const RecordLookup lookup(db, snapshot.id());
    std::vector<std::pair<sqlite3_int64, ChartFeature>> records;
    for (std::size_t i = 0; i < pending.size(); ++i) {
        checkStop(stop);
        const auto ordinal = pending[i];
        auto record = lookup.record(ordinal);
        for (const auto& link : record.links) {
            checkStop(stop);
            const auto target = lookup.locate(link.kind, link.targetId, link.targetLayer);
            if (target.resolution == LinkResolution::resolved && selected.insert(target.ordinal).second) {
                pending.push_back(target.ordinal);
            }
        }
        records.emplace_back(ordinal, std::move(record));
    }
    std::ranges::sort(records, {}, &std::pair<sqlite3_int64, ChartFeature>::first);
    result.features.reserve(records.size());
    for (auto& [ordinal, record] : records) result.features.push_back(std::move(record));
    return result;
}

bool FeatureStore::visitVersionSpatialRecords(const DatasetVersionRef& version, FeatureQueryExtent extent,
    std::span<const std::string_view> types,
    const std::function<void(std::size_t, const ChartFeature&)>& visitor, std::stop_token stop) const {
    if (!validExtent(extent)) throw std::invalid_argument("Invalid feature search extent");
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    struct ResetProgress {
        sqlite3* db;
        ~ResetProgress() { sqlite3_progress_handler(db, 0, nullptr, nullptr); }
    } progress{db};
    sqlite3_progress_handler(db, 512, [](void* data) -> int {
        return static_cast<const std::stop_token*>(data)->stop_requested();
    }, &stop);

    const DatasetSnapshot snapshot(db, impl_->supportsModel(), version.source, version.member, version.fingerprint);
    const auto count = snapshot.recordCount();
    if (!count) return false;

    // Keep the ordered result to identifiers so SQLite never sorts feature blobs.
    std::string classes;
    if (!types.empty()) {
        std::string parameters;
        for (std::size_t i = 0; i < types.size(); ++i) {
            if (i != 0) parameters += ',';
            parameters += '?' + std::to_string(i + 8);
        }
        classes = " AND (f.type IN (" + parameters + ") OR f.source_type IN (" + parameters + "))";
    }
    const FeatureSearch query{{}, {}, extent};
    // A detailed relief tile usually touches a small fraction of a cell. SQLite's
    // generic join plan walks every feature in the version and probes the R-tree
    // by rowid. Drive the join from spatial hits when that is the smaller scan.
    std::string from;
    if (extent.west <= extent.east && *count >= 256) {
        constexpr auto boxes = R"sql(
            SELECT id FROM feature_extent WHERE north >= ?1 AND south <= ?2 AND east >= ?3 AND west <= ?4
            UNION ALL
            SELECT id FROM feature_extent WHERE north >= ?1 AND south <= ?2 AND east >= 0 AND west <= 0
                AND east - west > 180 AND (east < ?3 OR west > ?4)
        )sql";
        // Every stored box wider than 180 degrees spans Greenwich. Its geometry
        // may wrap across the date line into the tile even if the box misses it.
        // The second scan includes only these additional hits.
        const Statement many(db, std::string(boxes) + " LIMIT 1 OFFSET ?5");
        bindQuery(many, query);
        many.bind(5, static_cast<sqlite3_int64>(std::min<std::size_t>(2048, *count / 8)));
        if (!many.row()) {
            from = " FROM (" + std::string(boxes) + ") e CROSS JOIN feature f ON f.id = e.id"
                   " CROSS JOIN dataset_record r ON r.feature_id = f.id WHERE f.dataset_id = ?7";
        }
    }
    if (from.empty()) {
        from = matching(query, " JOIN dataset_record r ON r.feature_id = f.id", false, true) + " AND d.id = ?7";
    }
    const Statement candidates(db, "SELECT r.ordinal, f.id" + from + classes + " ORDER BY r.ordinal");
    const Statement sizes(db, R"sql(
        SELECT length(f.geometry), length(r.payload), (SELECT coalesce(sum(192 + length(l.target_layer) +
            length(l.target_id) + length(l.association) + length(l.role)), 0) FROM dataset_link l
            WHERE l.dataset_id = r.dataset_id AND l.record_ordinal = r.ordinal)
        FROM feature f JOIN dataset_record r ON r.feature_id = f.id WHERE f.id = ?1
    )sql");
    const Statement geometry(db, "SELECT geometry FROM feature WHERE id = ?1");
    bindQuery(candidates, query);
    candidates.bind(7, snapshot.id());
    for (std::size_t i = 0; i < types.size(); ++i) candidates.bind(static_cast<int>(i + 8), types[i]);
    const RecordLookup lookup(db, snapshot.id());
    GeometryExtent shape(extent, GeometryExtent::Longitude::continuous);
    bool complete = true;
    while (candidates.row()) {
        checkStop(stop);
        const auto ordinal = candidates.integer(0);
        const auto id = candidates.integer(1);
        if (ordinal < 0 || static_cast<std::size_t>(ordinal) >= *count) invalidModel();
        ResourceReservation recordCharge;
        if (impl_->resources) {
            sizes.bind(1, id);
            if (!sizes.row()) invalidModel();
            // Includes decoded geometry for the exact predicate and space for the
            // decoded model and link identifiers retained during the callback.
            const auto bytes = 4096 + 8 * (sizes.integer(0) + sizes.integer(1)) + sizes.integer(2);
            sizes.reset();
            if (bytes < 0 || static_cast<std::uint64_t>(bytes) > std::numeric_limits<std::size_t>::max()) {
                invalidModel();
            }
            auto charge = impl_->resources->tryReserve(ResourceKind::query, static_cast<std::size_t>(bytes));
            if (!charge) throw ResourcePressure("Chart spatial record working memory");
            recordCharge = std::move(*charge);
        }
        geometry.bind(1, id);
        if (!geometry.row()) invalidModel();
        const auto matches = shape.intersects(geometry.bytes(0));
        geometry.reset();
        if (!matches) complete = false;
        else if (*matches) visitor(static_cast<std::size_t>(ordinal), lookup.record(ordinal));
    }
    checkStop(stop);
    return complete;
}

std::vector<NearbyFeature> FeatureStore::nearby(double lon, double lat, double radiusNm,
                                                std::string_view type, std::size_t limit) const {
    if (!(lon >= -180 && lon <= 180 && lat >= -90 && lat <= 90 && radiusNm > 0 &&
          radiusNm <= std::numbers::pi * earthRadiusMetres / metresPerNm)) {
        throw std::invalid_argument("Invalid nearby feature position or radius");
    }
    if (limit == 0) return {};
    OGRSpatialReference wgs84;
    wgs84.SetWellKnownGeogCS("WGS84");
    wgs84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    OGRSpatialReference local(wgs84);
    local.SetAE(lat, lon, 0, 0);
    using Transform = std::unique_ptr<OGRCoordinateTransformation, decltype(&OCTDestroyCoordinateTransformation)>;
    const Transform transform(OGRCreateCoordinateTransformation(&wgs84, &local), OCTDestroyCoordinateTransformation);
    if (!transform) throw std::runtime_error("Cannot create nearby feature projection");

    const std::lock_guard lock(impl_->mutex);
    const auto active = impl_->beginVisibleRead();
    const auto radiusMetres = radiusNm * metresPerNm;
    const FeatureSearch query{{}, std::string(type), searchExtent(lon, lat, radiusMetres)};
    const Statement rows(impl_->database.get(), "SELECT " + std::string(summaries) + ", f.geometry" + matching(query));
    bindQuery(rows, query);
    const OGRPoint origin(0, 0);
    const auto less = [](const NearbyFeature& left, const NearbyFeature& right) {
        return std::tie(left.distanceNm, left.feature.source, left.feature.member, left.feature.sourceId) <
               std::tie(right.distanceNm, right.feature.source, right.feature.member, right.feature.sourceId);
    };
    std::vector<NearbyFeature> nearby;
    while (rows.row()) {
        const auto shape = readGeometry(rows.blob(12));
        if (!shape) continue;
        if (shape->transform(transform.get()) != OGRERR_NONE) continue;
        const auto distance = shape->Distance(&origin);
        if (distance < 0 || !std::isfinite(distance) || distance > radiusMetres) continue;
        NearbyFeature match{summary(rows), distance / metresPerNm};
        if (nearby.size() == limit) {
            if (!less(match, nearby.front())) continue;
            std::pop_heap(nearby.begin(), nearby.end(), less);
            nearby.pop_back();
        }
        nearby.push_back(std::move(match));
        std::push_heap(nearby.begin(), nearby.end(), less);
    }
    std::sort_heap(nearby.begin(), nearby.end(), less);
    return nearby;
}

SpatialCandidateScan FeatureStore::visitSpatialCandidates(FeatureQueryExtent extent, std::string_view type,
    const std::optional<SpatialQueryCursor>& cursor, std::size_t candidateLimit,
    const std::function<void(const IndexedFeature&)>& coverageVisitor,
    const std::function<bool(const IndexedFeature&)>& visitor, std::stop_token stop) const {
    if (!validExtent(extent)) throw std::invalid_argument("Invalid navigation query extent");
    if (candidateLimit == 0) throw std::invalid_argument("A spatial candidate limit must be positive");
    if (stop.stop_requested()) return {.next = {}, .cancelled = true};
    std::array bounds{extent.west, extent.south, extent.east, extent.north};
    for (auto& coordinate : bounds) {
        if (coordinate == 0) coordinate = 0.0; // Both signs of zero describe the same extent.
    }
    Xxh64 hash;
    hash.add(bounds.data(), bounds.size() * sizeof(bounds.front()));
    if (!type.empty()) hash.add(type.data(), type.size());
    const auto scope = hash.value();
    if (cursor && cursor->candidateScope != scope) {
        return {.next = {}, .cursorScopeMismatch = true};
    }
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();

    struct EndRead {
        sqlite3* db;
        ~EndRead() {
            sqlite3_progress_handler(db, 0, nullptr, nullptr);
        }
    } endRead{db};
    sqlite3_progress_handler(db, 512, [](void* data) -> int {
        return static_cast<const std::stop_token*>(data)->stop_requested();
    }, &stop);
    SpatialCandidateScan result;
    try {
        const auto version = [&] {
            return SpatialQueryCursor{impl_->connectionId, scalar(db, "PRAGMA main.data_version"),
                impl_->attached ? scalar(db, "PRAGMA generation_inventory.data_version") : 0,
                sqlite3_total_changes64(db), 0, scope};
        };
        const auto sameCatalogue = [](const SpatialQueryCursor& a, const SpatialQueryCursor& b) {
            return a.connection == b.connection && a.databaseRevision == b.databaseRevision &&
                a.inventoryRevision == b.inventoryRevision && a.writes == b.writes;
        };
        // Compare revisions bracketing the acquisition of both snapshots. A
        // commit between BEGIN's first reads and data_version must not stamp
        // the old inventory rows with a cursor for the new inventory.
        auto before = version();
        std::optional<ActiveRead> read;
        auto state = before;
        for (int attempt = 0; ; ++attempt) {
            read.emplace(impl_->beginVisibleRead(stop));
            if (stop.stop_requested()) return {.next = {}, .cancelled = true};
            state = version();
            if (sameCatalogue(before, state)) break;
            if (cursor || attempt == 1) return {.next = {}, .catalogueChanged = true};
            read.reset();
            before = version();
        }
        if (cursor) {
            if (!sameCatalogue(*cursor, state)) return {.next = {}, .catalogueChanged = true};
            state.after = cursor->after;
        }

        const bool supportsModel = impl_->supportsModel();
        const auto scan = [&](std::string_view selectedType, std::int64_t after, bool coverageOnly, const auto& consume) {
            const FeatureSearch query{{}, std::string(selectedType), extent};
            const auto classes = coverageOnly
                ? " AND (f.source_type = 'M_COVR' OR f.type = 'DataCoverage')" : "";
            const Statement rows(db, "SELECT " + std::string(summaries) +
                ", f.id, f.geometry" + matching(query, {}, true, true) +
                " AND f.id > ?7" + classes + " ORDER BY f.id");
            bindQuery(rows, query);
            rows.bind(7, static_cast<sqlite3_int64>(after));
            std::size_t count{};
            while (rows.row()) {
                if (stop.stop_requested()) {
                    result.cancelled = true;
                    return;
                }
                if (count == candidateLimit) {
                    if (coverageOnly) result.coverageCandidateLimit = true;
                    else {
                        result.candidateLimit = true;
                        result.next = state;
                    }
                    return;
                }
                ++count;
                IndexedFeature candidate{summary(rows), rows.bytes(13), {}};
                candidate.details = [&] {
                    const auto& summary = candidate.summary;
                    const DatasetSnapshot snapshot(db, supportsModel, summary.source, summary.member, summary.fingerprint);
                    if (!snapshot.available()) invalidModel();
                    IndexedFeatureDetails details{snapshot.summary(), {}, {}};
                    if (!snapshot.recordCount()) {
                        details.record.sourceId = summary.sourceId;
                        details.record.type = summary.type;
                        details.record.sourceType = summary.sourceType;
                        details.record.geometry.assign(candidate.geometry.begin(), candidate.geometry.end());
                        return details;
                    }
                    // Source IDs can be shared. Read the exact record belonging
                    // to this spatial index hit through its feature row ID.
                    const Statement recordOrdinal(db,
                        "SELECT ordinal FROM dataset_record WHERE feature_id = ?1 AND dataset_id = ?2 LIMIT 2");
                    recordOrdinal.bind(1, rows.integer(12));
                    recordOrdinal.bind(2, snapshot.id());
                    if (!recordOrdinal.row()) invalidModel();
                    const auto ordinal = recordOrdinal.integer(0);
                    if (recordOrdinal.row()) invalidModel();
                    const RecordLookup lookup(db, snapshot.id());
                    details.record = lookup.record(ordinal);
                    details.links.reserve(details.record.links.size());
                    for (const auto& link : details.record.links) {
                        details.links.push_back(lookup.resolveLink(link));
                    }
                    return details;
                };
                if (!consume(candidate)) {
                    result.next = state;
                    return;
                }
                if (!coverageOnly) state.after = rows.integer(12);
            }
        };
        scan({}, 0, true, [&](const IndexedFeature& candidate) {
            coverageVisitor(candidate);
            return true;
        });
        if (!result.cancelled) scan(type, state.after, false, visitor);
    } catch (const std::runtime_error&) {
        if (!stop.stop_requested()) throw;
        result.cancelled = true;
    }
    if (stop.stop_requested()) result.cancelled = true;
    if (result.cancelled) result.next.reset();
    return result;
}

} // namespace chart
