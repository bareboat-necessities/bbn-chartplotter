/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store.hpp"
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
constexpr int schemaVersion = 3;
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
    // Replacing the dataset table's uniqueness constraint must preserve the
    // row IDs referenced by the model, feature, R-tree and full-text tables.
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
            const Statement check(db, "PRAGMA foreign_key_check");
            if (check.row()) throw std::runtime_error("Invalid chart feature references during generation migration");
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

// Model payloads use little-endian lengths, tagged attribute values and exact
// IEEE floating point bits. The SQL search projection can round bounds and
// omit non-geographic records independently of the retained source model.
using Bytes = std::vector<std::uint8_t>;

enum class AttributeTag : std::uint8_t {
    absent = 0, integer = 1, number = 2, flag = 3, text = 4, integers = 5, numbers = 6, strings = 7,
};

class ModelWriter {
public:
    void byte(std::uint8_t value) { output_.push_back(value); }
    void word(std::uint64_t value) {
        for (unsigned shift = 0; shift < 64; shift += 8) byte(static_cast<std::uint8_t>(value >> shift));
    }
    void number(double value) { word(std::bit_cast<std::uint64_t>(value)); }
    void integer(std::int64_t value) { word(std::bit_cast<std::uint64_t>(value)); }
    void string(std::string_view value) {
        word(value.size());
        output_.insert(output_.end(), value.begin(), value.end());
    }
    template<class T, class Write>
    void list(const std::vector<T>& values, Write write) {
        word(values.size());
        for (const auto& value : values) write(value);
    }
    void attributes(const std::vector<FeatureAttribute>& values) {
        list(values, [&](const FeatureAttribute& item) {
            string(item.code);
            std::visit([&](const auto& value) { attribute(value); }, item.value);
        });
    }
    Bytes take() && { return std::move(output_); }

private:
    void tag(AttributeTag value) { byte(static_cast<std::uint8_t>(value)); }
    void attribute(std::monostate) { tag(AttributeTag::absent); }
    void attribute(std::int64_t value) {
        tag(AttributeTag::integer);
        integer(value);
    }
    void attribute(double value) {
        tag(AttributeTag::number);
        number(value);
    }
    void attribute(bool value) {
        tag(AttributeTag::flag);
        byte(value);
    }
    void attribute(const std::string& value) {
        tag(AttributeTag::text);
        string(value);
    }
    void attribute(const std::vector<std::int64_t>& values) {
        tag(AttributeTag::integers);
        list(values, [&](std::int64_t value) { integer(value); });
    }
    void attribute(const std::vector<double>& values) {
        tag(AttributeTag::numbers);
        list(values, [&](double value) { number(value); });
    }
    void attribute(const std::vector<std::string>& values) {
        tag(AttributeTag::strings);
        list(values, [&](const std::string& value) { string(value); });
    }

    Bytes output_;
};

[[noreturn]] void invalidModel() {
    throw std::runtime_error("Invalid chart dataset model in feature database");
}

RecordKind recordKind(sqlite3_int64 value) {
    if (value < 0 || value > static_cast<sqlite3_int64>(RecordKind::spatial)) invalidModel();
    return static_cast<RecordKind>(value);
}

class ModelReader {
public:
    explicit ModelReader(const Bytes& bytes) : input_(bytes) {}

    std::uint8_t byte() { return take(1).front(); }
    std::uint64_t word() {
        std::uint64_t value{};
        const auto bytes = take(8);
        for (unsigned i = 0; i < bytes.size(); ++i) value |= static_cast<std::uint64_t>(bytes[i]) << (8 * i);
        return value;
    }
    bool flag() {
        const auto value = byte();
        if (value > 1) invalidModel();
        return value != 0;
    }
    double number() { return std::bit_cast<double>(word()); }
    std::int64_t integer() { return std::bit_cast<std::int64_t>(word()); }
    std::string string() {
        const auto bytes = take(word());
        return std::string(bytes.begin(), bytes.end());
    }
    template<class Read>
    auto list(Read read) {
        const auto count = word();
        if (count > input_.size()) invalidModel();
        std::vector<decltype(read())> values;
        for (std::uint64_t i = 0; i < count; ++i) values.push_back(read());
        return values;
    }
    std::vector<FeatureAttribute> attributes() {
        return list([&] { return FeatureAttribute{string(), attribute()}; });
    }
    void finish() const { if (!input_.empty()) invalidModel(); }

private:
    std::span<const std::uint8_t> take(std::uint64_t size) {
        if (size > input_.size()) invalidModel();
        const auto chunk = input_.first(static_cast<std::size_t>(size));
        input_ = input_.subspan(chunk.size());
        return chunk;
    }
    AttributeValue attribute() {
        switch (static_cast<AttributeTag>(byte())) {
            case AttributeTag::absent: return std::monostate{};
            case AttributeTag::integer: return integer();
            case AttributeTag::number: return number();
            case AttributeTag::flag: return flag();
            case AttributeTag::text: return string();
            case AttributeTag::integers: return list([&] { return integer(); });
            case AttributeTag::numbers: return list([&] { return number(); });
            case AttributeTag::strings: return list([&] { return string(); });
            default: invalidModel();
        }
    }

    std::span<const std::uint8_t> input_;
};

Bytes encode(const ChartFeature& feature) {
    ModelWriter writer;
    writer.attributes(feature.attributes);
    writer.attributes(feature.sourceAttributes);
    writer.byte(feature.bounds.has_value());
    if (feature.bounds) {
        writer.number(feature.bounds->minX);
        writer.number(feature.bounds->minY);
        writer.number(feature.bounds->maxX);
        writer.number(feature.bounds->maxY);
    }
    writer.number(feature.scaleMinimum);
    writer.number(feature.scaleMaximum);
    return std::move(writer).take();
}

void decode(ChartFeature& feature, const Bytes& payload) {
    ModelReader reader(payload);
    feature.attributes = reader.attributes();
    feature.sourceAttributes = reader.attributes();
    if (reader.flag()) {
        feature.bounds = FeatureBounds{reader.number(), reader.number(), reader.number(), reader.number()};
    }
    feature.scaleMinimum = reader.number();
    feature.scaleMaximum = reader.number();
    reader.finish();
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
    const auto query = std::string(R"sql(
        SELECT 1 FROM dataset d JOIN dataset_model m ON m.dataset_id = d.id
        WHERE d.source = ?1 AND d.member = ?2 AND d.fingerprint = ?3
    )sql") + (managedOnly ? " AND d.managed <> 0" : "");
    const Statement existing(db, query);
    existing.bind(1, source);
    existing.bind(2, member);
    existing.bind(3, fingerprint);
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
        )sql") + (supportsModel ? "m.record_count, m.source_attributes FROM dataset d "
                                    "LEFT JOIN dataset_model m ON m.dataset_id = d.id"
                                  : "NULL, NULL FROM dataset d") +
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
    DatasetMetadata metadata() const {
        const auto standard = row_.text(2);
        if (standard != "S-57" && standard != "S-101") invalidModel();
        DatasetMetadata metadata{standard == "S-101" ? EncStandard::s101 : EncStandard::s57,
            row_.text(3), row_.text(4), row_.text(5), row_.text(6), row_.text(7), row_.text(8), row_.text(9),
            row_.text(10), row_.text(11), asUnsigned(12), asUnsigned(13), {}};
        if (!row_.null(15)) {
            const auto payload = row_.blob(15);
            ModelReader reader(payload);
            metadata.sourceAttributes = reader.attributes();
            reader.finish();
        }
        return metadata;
    }
    StoredDatasetMetadata summary() const {
        return {{std::string(source_), std::string(member_), row_.text(1)}, metadata(), recordCount()};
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
    decode(record, row.blob(6));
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

std::optional<ChartDataset> loadDataset(sqlite3* db, const DatasetSnapshot& snapshot) {
    const auto count = snapshot.recordCount();
    if (!count) return std::nullopt;
    ChartDataset dataset{snapshot.metadata(), {}};
    const Statement records(db, std::string(recordSelect) + " ORDER BY r.ordinal");
    records.bind(1, snapshot.id());
    while (records.row()) {
        if (records.integer(0) != static_cast<sqlite3_int64>(dataset.features.size())) invalidModel();
        dataset.features.push_back(readRecord(records));
    }
    if (*count != dataset.features.size()) invalidModel();
    const Statement links(db, std::string(linksSelect) + " ORDER BY record_ordinal, ordinal");
    links.bind(1, snapshot.id());
    while (links.row()) {
        const auto ordinal = links.integer(0);
        if (ordinal < 0 || static_cast<std::uint64_t>(ordinal) >= dataset.features.size()) invalidModel();
        auto& recordLinks = dataset.features[static_cast<std::size_t>(ordinal)].links;
        if (links.integer(1) != static_cast<sqlite3_int64>(recordLinks.size())) invalidModel();
        recordLinks.push_back(readLink(links));
    }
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

    ChartFeature record(sqlite3_int64 ordinal) const {
        record_.bind(1, datasetId_);
        record_.bind(2, ordinal);
        if (!record_.row()) invalidModel();
        auto result = readRecord(record_);
        record_.reset();
        result.links = links(ordinal);
        return result;
    }

private:
    sqlite3_int64 datasetId_;
    Statement key_;
    Statement record_;
    Statement links_;
};

std::unique_ptr<OGRGeometry> readGeometry(const Bytes& geometry) {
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
    explicit GeometryExtent(FeatureQueryExtent extent) {
        if (!OGRGeometryFactory::haveGEOS()) throw std::runtime_error("Exact spatial queries require GDAL with GEOS");
        if (extent.west <= extent.east) {
            first_ = extentGeometry(extent);
        } else {
            first_ = extentGeometry({extent.west, extent.south, 180, extent.north});
            second_ = extentGeometry({-180, extent.south, extent.east, extent.north});
        }
        wrapOptions_.SetNameValue("WRAPDATELINE", "YES");
    }

    bool intersects(const Bytes& geometry) {
        auto candidate = readGeometry(geometry);
        if (!candidate || candidate->IsEmpty()) return false;
        if (candidate->hasCurveGeometry()) {
            candidate.reset(candidate->getLinearGeometry());
            if (!candidate) return false;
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
    std::unique_ptr<OGRGeometry> first_;
    std::unique_ptr<OGRGeometry> second_;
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
    ResourceReservation pageCache, inventoryCache;
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database{nullptr, sqlite3_close};
    mutable std::mutex mutex;
    mutable int version{};
    std::filesystem::path inventoryPath;
    bool attached{};

    Impl(const std::filesystem::path& path, Mode mode, const Options& options) : resources(options.resources) {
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
        const auto opened = sqlite3_open_v2(path.c_str(), &handle, flags, nullptr);
        database.reset(handle);
        if (!database) throw std::runtime_error("Could not allocate chart feature database");
        if (opened != SQLITE_OK) databaseError(handle, "Open chart feature database");
        sqlite3_busy_timeout(handle, 2000);
        version = initialize(handle, mode);
        execute(handle, ("PRAGMA cache_size = -" + std::to_string(options.pageCacheKiB)).c_str());
        execute(handle, "PRAGMA temp_store = FILE");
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
    write({std::string(source), std::string(member), std::string(fingerprint)}, dataset, false, stop);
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
    write(version, dataset, true, stop);
}

void FeatureStore::write(const DatasetVersionRef& version, const ChartDataset& dataset, bool managed,
                         std::stop_token stop) {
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
        return;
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
    const auto& meta = dataset.metadata;
    insertDataset.bind(1, source);
    insertDataset.bind(2, member);
    insertDataset.bind(3, fingerprint);
    insertDataset.bind(4, meta.cell);
    insertDataset.bind(5, meta.standard == EncStandard::s101 ? "S-101" : "S-57");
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
    const Statement insertModel(db, "INSERT INTO dataset_model VALUES (?1, ?2, ?3)");
    insertModel.bind(1, datasetId);
    insertModel.bind(2, std::move(metadata).take());
    insertModel.bind(3, static_cast<sqlite3_int64>(dataset.features.size()));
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
    for (std::size_t ordinal = 0; ordinal < dataset.features.size(); ++ordinal) {
        checkStop(stop);
        const auto& record = dataset.features[ordinal];
        insertRecord.bind(1, datasetId);
        insertRecord.bind(2, static_cast<sqlite3_int64>(ordinal));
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
        insertRecord.bind(10, encode(record));
        insertRecord.run();
        for (std::size_t linkOrdinal = 0; linkOrdinal < record.links.size(); ++linkOrdinal) {
            checkStop(stop);
            const auto& link = record.links[linkOrdinal];
            insertLink.bind(1, datasetId);
            insertLink.bind(2, static_cast<sqlite3_int64>(ordinal));
            insertLink.bind(3, static_cast<sqlite3_int64>(linkOrdinal));
            insertLink.bind(4, static_cast<sqlite3_int64>(link.kind));
            insertLink.bind(5, link.targetLayer);
            insertLink.bind(6, link.targetId);
            insertLink.bind(7, link.association);
            insertLink.bind(8, link.role);
            insertLink.run();
        }
    }
    checkStop(stop);
    transaction.commit();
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
        " JOIN visible_dataset v ON v.id=d.id WHERE d.source = ?1 AND d.member = ?2 AND f.source_id = ?3");
    row.bind(1, source);
    row.bind(2, member);
    row.bind(3, sourceId);
    if (!row.row()) return std::nullopt;
    return StoredFeature{summary(row), row.text(12), row.text(13), row.blob(14), row.real(15), row.real(16)};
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
    std::vector<ResolvedFeatureLink> result;
    for (auto& link : lookup.links(source.ordinal)) {
        const auto found = lookup.locate(link.kind, link.targetId, link.targetLayer);
        std::optional<ChartRecordKey> target;
        if (found.resolution == LinkResolution::resolved) target = {link.kind, link.targetId, found.sourceType};
        result.push_back({std::move(link), found.resolution, std::move(target)});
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
            const bool matches = shape.intersects(geometry.blob(0));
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
                    const RecordLookup lookup(db, snapshot.id());
                    const auto loc = lookup.locate(RecordKind::feature, summary.sourceId, summary.sourceType);
                    if (loc.resolution != LinkResolution::resolved) invalidModel();
                    details.record = lookup.record(loc.ordinal);
                    for (const auto& link : details.record.links) {
                        const auto target = lookup.locate(link.kind, link.targetId, link.targetLayer);
                        details.links.push_back({link, target.resolution, target.resolution == LinkResolution::resolved
                            ? std::optional{ChartRecordKey{link.kind, link.targetId, target.sourceType}} : std::nullopt});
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
