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
#include <initializer_list>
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
constexpr int schemaVersion = 7;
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

using feature_model_codec::invalidModel;
using feature_model_codec::View;

// Pack only canonical decimal primitive IDs. The prefix is part of the ID,
// independent of an optional or conflicting target layer.
constexpr auto primitives = [] {
    // The low nibble is a wire ID, independent of declaration order.
    std::array<std::string_view, 10> names{};
    names[0] = "IsolatedNode:";
    names[1] = "ConnectedNode:";
    names[2] = "Edge:";
    names[3] = "Face:";
    names[4] = "Point:";
    names[5] = "Point3D:";
    names[6] = "MultiPoint:";
    names[7] = "MultiPoint3D:";
    names[8] = "Curve:";
    names[9] = "Surface:";
    return names;
}();

std::optional<sqlite3_int64> primitiveId(std::string_view text) {
    for (std::size_t i = 0; i < primitives.size(); ++i) {
        if (!text.starts_with(primitives[i])) continue;
        text.remove_prefix(primitives[i].size());
        if (text.empty() || (text.size() > 1 && text.front() == '0')) break;
        std::uint32_t id{};
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), id);
        if (error != std::errc{} || end != text.data() + text.size()) break;
        return static_cast<sqlite3_int64>(id) * 16 + i;
    }
    return {};
}

// Per serialized SQLite connection. A borrowed statement is absent from
// the pool until the owner releases its snapshot and clears every binding.
class ReadStatements {
public:
    static constexpr std::size_t limit = 96 * 1024;
    ReadStatements() = default;
    ReadStatements(const ReadStatements&) = delete;
    ~ReadStatements() {
        while (count_) sqlite3_finalize(entries_[--count_].statement);
    }
    sqlite3_stmt* take(std::string_view sql) {
        for (std::size_t i = 0; i < count_; ++i) {
            if (sql == sqlite3_sql(entries_[i].statement)) return remove(i);
        }
        return nullptr;
    }
    void release(sqlite3_stmt* item) {
        if (sqlite3_reset(item) != SQLITE_OK || sqlite3_clear_bindings(item) != SQLITE_OK) {
            sqlite3_finalize(item);
            return;
        }
        const auto bytes = static_cast<std::size_t>(sqlite3_stmt_status(item, SQLITE_STMTSTATUS_MEMUSED, 0));
        if (bytes > limit) {
            sqlite3_finalize(item);
            return;
        }
        // A switch from inspection to search can fill the pool. Keep the
        // most recently used queries, never any bindings or open snapshots.
        while (count_ == entries_.size() || bytes > limit - used_) sqlite3_finalize(remove(0));
        entries_[count_++] = {item, bytes};
        used_ += bytes;
    }
private:
    sqlite3_stmt* remove(std::size_t index) {
        const auto item = entries_[index];
        used_ -= item.bytes;
        std::move(entries_.begin() + index + 1, entries_.begin() + count_, entries_.begin() + index);
        --count_;
        return item.statement;
    }
    struct Entry { sqlite3_stmt* statement; std::size_t bytes; };
    std::array<Entry, 10> entries_{};
    std::size_t count_{}, used_{};
};

class Statement {
public:
    Statement(sqlite3* db, const std::string& sql, ReadStatements* pool = nullptr) : db_(db), pool_(pool) {
        if (pool_ && (statement_ = pool_->take(sql))) return;
        if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &statement_, nullptr) != SQLITE_OK) {
            databaseError(db_, "Prepare feature query");
        }
    }
    ~Statement() {
        if (pool_) pool_->release(statement_);
        else sqlite3_finalize(statement_);
    }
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
    void bindSymbol(int index, std::string_view value) const {
        if (const auto id = storage::symbol(value)) bind(index, static_cast<sqlite3_int64>(id));
        else bind(index, value);
    }
    void bindId(int index, RecordKind kind, std::string_view value) const {
        if (kind == RecordKind::spatial) {
            if (const auto id = primitiveId(value)) return bind(index, *id);
        }
        bind(index, value);
    }
    // SQLite normalizes -0 and NaNs. Escape those values to their exact
    // binary representation. Ordinary bounds remain usable as SQL numbers.
    void bindExact(int index, double number) const {
        if (std::isfinite(number) && (number != 0 || !std::signbit(number))) return bind(index, number);
        feature_model_codec::ModelWriter writer;
        writer.number(number);
        bind(index, writer.data());
    }
    double exact(int index) const {
        if (sqlite3_column_type(statement_, index) != SQLITE_BLOB) return real(index);
        feature_model_codec::ModelReader reader(bytes(index));
        const auto result = reader.number();
        reader.finish();
        return result;
    }
    std::string_view literal(int index) const {
        const auto* value = reinterpret_cast<const char*>(sqlite3_column_text(statement_, index));
        if (!value) invalidModel();
        return {value, static_cast<std::size_t>(sqlite3_column_bytes(statement_, index))};
    }
    storage::Symbol symbolId(int index) const {
        const auto id = integer(index);
        if (id <= 0 || id >= storage::firstExtension) invalidModel();
        return static_cast<storage::Symbol>(id);
    }
    std::string_view symbolView(int index) const {
        return sqlite3_column_type(statement_, index) == SQLITE_INTEGER
            ? storage::spelling(symbolId(index)) : literal(index);
    }
    FeatureName name(int index) const {
        return sqlite3_column_type(statement_, index) == SQLITE_INTEGER
            ? storage::sharedName(symbolId(index)) : FeatureName(literal(index));
    }
    std::string symbol(int index) const {
        return std::string(symbolView(index));
    }
    std::string identifier(int index) const {
        if (sqlite3_column_type(statement_, index) != SQLITE_INTEGER) return text(index);
        const auto id = integer(index);
        if (id < 0 || id / 16 > UINT32_MAX || static_cast<std::size_t>(id % 16) >= primitives.size()) invalidModel();
        return std::string(primitives[id % 16]) + std::to_string(id / 16);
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
    ReadStatements* pool_;
    sqlite3_stmt* statement_{};
};

// Sizes read from the cache must be validated before multiplication or
// addition, including the expanded cost of encoded IDs and linked geometry.
std::size_t recordWorkspace(const Statement& row, std::size_t bytes, std::initializer_list<std::size_t> factors) {
    int column = 0;
    for (const auto factor : factors) {
        const auto value = row.integer(column++);
        if (value < 0 || static_cast<std::uint64_t>(value) >
                (std::numeric_limits<std::size_t>::max() - bytes) / factor) invalidModel();
        bytes += static_cast<std::size_t>(value) * factor;
    }
    return bytes;
}

sqlite3_int64 scalar(sqlite3* db, const char* sql) {
    const Statement statement(db, sql);
    return statement.row() ? statement.integer(0) : 0;
}

// The inventory owns publication and rollback independently of the disposable
// chart index. Never let another cache claim an index during a rebuild.
void verifyInventory(sqlite3* db, const std::filesystem::path& expected, bool requireBinding = false) {
    const Statement stored(db, "SELECT path FROM generation_inventory_path");
    if (!stored.row()) {
        if (requireBinding) throw std::runtime_error("Chart feature database has no generation inventory");
        return;
    }
    if (expected.empty() || stored.text(0) != expected.string() || stored.row()) {
        throw std::runtime_error("Chart feature database already belongs to a different generation inventory");
    }
}

void discardIndex(sqlite3* db) {
    // Enumerate top-level objects only. SQLite drops the shadow tables of
    // virtual indexes itself. Keep ownership metadata throughout the reset.
    std::vector<std::string> drop;
    {
        const Statement objects(db, R"sql(
            SELECT 'DROP ' || CASE WHEN type='view' THEN 'VIEW' ELSE 'TABLE' END
                   || ' main."' || replace(name, '"', '""') || '"'
            FROM pragma_table_list WHERE schema='main' AND type IN ('view','table','virtual')
            AND name NOT GLOB 'sqlite_*' AND name <> 'generation_inventory_path'
        )sql");
        while (objects.row()) drop.push_back(objects.text(0));
    }
    for (const auto& sql : drop) execute(db, sql.c_str());
}

void initialize(sqlite3* db, FeatureStore::Mode mode, const std::filesystem::path& inventory) {
    const auto owned = [&] { return scalar(db, "PRAGMA application_id") == applicationId; };
    const auto version = [&] { return scalar(db, "PRAGMA user_version"); };
    if (mode == FeatureStore::Mode::readOnly || mode == FeatureStore::Mode::maintenance) {
        if (!owned() || version() != schemaVersion) throw std::runtime_error("Incompatible chart feature index");
        if (!inventory.empty()) verifyInventory(db, inventory, true);
        if (mode == FeatureStore::Mode::maintenance) {
            execute(db, "PRAGMA foreign_keys = ON");
            execute(db, "PRAGMA synchronous = FULL");
        }
        return;
    }
    // Serialize the ownership check, reset and schema creation with SQLite's
    // writer lock. A crash leaves either the old index or a bound fresh one.
    execute(db, "PRAGMA foreign_keys = OFF");
    bool reset = false;
    {
        Transaction transaction(db);
        if (mode == FeatureStore::Mode::rebuildBound) {
            if (!owned() || version() > schemaVersion) throw std::runtime_error("Incompatible chart feature index");
            verifyInventory(db, inventory, true);
        }
        reset = owned() && version() < schemaVersion;
        if (reset) {
            if (scalar(db, "SELECT count(*) FROM sqlite_schema WHERE type='table' AND name='generation_inventory_path'")) {
                verifyInventory(db, inventory);
            }
            discardIndex(db);
        }
        if (reset || (scalar(db, "PRAGMA application_id") == 0 && version() == 0 &&
                      scalar(db, "SELECT count(*) FROM sqlite_schema") == 0)) {
            // Symbol and identity columns deliberately have no affinity.
            // SQLite distinguishes an integer code from literal text, even
            // for extensions spelled like decimal numbers.
            execute(db, R"sql(
                CREATE TABLE dataset (
                    id INTEGER PRIMARY KEY, source TEXT NOT NULL, member TEXT NOT NULL, fingerprint TEXT NOT NULL,
                    cell TEXT NOT NULL, standard NOT NULL, edition TEXT NOT NULL, update_number TEXT NOT NULL,
                    producer TEXT NOT NULL, horizontal_crs NOT NULL, depth_units NOT NULL, elevation_units NOT NULL,
                    depth_datum NOT NULL, elevation_datum NOT NULL, compilation_scale INTEGER NOT NULL,
                    usage_band INTEGER NOT NULL, source_attributes BLOB NOT NULL, managed INTEGER NOT NULL,
                    attribute_workspace INTEGER NOT NULL, record_count INTEGER NOT NULL DEFAULT 0,
                    extensions BLOB, record_order INTEGER NOT NULL DEFAULT 0, search_digest INTEGER NOT NULL DEFAULT 0,
                    UNIQUE (source, member, fingerprint)
                );
                CREATE TABLE IF NOT EXISTS generation_inventory_path (path TEXT NOT NULL);
                CREATE TABLE dataset_record (
                    id INTEGER PRIMARY KEY, dataset_id INTEGER NOT NULL REFERENCES dataset(id) ON DELETE CASCADE,
                    ordinal INTEGER NOT NULL, record_kind INTEGER NOT NULL CHECK (record_kind IN (0, 1, 2)),
                    source_id NOT NULL, source_type NOT NULL, type NOT NULL, conversion NOT NULL, name TEXT,
                    west REAL, south REAL, east REAL, north REAL, scale_minimum REAL NOT NULL, scale_maximum REAL NOT NULL,
                    workspace INTEGER NOT NULL CHECK (workspace BETWEEN 0 AND 268435456),
                    header_bytes INTEGER NOT NULL, owner INTEGER, payload BLOB, geometry BLOB,
                    CHECK ((owner IS NULL) <> (payload IS NULL)), UNIQUE (dataset_id, ordinal)
                );
                CREATE INDEX dataset_record_identity ON dataset_record (dataset_id, record_kind, source_id);
                CREATE INDEX feature_type ON dataset_record (type) WHERE name IS NOT NULL;
                CREATE INDEX feature_source_type ON dataset_record (source_type) WHERE name IS NOT NULL;
                CREATE TABLE dataset_link (
                    dataset_id INTEGER NOT NULL, record_ordinal INTEGER NOT NULL, ordinal INTEGER NOT NULL,
                    target_kind INTEGER NOT NULL CHECK (target_kind IN (0, 1, 2)), target_layer NOT NULL,
                    target_id NOT NULL, association NOT NULL, role NOT NULL,
                    PRIMARY KEY (dataset_id, record_ordinal, ordinal),
                    FOREIGN KEY (dataset_id, record_ordinal) REFERENCES dataset_record(dataset_id, ordinal)
                        ON DELETE CASCADE
                ) WITHOUT ROWID;
                CREATE VIRTUAL TABLE feature_extent USING rtree(id, west, east, south, north);
                CREATE VIRTUAL TABLE feature_text USING fts5(type, source_type, name, attributes, content='');
            )sql");
            execute(db, ("PRAGMA application_id = " + std::to_string(applicationId)).c_str());
            execute(db, ("PRAGMA user_version = " + std::to_string(schemaVersion)).c_str());
        }
        if (!owned() || version() != schemaVersion) throw std::runtime_error("Unrecognized chart feature database or schema version");
        if (!inventory.empty()) {
            verifyInventory(db, inventory);
            const Statement bind(db, "INSERT INTO generation_inventory_path SELECT ?1 "
                                     "WHERE NOT EXISTS (SELECT 1 FROM generation_inventory_path)");
            bind.bind(1, inventory.string());
            bind.run();
        }
        transaction.commit();
    }
    execute(db, "PRAGMA foreign_keys = ON");
    if (reset) execute(db, "VACUUM");
    execute(db, "PRAGMA journal_mode = WAL");
    execute(db, "PRAGMA synchronous = FULL");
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
        std::visit([&](const auto& value) {
            if constexpr (!std::is_same_v<std::decay_t<decltype(value)>, std::shared_ptr<const SharedField>>) {
                jsonValue(result, value);
            }
        }, attribute.value());
    }
    result += '}';
    return result;
}

using feature_model_codec::Bytes;
using feature_model_codec::ModelReader;
using feature_model_codec::ModelWriter;
using feature_model_codec::Extensions;
using feature_model_codec::ExtensionView;
using feature_model_codec::fieldWorkspace;

void decodeFields(ChartFeature& feature, View bytes, const ExtensionView& extensions, sqlite3_int64 workspace) {
    if (workspace < 0 || static_cast<std::uint64_t>(workspace) > feature_model_codec::maxDecodedBytes) invalidModel();
    ModelReader reader(bytes, &extensions, static_cast<std::size_t>(workspace));
    feature_model_codec::readFields(reader, feature);
    reader.finish();
}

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
            if (const auto* name = std::get_if<std::string>(&attribute.value()); name && !name->empty()) return *name;
            if (const auto* names = std::get_if<std::vector<std::string>>(&attribute.value());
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
    FeatureSearchResult item{result.text(0), result.text(1), result.text(2), result.text(3), result.symbol(4),
        result.symbol(5), result.text(6), {}, result.text(11)};
    if (!result.null(7)) {
        FeatureQueryExtent extent{result.exact(7), result.exact(8), result.exact(9), result.exact(10)};
        if (validExtent(extent) && extent.west <= extent.east) item.extent = extent;
    }
    return item;
}

constexpr std::string_view summaries = "d.source, d.member, d.cell, f.source_id, f.type, f.source_type, f.name, "
                                       "f.west, f.south, f.east, f.north, d.fingerprint";
constexpr std::string_view features = " FROM dataset_record f JOIN dataset d ON d.id = f.dataset_id ";

std::string phrase(std::string_view text) {
    std::string result{"\""};
    for (char character : text) {
        if (character == '"') result += '"';
        result += character;
    }
    return result + '"';
}

// Every stored box wider than 180 degrees spans Greenwich. Its geometry
// may wrap across the date line into the tile even if the box misses it.
// The second scan includes only these additional hits.
constexpr auto localBoxes = R"sql(
    SELECT id FROM feature_extent WHERE north >= ?1 AND south <= ?2 AND east >= ?3 AND west <= ?4
    UNION ALL
    SELECT id FROM feature_extent WHERE north >= ?1 AND south <= ?2 AND east >= 0 AND west <= 0
        AND east - west > 180 AND (east < ?3 OR west > ?4)
)sql";

// Parameters are numbered the same way across optional clauses. SQLite allows
// a numbered parameter to follow an unused position.
std::string matching(const FeatureSearch& query, std::string_view additionalJoin = {}, bool active = true,
                     bool wrappedGeometry = false) {
    // Navigation only. On wider or wrapped windows the second scan can
    // cost more than it saves. See tools/storage/spatial_probes.py.
    const bool local = active && wrappedGeometry && query.extent &&
        query.extent->west <= query.extent->east && query.extent->east <= query.extent->west + 0.02 + 1e-12;
    std::string result = local
        ? " FROM (" + std::string(localBoxes) + ") e CROSS JOIN dataset_record f ON f.id=e.id"
          " JOIN dataset d ON d.id=f.dataset_id "
        : std::string(features);
    result += additionalJoin;
    if (query.extent && !local) result += " JOIN feature_extent e ON e.id = f.id";
    if (!query.text.empty()) result += " JOIN feature_text t ON t.rowid = f.id";
    result += " WHERE f.name IS NOT NULL";
    // Evaluate visibility once per dataset. Unary + disqualifies the
    // dataset_id index here so a small viewport still starts at the R-tree.
    if (active) result += " AND +f.dataset_id IN (SELECT id FROM visible_dataset)";
    if (query.extent && !local) {
        result += " AND e.north >= ?1 AND e.south <= ?2";
        result += query.extent->west <= query.extent->east
            ? (wrappedGeometry ? " AND ((e.east >= ?3 AND e.west <= ?4) OR e.east - e.west > 180)"
                               : " AND e.east >= ?3 AND e.west <= ?4")
            : (wrappedGeometry ? " AND (e.east >= ?3 OR e.west <= ?4 OR e.east - e.west > 180)"
                               : " AND (e.east >= ?3 OR e.west <= ?4)");
    }
    if (!query.type.empty()) {
        // Repeat the partial-index predicate in each OR arm so SQLite
        // can use both class indexes for a type-only lookup.
        result += " AND ((f.type=?5 AND f.name IS NOT NULL) OR (f.source_type=?5 AND f.name IS NOT NULL))";
    }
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
    if (!query.type.empty()) rows.bindSymbol(5, query.type);
    if (!query.text.empty()) rows.bind(6, phrase(query.text));
}

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Chart feature operation canceled");
}

std::string indexText(const ChartFeature& record) {
    auto text = attributesJson(record.attributes);
    text += ' ';
    text += attributesJson(record.sourceAttributes);
    return text;
}

void hashPart(Xxh64& hash, const auto& part) {
    const std::uint64_t bytes = part.size();
    hash.add(&bytes, sizeof(bytes));
    if (bytes) hash.add(part.data(), bytes);
}

// Accumulate exactly the inputs needed to reconstruct the original FTS columns.
// Geometry and links do not participate. The dataset dictionary is hashed once.
void hashSearchRow(Xxh64& hash, sqlite3_int64 id, std::string_view type, std::string_view source,
                   std::string_view name, View payload, sqlite3_int64 workspace) {
    hash.add(&id, sizeof(id));
    hash.add(&workspace, sizeof(workspace));
    hashPart(hash, type);
    hashPart(hash, source);
    hashPart(hash, name);
    hashPart(hash, payload);
}

bool verifySearchRows(const Statement& rows, View extensions, sqlite3_int64 expected, std::stop_token stop) {
    Xxh64 hash;
    while (rows.row()) {
        checkStop(stop);
        try {
            hashSearchRow(hash, rows.integer(0), rows.symbolView(1), rows.symbolView(2), rows.literal(3),
                          rows.bytes(4), rows.integer(5));
        } catch (const std::runtime_error&) {
            return false;
        }
    }
    hashPart(hash, extensions);
    return std::bit_cast<sqlite3_int64>(hash.value()) == expected;
}

// The FTS5 delete command requires the exact original text. Verify each
// generation before issuing deletes. Both passes stream the ordinal index
// in the same write transaction, with no sort or retained field buffers.
void removeDatasets(sqlite3* db, const std::string& selected, std::initializer_list<std::string_view> keys,
                    std::stop_token stop = {}) {
    const auto bind = [&](const Statement& statement) {
        int i = 0;
        for (auto key : keys) statement.bind(++i, key);
    };
    const auto project = [&](bool removing) {
        const Statement datasets(db, "SELECT id, extensions, search_digest FROM dataset" +
                                    (removing ? " WHERE id IN (" + selected + ')' : std::string{}));
        if (removing) bind(datasets);
        const Statement rows(db, R"sql(
            SELECT f.id, f.type, f.source_type, f.name, coalesce(f.payload,p.payload), f.workspace
            FROM dataset_record f LEFT JOIN dataset_record p
                ON p.id=f.owner AND p.dataset_id=f.dataset_id AND p.ordinal=f.ordinal-1
            WHERE f.dataset_id=?1 AND f.name IS NOT NULL ORDER BY f.ordinal
        )sql");
        const Statement change(db, removing
            ? "INSERT INTO feature_text(feature_text,rowid,type,source_type,name,attributes) "
              "VALUES ('delete', ?1, ?2, ?3, ?4, ?5)"
            : "INSERT INTO feature_text(rowid,type,source_type,name,attributes) VALUES (?1, ?2, ?3, ?4, ?5)");
        FeatureVocabulary vocabulary;
        while (datasets.row()) {
            checkStop(stop);
            const auto dictionary = datasets.bytes(1);
            rows.bind(1, datasets.integer(0));
            if (!verifySearchRows(rows, dictionary, datasets.integer(2), stop)) {
                if (removing) return false;
                invalidModel();
            }
            rows.reset();
            rows.bind(1, datasets.integer(0));
            const ExtensionView extensions(dictionary);
            while (rows.row()) {
                checkStop(stop);
                ChartFeature record;
                decodeFields(record, rows.bytes(4), extensions, rows.integer(5));
                change.bind(1, rows.integer(0));
                change.bind(2, rows.symbolView(1));
                change.bind(3, rows.symbolView(2));
                change.bind(4, rows.literal(3));
                change.bind(5, indexText(record));
                change.run();
            }
            rows.reset();
        }
        return true;
    };
    const bool complete = project(true);
    for (const auto& sql : {"DELETE FROM feature_extent WHERE id IN (SELECT id FROM dataset_record "
                            "WHERE name IS NOT NULL AND dataset_id IN (" + selected + "))",
                            "DELETE FROM dataset WHERE id IN (" + selected + ')'}) {
        const Statement remove(db, sql);
        bind(remove);
        remove.run();
    }
    if (!complete) {
        // Contentless FTS has no backing text for its own rebuild command.
        // Reconstruct every surviving document in the caller's transaction.
        checkStop(stop);
        execute(db, "INSERT INTO feature_text(feature_text) VALUES ('delete-all')");
        project(false);
    }
}

std::optional<std::uint64_t> generationOrder(sqlite3* db, std::string_view source, std::string_view member,
                                             std::string_view fingerprint, bool managedOnly = false) {
    const auto query = std::string(R"sql(
        SELECT d.record_order FROM dataset d
        WHERE d.source = ?1 AND d.member = ?2 AND d.fingerprint = ?3
    )sql") + (managedOnly ? " AND d.managed <> 0" : "");
    const Statement existing(db, query);
    existing.bind(1, source);
    existing.bind(2, member);
    existing.bind(3, fingerprint);
    if (!existing.row()) return std::nullopt;
    return std::bit_cast<std::uint64_t>(existing.integer(0));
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
    DatasetSnapshot(sqlite3* db, ReadStatements& statements, std::string_view source, std::string_view member,
                    std::optional<std::string_view> fingerprint = {})
        : statements_(statements), row_(db, std::string(R"sql(
             SELECT d.id, d.fingerprint, d.standard, d.cell, d.edition, d.update_number, d.producer,
                 d.horizontal_crs, d.depth_units, d.elevation_units, d.depth_datum, d.elevation_datum,
                 d.compilation_scale, d.usage_band,
                 d.record_count, d.source_attributes, d.attribute_workspace, d.extensions FROM dataset d
        )sql") +
             (fingerprint ? "" : " JOIN visible_dataset v ON v.id = d.id") +
             " WHERE d.source = ?1 AND d.member = ?2 AND (?3 IS NULL OR d.fingerprint = ?3)", &statements),
          source_(source), member_(member) {
        row_.bind(1, source);
        row_.bind(2, member);
        if (fingerprint) row_.bind(3, *fingerprint);
        available_ = row_.row();
    }

    ReadStatements* statements() const { return &statements_; }
    bool available() const { return available_; }
    sqlite3_int64 id() const { return row_.integer(0); }
    std::optional<std::size_t> recordCount() const {
        if (!available_ || row_.null(14)) return std::nullopt;
        const auto count = row_.integer(14);
        if (count < 0 || static_cast<std::uint64_t>(count) > std::numeric_limits<std::size_t>::max()) invalidModel();
        return static_cast<std::size_t>(count);
    }
    const ExtensionView& extensions() const {
        if (!extensions_) extensions_.emplace(row_.bytes(17));
        return *extensions_;
    }
    std::size_t sourceAttributeBytes() const {
        const auto bytes = row_.integer(16);
        if (bytes < 0 || static_cast<std::uint64_t>(bytes) > feature_model_codec::maxDecodedBytes) invalidModel();
        return static_cast<std::size_t>(bytes);
    }
    DatasetMetadata metadata(bool includeSourceAttributes = true) const {
        const auto standard = row_.symbol(2);
        if (standard != "S-57" && standard != "S-101") invalidModel();
        DatasetMetadata metadata{standard == "S-101" ? EncStandard::s101 : EncStandard::s57,
            row_.text(3), row_.text(4), row_.text(5), row_.text(6), row_.symbol(7), row_.symbol(8), row_.symbol(9),
            row_.symbol(10), row_.symbol(11), asUnsigned(12), asUnsigned(13), {}};
        if (includeSourceAttributes && !row_.null(15)) {
            ModelReader reader(row_.bytes(15), &extensions(), sourceAttributeBytes());
            if (reader.byte() != feature_model_codec::modelVersion) invalidModel();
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

    ReadStatements& statements_;
    Statement row_;
    mutable std::optional<ExtensionView> extensions_;
    std::string_view source_;
    std::string_view member_;
    bool available_{};
};

constexpr std::string_view recordSelect = R"sql(
    SELECT r.ordinal, r.record_kind, r.source_id, r.source_type, r.type, r.conversion,
        coalesce(r.payload,p.payload), r.geometry, r.west, r.south, r.east, r.north,
        r.scale_minimum, r.scale_maximum, r.workspace
    FROM dataset_record r LEFT JOIN dataset_record p
        ON p.id=r.owner AND p.dataset_id=r.dataset_id AND p.ordinal=r.ordinal-1
    WHERE r.dataset_id = ?1
)sql";

ChartFeature readRecord(const Statement& row, const ExtensionView& extensions, bool attributes = true) {
    ChartFeature record;
    record.kind = recordKind(row.integer(1));
    record.sourceId = row.identifier(2);
    record.sourceType = row.name(3);
    record.type = row.name(4);
    record.conversion = row.symbolView(5);
    if (attributes) decodeFields(record, row.bytes(6), extensions, row.integer(14));
    record.geometry = row.blob(7);
    if (!row.null(8)) record.bounds = FeatureBounds{row.exact(8), row.exact(9), row.exact(10), row.exact(11)};
    record.scaleMinimum = row.exact(12);
    record.scaleMaximum = row.exact(13);
    return record;
}

FeatureLink readLink(const Statement& row) {
    return {recordKind(row.integer(2)), row.name(3), row.identifier(4), row.name(5), row.name(6)};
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
    FeatureVocabulary vocabulary;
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
        for (int i = 0; i < static_cast<int>(sourceTypes.size()); ++i) statement.bindSymbol(firstType + i, sourceTypes[i]);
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
    const auto& extensions = snapshot.extensions();
    sqlite3_int64 previousOrdinal = -1;
    std::size_t visited = 0;
    while (records.row()) {
        checkReplayStop();
        const auto recordOrdinal = records.integer(0);
        if (visited >= expected || recordOrdinal <= previousOrdinal ||
            static_cast<std::uint64_t>(recordOrdinal) >= count ||
            (filter.empty() && recordOrdinal != static_cast<sqlite3_int64>(visited))) invalidModel();
        auto record = readRecord(records, extensions);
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
    RecordLookup(sqlite3* db, const DatasetSnapshot& snapshot)
        : extensions_(snapshot.extensions()), datasetId_(snapshot.id()), key_(db, R"sql(
            SELECT ordinal, source_type FROM dataset_record
            WHERE dataset_id = ?1 AND record_kind = ?2 AND source_id = ?3 AND (?4 IS NULL OR source_type = ?4)
            LIMIT 2
          )sql", snapshot.statements()),
          record_(db, std::string(recordSelect) + " AND r.ordinal = ?2", snapshot.statements()),
          links_(db, std::string(linksSelect) + " AND record_ordinal = ?2 ORDER BY ordinal", snapshot.statements()) {}

    RecordLocator locate(RecordKind kind, std::string_view id, std::string_view type) const {
        key_.bind(1, datasetId_);
        key_.bind(2, static_cast<sqlite3_int64>(kind));
        key_.bindId(3, kind, id);
        if (!type.empty()) key_.bindSymbol(4, type);
        RecordLocator result;
        if (key_.row()) {
            result = {LinkResolution::resolved, key_.integer(0), key_.symbol(1)};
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
        FeatureVocabulary vocabulary;
        auto result = readRecord(record_, extensions_);
        record_.reset();
        if (includeLinks) result.links = links(ordinal);
        return result;
    }

private:
    const ExtensionView& extensions_;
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
    mutable ReadStatements statements;
    mutable std::mutex mutex;
    std::filesystem::path inventoryPath;
    bool attached{};

    Impl(const std::filesystem::path& path, Mode mode, const Options& options, bool exactVersionsOnly = false)
        : resources(options.resources), pageCacheKiB(options.pageCacheKiB) {
        // Include a frozen dictionary, retained lookup programs, the writer's
        // bounded extension map and its one previous OSea attribute stream.
        const auto overhead = ReadStatements::limit + Extensions::capacity +
            (mode == Mode::readOnly ? 0 : 192 * 1024);
        if (options.pageCacheKiB == 0 || options.pageCacheKiB > std::numeric_limits<int>::max() ||
            options.pageCacheKiB > (std::numeric_limits<std::size_t>::max() - overhead) / 1024) {
            throw std::invalid_argument("SQLite page cache must be a positive number of KiB");
        }
        if (resources) {
            auto charge = resources->tryReserve(ResourceKind::featureIndex, options.pageCacheKiB * 1024 + overhead);
            if (!charge) throw ResourcePressure("Chart feature SQLite page cache");
            pageCache = std::move(*charge);
        }
        if (mode == Mode::readWrite && path.has_parent_path()) {
            std::filesystem::create_directories(path.parent_path());
        }
        sqlite3* handle{};
        const int flags = mode == Mode::readOnly ? SQLITE_OPEN_READONLY :
            SQLITE_OPEN_READWRITE | (mode == Mode::readWrite ? SQLITE_OPEN_CREATE : 0);
        // Public operations serialize this connection with mutex. Record replays
        // open an independent connection owned by their calling thread.
        const auto opened = sqlite3_open_v2(path.c_str(), &handle, flags | SQLITE_OPEN_NOMUTEX, nullptr);
        database.reset(handle);
        if (!database) throw std::runtime_error("Could not allocate chart feature database");
        if (opened != SQLITE_OK) databaseError(handle, "Open chart feature database " + path.string());
        sqlite3_busy_timeout(handle, 2000);
        // initialize() can replace an obsolete index. Admit the attached
        // inventory before committing that change to a managed writer.
        if (!options.inventory.empty() && (mode == Mode::readWrite || mode == Mode::rebuildBound)) {
            reserveInventoryCache();
        }
        initialize(handle, mode, options.inventory.empty() ? options.inventory : std::filesystem::canonical(options.inventory));
        execute(handle, ("PRAGMA cache_size = -" + std::to_string(options.pageCacheKiB)).c_str());
        execute(handle, "PRAGMA temp_store = FILE");
        if (exactVersionsOnly) return;
        {
            const Statement path(handle, "SELECT path FROM generation_inventory_path");
            if (path.row()) inventoryPath = path.text(0);
        }
        if (inventoryPath.empty()) setDatasetView(handle, false);
        else attachInventory();
    }

    void reserveInventoryCache() {
        if (resources && !inventoryCache.bytes()) {
            auto charge = resources->tryReserve(ResourceKind::featureIndex, 256 * 1024);
            if (!charge) throw ResourcePressure("Attached generation inventory SQLite page cache");
            inventoryCache = std::move(*charge);
        }
    }

    void attachInventory() {
        reserveInventoryCache();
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
        {
            const Statement path(db, "SELECT path FROM generation_inventory_path");
            if (!path.row()) return read;
            inventoryPath = path.text(0);
        }
        read.close();
        attachInventory();
        return ActiveRead(db, true, stop);
    }

};

FeatureStore::FeatureStore(const std::filesystem::path& database, Mode mode)
    : FeatureStore(database, mode, Options{}) {}

FeatureStore::FeatureStore(const std::filesystem::path& database, Mode mode, Options options)
    : impl_(std::make_unique<Impl>(database, mode, options)) {}

FeatureStore::~FeatureStore() = default;

bool FeatureStore::contains(std::string_view source, std::string_view member, std::string_view fingerprint) const {
    const std::lock_guard lock(impl_->mutex);
    return generationOrder(impl_->database.get(), source, member, fingerprint).has_value();
}

bool FeatureStore::containsManaged(const DatasetVersionRef& version) const {
    return managedRecordOrder(version).has_value();
}

std::optional<std::uint64_t> FeatureStore::managedRecordOrder(const DatasetVersionRef& version) const {
    const std::lock_guard lock(impl_->mutex);
    return generationOrder(impl_->database.get(), version.source, version.member, version.fingerprint, true);
}

std::vector<std::uint64_t> FeatureStore::managedRecordOrders(std::string_view fingerprint) const {
    const std::lock_guard lock(impl_->mutex);
    const Statement rows(impl_->database.get(), "SELECT record_order FROM dataset WHERE fingerprint=?1 AND managed<>0");
    rows.bind(1, fingerprint);
    std::vector<std::uint64_t> orders;
    while (rows.row()) orders.push_back(std::bit_cast<std::uint64_t>(rows.integer(0)));
    return orders;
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
    if (generationOrder(db, source, member, fingerprint)) {
        if (managed) {
            // Adopt standalone rows without hiding previously visible data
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
        removeDatasets(db, "SELECT id FROM dataset WHERE source=?1 AND member=?2 AND managed=0", {source, member}, stop);
    }
    const Statement insertDataset(db, R"sql(
        INSERT INTO dataset (source, member, fingerprint, cell, standard, edition, update_number, producer,
            horizontal_crs, depth_units, elevation_units, depth_datum, elevation_datum, compilation_scale,
            usage_band, source_attributes, managed, attribute_workspace)
        VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18)
    )sql");
    const auto& meta = records.metadata;
    insertDataset.bind(1, source);
    insertDataset.bind(2, member);
    insertDataset.bind(3, fingerprint);
    insertDataset.bind(4, meta.cell);
    insertDataset.bindSymbol(5, meta.standard == EncStandard::s101 ? "S-101" : "S-57");
    insertDataset.bind(6, meta.edition);
    insertDataset.bind(7, meta.update);
    insertDataset.bind(8, meta.producer);
    insertDataset.bindSymbol(9, meta.horizontalCrs);
    insertDataset.bindSymbol(10, meta.depthUnits);
    insertDataset.bindSymbol(11, meta.elevationUnits);
    insertDataset.bindSymbol(12, meta.depthDatum);
    insertDataset.bindSymbol(13, meta.elevationDatum);
    insertDataset.bind(14, static_cast<sqlite3_int64>(meta.compilationScale));
    insertDataset.bind(15, static_cast<sqlite3_int64>(meta.usageBand));
    Extensions extensions;
    ModelWriter metadata(&extensions);
    metadata.byte(feature_model_codec::modelVersion);
    metadata.attributes(meta.sourceAttributes);
    insertDataset.bind(16, metadata.data());
    insertDataset.bind(18, static_cast<sqlite3_int64>(fieldWorkspace(meta.sourceAttributes)));
    insertDataset.bind(17, static_cast<sqlite3_int64>(managed));
    insertDataset.run();
    const auto datasetId = sqlite3_last_insert_rowid(db);
    const Statement insertRecord(db, R"sql(
        INSERT INTO dataset_record (dataset_id, ordinal, record_kind, source_id, source_type, type, conversion,
            name, west, south, east, north, scale_minimum, scale_maximum, workspace, header_bytes, owner, payload, geometry)
        VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19)
    )sql");
    const Statement insertLink(db, R"sql(
        INSERT INTO dataset_link (dataset_id, record_ordinal, ordinal, target_kind, target_layer, target_id,
            association, role) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)
    )sql");
    const Statement insertExtent(db, "INSERT INTO feature_extent VALUES (?1, ?2, ?3, ?4, ?5)");
    const Statement insertText(db, "INSERT INTO feature_text(rowid, type, source_type, name, attributes) "
                                   "VALUES (?1, ?2, ?3, ?4, ?5)");
    ModelWriter recordPayload(&extensions);
    // Compute once in the staging pass. Lengths delimit arbitrary source
    // identifiers, and geometry and fields distinguish repeated identifiers.
    Xxh64 order, search;
    const auto addPart = [&](const auto& part) { hashPart(order, part); };
    Bytes previous;
    sqlite3_int64 parentId = 0;
    sqlite3_int64 ordinal = 0;
    records.replay([&](const ChartFeature& record) {
        checkStop(stop);
        if (ordinal == std::numeric_limits<sqlite3_int64>::max()) invalidModel();
        insertRecord.bind(1, datasetId);
        insertRecord.bind(2, ordinal);
        insertRecord.bind(3, static_cast<sqlite3_int64>(record.kind));
        insertRecord.bindId(4, record.kind, record.sourceId);
        insertRecord.bindSymbol(5, record.sourceType);
        insertRecord.bindSymbol(6, record.type);
        insertRecord.bindSymbol(7, record.conversion);

        const bool edge = record.sourceType == "osea:boundary";
        const bool searchable = record.kind == RecordKind::feature && (!edge || record.type == "Coastline");
        const auto name = searchable ? nameOf(record) : std::string{};
        if (searchable) insertRecord.bind(8, name);
        if (record.bounds) {
            insertRecord.bindExact(9, record.bounds->minX);
            insertRecord.bindExact(10, record.bounds->minY);
            insertRecord.bindExact(11, record.bounds->maxX);
            insertRecord.bindExact(12, record.bounds->maxY);
        }
        insertRecord.bindExact(13, record.scaleMinimum);
        insertRecord.bindExact(14, record.scaleMaximum);
        const auto workspace = fieldWorkspace(record.sourceAttributes) + fieldWorkspace(record.attributes);
        insertRecord.bind(15, static_cast<sqlite3_int64>(workspace));
        insertRecord.bind(16, static_cast<sqlite3_int64>(record.sourceId.size() + record.sourceType.text().size() +
            record.type.text().size() + std::string_view(record.conversion).size()));
        recordPayload.clear();
        feature_model_codec::writeFields(recordPayload, record);
        order.add(&record.kind, sizeof(record.kind));
        addPart(record.sourceType.text());
        addPart(record.sourceId);
        addPart(record.type.text());
        addPart(std::string_view(record.conversion));
        addPart(record.geometry);
        addPart(recordPayload.data());
        order.add(&record.scaleMinimum, sizeof(record.scaleMinimum));
        order.add(&record.scaleMaximum, sizeof(record.scaleMaximum));
        const std::uint64_t links = record.links.size();
        order.add(&links, sizeof(links));
        // Only a direct, immediately preceding, self-contained OSea row
        // can own a boundary's fields. Keep geometry and bounds independent.
        if (edge && parentId && previous == recordPayload.data()) insertRecord.bind(17, parentId);
        else insertRecord.bind(18, recordPayload.data());
        insertRecord.bind(19, record.geometry);
        insertRecord.run();
        const auto id = sqlite3_last_insert_rowid(db);
        parentId = 0;
        if (!edge && record.sourceType.starts_with("osea:") && recordPayload.data().size() <= 64 * 1024) {
            previous = recordPayload.data();
            parentId = id;
        }
        if (searchable) {
            if (const auto extent = extentOf(record)) {
                insertExtent.bind(1, id);
                insertExtent.bind(2, extent->west);
                insertExtent.bind(3, extent->east);
                insertExtent.bind(4, extent->south);
                insertExtent.bind(5, extent->north);
                insertExtent.run();
            }
            hashSearchRow(search, id, record.type, record.sourceType, name, recordPayload.data(), workspace);
            insertText.bind(1, id);
            insertText.bind(2, record.type);
            insertText.bind(3, record.sourceType);
            insertText.bind(4, name);
            insertText.bind(5, indexText(record));
            insertText.run();
        }
        for (std::size_t linkOrdinal = 0; linkOrdinal < record.links.size(); ++linkOrdinal) {
            checkStop(stop);
            const auto& link = record.links[linkOrdinal];
            order.add(&link.kind, sizeof(link.kind));
            addPart(link.targetLayer.text());
            addPart(link.targetId);
            addPart(link.association.text());
            addPart(link.role.text());
            insertLink.bind(1, datasetId);
            insertLink.bind(2, ordinal);
            insertLink.bind(3, static_cast<sqlite3_int64>(linkOrdinal));
            insertLink.bind(4, static_cast<sqlite3_int64>(link.kind));
            insertLink.bindSymbol(5, link.targetLayer);
            insertLink.bindId(6, link.kind, link.targetId);
            insertLink.bindSymbol(7, link.association);
            insertLink.bindSymbol(8, link.role);
            insertLink.run();
        }
        ++ordinal;
    });
    checkStop(stop);
    addPart(extensions.data());
    hashPart(search, extensions.data());
    const Statement count(db, "UPDATE dataset SET record_count=?2, extensions=?3, record_order=?4, "
                              "search_digest=?5 WHERE id=?1");
    count.bind(1, datasetId);
    count.bind(2, ordinal);
    count.bind(3, extensions.data());
    count.bind(4, std::bit_cast<sqlite3_int64>(order.value()));
    count.bind(5, std::bit_cast<sqlite3_int64>(search.value()));
    count.run();
    transaction.commit();
    return StageResult::written;
}

void FeatureStore::removeOlderMembers(std::string_view source, std::string_view fingerprint) {
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    Transaction transaction(db, false);
    removeDatasets(db, "SELECT id FROM dataset WHERE source=?1 AND fingerprint<>?2 AND managed=0", {source, fingerprint});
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
    // An adopted standalone dataset remains a usable fallback until its first
    // managed successor becomes active, even if that preparation is abandoned.
    const std::string selected = R"sql(
        SELECT d.id FROM dataset d WHERE d.fingerprint=?1 AND (d.managed=1 OR (d.managed=2 AND (EXISTS (
            SELECT 1 FROM generation_inventory.head h JOIN generation_inventory.revision r ON h.active=r.id
            WHERE h.collection='installed' AND r.source=d.source AND r.member=d.member
        ) OR (d.member<>'' AND EXISTS (
            SELECT 1 FROM generation_inventory.catalogue c WHERE c.collection='local-archive:' || d.source
        )))))
    )sql";
    removeDatasets(db, selected, {fingerprint});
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
    const Statement rows(impl_->database.get(), "SELECT " + std::string(summaries) + matching(query) + order + " LIMIT ?7",
                         &impl_->statements);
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
        ", coalesce(f.payload,p.payload), d.extensions, f.geometry, f.scale_minimum, f.scale_maximum, f.workspace" +
        std::string(features) +
        " LEFT JOIN dataset_record p ON p.id=f.owner AND p.dataset_id=f.dataset_id AND p.ordinal=f.ordinal-1"
        " JOIN visible_dataset v ON v.id=d.id WHERE d.source=?1 AND d.member=?2 AND f.source_id=?3"
        " AND f.record_kind=0 AND f.name IS NOT NULL LIMIT 2");
    row.bind(1, source);
    row.bind(2, member);
    row.bind(3, sourceId);
    if (!row.row()) return std::nullopt;
    ChartFeature model;
    decodeFields(model, row.bytes(12), ExtensionView(row.bytes(13)), row.integer(17));
    StoredFeature result{summary(row), attributesJson(model.attributes), attributesJson(model.sourceAttributes),
                         row.blob(14), row.exact(15), row.exact(16)};
    if (row.row()) return std::nullopt;
    return result;
}

std::optional<ChartDataset> FeatureStore::dataset(std::string_view source, std::string_view member) const {
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const auto active = impl_->beginVisibleRead();
    return loadDataset(db, DatasetSnapshot(db, impl_->statements, source, member));
}

std::optional<StoredDatasetMetadata> FeatureStore::metadata(std::string_view source, std::string_view member) const {
    const std::lock_guard lock(impl_->mutex);
    const auto active = impl_->beginVisibleRead();
    const DatasetSnapshot snapshot(impl_->database.get(), impl_->statements, source, member);
    if (!snapshot.available()) return std::nullopt;
    return snapshot.summary();
}

std::optional<StoredDatasetMetadata> FeatureStore::metadata(const DatasetVersionRef& version) const {
    const std::lock_guard lock(impl_->mutex);
    const DatasetSnapshot snapshot(impl_->database.get(), impl_->statements, version.source, version.member,
                                   version.fingerprint);
    if (!snapshot.available()) return std::nullopt;
    return snapshot.summary();
}

std::optional<ChartDataset> FeatureStore::dataset(const DatasetVersionRef& version) const {
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    return loadDataset(db, DatasetSnapshot(db, impl_->statements, version.source, version.member,
                                           version.fingerprint));
}

std::optional<ChartRecordSource> FeatureStore::records(const DatasetVersionRef& version, std::stop_token stop,
                                                      std::size_t cacheLimitKiB) const {
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    const auto* filename = sqlite3_db_filename(db, "main");
    if (!filename || !*filename) throw std::logic_error("Record replay requires a file-backed feature store");
    const Options options{cacheLimitKiB ? std::min(impl_->pageCacheKiB, cacheLimitKiB) : impl_->pageCacheKiB,
                          impl_->resources};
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
        const DatasetSnapshot snapshot(db, reader.statements, version.source, version.member, version.fingerprint);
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
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    const RecordLookup lookup(db, snapshot);
    const auto found = lookup.locate(key.kind, key.sourceId, key.sourceType);
    if (found.resolution != LinkResolution::resolved) return std::nullopt;
    return lookup.record(found.ordinal);
}

std::optional<ChartFeature> FeatureStore::metadataRecord(const DatasetVersionRef& version,
    const ChartRecordKey& key, ResourceReservation& workspace, std::stop_token stop) const {
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    const RecordLookup lookup(db, snapshot);
    const auto found = lookup.locate(key.kind, key.sourceId, key.sourceType);
    if (found.resolution != LinkResolution::resolved) return std::nullopt;
    const Statement size(db, R"sql(
        SELECT r.workspace, coalesce(length(r.geometry), 0), r.header_bytes
        FROM dataset_record r
        WHERE r.dataset_id = ?1 AND r.ordinal = ?2
    )sql", snapshot.statements());
    size.bind(1, snapshot.id());
    size.bind(2, found.ordinal);
    if (!size.row()) return std::nullopt;
    // Includes OGR/GEOS representations of spatial primitives retained while
    // resolving the observation as well as the decoded normalized record.
    const auto bytes = recordWorkspace(size, 2048, {1, 12, 2});
    constexpr std::size_t maximum = 1024 * 1024;
    if (bytes > maximum || !workspace.tryGrow(bytes)) {
        throw ResourcePressure("Linked chart metadata working memory");
    }
    checkStop(stop);
    return lookup.record(found.ordinal, false);
}

std::optional<ChartFeature> FeatureStore::recordAtOrdinal(const DatasetVersionRef& version, std::size_t ordinal) const {
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    const auto count = snapshot.recordCount();
    if (!count || ordinal >= *count) return std::nullopt;
    return RecordLookup(db, snapshot).record(static_cast<sqlite3_int64>(ordinal));
}

std::optional<std::vector<ResolvedFeatureLink>> FeatureStore::resolveLinks(const DatasetVersionRef& version,
                                                                          const ChartRecordKey& key) const {
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    const RecordLookup lookup(db, snapshot);
    const auto source = lookup.locate(key.kind, key.sourceId, key.sourceType);
    if (source.resolution != LinkResolution::resolved) return std::nullopt;
    return lookup.resolveLinks(source.ordinal);
}

std::optional<std::vector<ResolvedFeatureLink>> FeatureStore::resolveLinks(const DatasetVersionRef& version,
                                                                          std::size_t ordinal) const {
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    const auto count = snapshot.recordCount();
    if (!count || ordinal >= *count) return std::nullopt;
    return RecordLookup(db, snapshot).resolveLinks(static_cast<sqlite3_int64>(ordinal));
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
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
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
        SELECT r.workspace, coalesce(length(r.geometry), 0), r.header_bytes
        FROM dataset_record r
        WHERE r.dataset_id = ?1 AND r.ordinal = ?2
    )sql", snapshot.statements());
    const Statement record(db, R"sql(
        SELECT r.ordinal, r.record_kind, r.source_id, r.source_type, r.type, r.conversion,
            CASE WHEN ?3 THEN coalesce(r.payload,p.payload) END, CASE WHEN ?4 THEN r.geometry END,
            r.west, r.south, r.east, r.north, r.scale_minimum, r.scale_maximum, r.workspace
        FROM dataset_record r LEFT JOIN dataset_record p
            ON p.id=r.owner AND p.dataset_id=r.dataset_id AND p.ordinal=r.ordinal-1
        WHERE r.dataset_id = ?1 AND r.ordinal = ?2
    )sql", snapshot.statements());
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
        const bool attributes = admit(payloadBytes);
        const bool geometry = includeGeometry && admit(geometryBytes, 12);
        record.bind(1, snapshot.id());
        record.bind(2, identity);
        record.bind(3, static_cast<sqlite3_int64>(attributes));
        record.bind(4, static_cast<sqlite3_int64>(geometry));
        if (!record.row()) invalidModel();
        FeatureVocabulary vocabulary;
        auto feature = readRecord(record, snapshot.extensions(), attributes);
        record.reset();
        auto name = nameOf(feature);
        return InspectionRecord{std::move(feature), std::move(name), !attributes,
                                includeGeometry && !geometry && geometryBytes > 0};
    };

    if (!firstLink) {
        result.record = read(static_cast<sqlite3_int64>(ordinal), includeGeometry);
        result.datasetAttributesOmitted = !admit(snapshot.sourceAttributeBytes());
        result.dataset = snapshot.summary(!result.datasetAttributesOmitted);
        return result;
    }

    result.dataset = snapshot.summary(false);
    constexpr std::size_t pageSize = 16;
    if (*firstLink > static_cast<std::size_t>(std::numeric_limits<sqlite3_int64>::max())) return result;
    const RecordLookup lookup(db, snapshot);
    const Statement links(db, R"sql(
        SELECT record_ordinal, ordinal, target_kind, target_layer, target_id, association, role,
            192 + length(CAST(target_layer AS BLOB)) + length(CAST(target_id AS BLOB)) +
            length(CAST(association AS BLOB)) + length(CAST(role AS BLOB))
        FROM dataset_link WHERE dataset_id = ?1 AND record_ordinal = ?2 AND ordinal >= ?3
            AND (?5 = 0 OR target_kind IN (1, 2) OR target_layer IN (?6, ?7))
        ORDER BY ordinal LIMIT ?4
    )sql", snapshot.statements());
    links.bind(1, snapshot.id());
    links.bind(2, static_cast<sqlite3_int64>(ordinal));
    links.bind(3, static_cast<sqlite3_int64>(*firstLink));
    links.bind(4, static_cast<sqlite3_int64>(pageSize + 1));
    const bool metadata = filter == InspectionLinkFilter::metadata;
    links.bind(5, static_cast<sqlite3_int64>(metadata));
    links.bindSymbol(6, "M_SREL");
    links.bindSymbol(7, "QualityOfSurvey");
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
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    ChartDataset result{snapshot.metadata(), {}};
    if (limit == 0) return result;

    GeometryExtent shape(extent);
    std::vector<sqlite3_int64> pending;
    std::unordered_set<sqlite3_int64> selected;
    {
        const FeatureSearch query{{}, {}, extent};
        const Statement candidates(db, "SELECT f.ordinal, f.id" + matching(query,
            {}, false) + " AND d.id = ?7 ORDER BY f.ordinal");
        // Keep the spatial ordering step small even when the matching records
        // have large WKB and only a few exact intersections are requested.
        const Statement geometry(db, "SELECT geometry FROM dataset_record WHERE id = ?1");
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

    const RecordLookup lookup(db, snapshot);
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

    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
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
        const Statement many(db, std::string(localBoxes) + " LIMIT 1 OFFSET ?5");
        bindQuery(many, query);
        many.bind(5, static_cast<sqlite3_int64>(std::min<std::size_t>(2048, *count / 8)));
        if (!many.row()) {
            from = " FROM (" + std::string(localBoxes) + ") e CROSS JOIN dataset_record f ON f.id = e.id"
                   " WHERE f.dataset_id = ?7 AND f.name IS NOT NULL";
        }
    }
    if (from.empty()) {
        from = matching(query, {}, false, true) + " AND d.id = ?7";
    }
    const Statement candidates(db, "SELECT f.ordinal, f.id" + from + classes + " ORDER BY f.ordinal");
    const Statement sizes(db, R"sql(
        SELECT r.workspace, length(r.geometry), r.header_bytes, (SELECT coalesce(sum(384 + length(CAST(l.target_layer AS BLOB)) +
            length(CAST(l.target_id AS BLOB)) + length(CAST(l.association AS BLOB)) + length(CAST(l.role AS BLOB))), 0) FROM dataset_link l
            WHERE l.dataset_id = r.dataset_id AND l.record_ordinal = r.ordinal)
        FROM dataset_record r WHERE r.id = ?1
    )sql");
    const Statement geometry(db, "SELECT geometry FROM dataset_record WHERE id = ?1");
    bindQuery(candidates, query);
    candidates.bind(7, snapshot.id());
    for (std::size_t i = 0; i < types.size(); ++i) candidates.bindSymbol(static_cast<int>(i + 8), types[i]);
    const RecordLookup lookup(db, snapshot);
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
            const auto bytes = recordWorkspace(sizes, 4096, {1, 8, 2, 1});
            sizes.reset();
            auto charge = impl_->resources->tryReserve(ResourceKind::query, bytes);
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

        const auto scan = [&](std::string_view selectedType, std::int64_t after, bool coverageOnly, const auto& consume) {
            const FeatureSearch query{{}, std::string(selectedType), extent};
            const auto classes = coverageOnly
                ? " AND (f.source_type = ?8 OR f.type = ?9)" : "";
            // Parallel preparation assigns row IDs in completion order. Use the
            // cursor's row ID only to recover the last accepted key in this
            // snapshot. The dataset identity and ordinal uniquely order ties.
            // Sort just the keys and one lookahead row. Fetch geometry only
            // when visiting a candidate, even for a broad geographic query.
            const Statement keys(db, "SELECT f.id" + matching(query, {}, true, true) + classes + R"sql(
                AND (?7 = 0 OR (d.cell, d.source, d.member, d.fingerprint, f.ordinal) > (
                    SELECT p.cell, p.source, p.member, p.fingerprint, r.ordinal
                    FROM dataset_record r JOIN dataset p ON p.id = r.dataset_id WHERE r.id = ?7
                ))
                ORDER BY d.cell, d.source, d.member, d.fingerprint, f.ordinal LIMIT ?10
            )sql", &impl_->statements);
            bindQuery(keys, query);
            keys.bind(7, static_cast<sqlite3_int64>(after));
            if (coverageOnly) {
                keys.bindSymbol(8, "M_COVR");
                keys.bindSymbol(9, "DataCoverage");
            }
            constexpr auto maxRows = std::numeric_limits<sqlite3_int64>::max();
            keys.bind(10, static_cast<sqlite3_int64>(std::min<std::uint64_t>(candidateLimit, maxRows - 1) + 1));
            const Statement rows(db, "SELECT " + std::string(summaries) + ", f.ordinal, f.geometry" +
                std::string(features) + " WHERE f.id = ?1", &impl_->statements);
            std::size_t count{};
            while (keys.row()) {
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
                const auto rowId = keys.integer(0);
                rows.bind(1, rowId);
                if (!rows.row()) invalidModel();
                IndexedFeature candidate{summary(rows), rows.bytes(13), {}};
                candidate.details = [&] {
                    const auto& summary = candidate.summary;
                    const DatasetSnapshot snapshot(db, impl_->statements, summary.source, summary.member, summary.fingerprint);
                    if (!snapshot.available()) invalidModel();
                    IndexedFeatureDetails details{snapshot.summary(), {}, {}};
                    const auto ordinal = rows.integer(12);
                    const RecordLookup lookup(db, snapshot);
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
                if (!coverageOnly) state.after = rowId;
                rows.reset();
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
