/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store.hpp"

#include <ogr_geometry.h>
#include <ogr_spatialref.h>
#include <sqlite3.h>

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <limits>
#include <mutex>
#include <numbers>
#include <span>
#include <stdexcept>
#include <tuple>
#include <type_traits>

namespace chart {
namespace {

constexpr int applicationId = 0x42424E46; // BBNF
constexpr int schemaVersion = 2;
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
    explicit Transaction(sqlite3* db) : db_(db) { execute(db_, "BEGIN IMMEDIATE"); }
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
    execute(db, "PRAGMA foreign_keys = ON");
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
        transaction.commit();
    }
    execute(db, "PRAGMA journal_mode = WAL");
    execute(db, "PRAGMA synchronous = NORMAL");
    return schemaVersion;
}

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
                result.real(7), result.real(8), result.real(9), result.real(10)}}};
}

constexpr std::string_view summaries = "d.source, d.member, d.cell, f.source_id, f.type, f.source_type, f.name, "
                                       "f.west, f.south, f.east, f.north";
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
std::string matching(const FeatureSearch& query) {
    std::string result(features);
    if (query.extent) result += " JOIN feature_extent e ON e.id = f.id";
    if (!query.text.empty()) result += " JOIN feature_text t ON t.rowid = f.id";
    result += " WHERE 1";
    if (query.extent) {
        result += " AND e.north >= ?1 AND e.south <= ?2";
        result += query.extent->west <= query.extent->east
            ? " AND e.east >= ?3 AND e.west <= ?4" : " AND (e.east >= ?3 OR e.west <= ?4)";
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
    if (stop.stop_requested()) throw std::runtime_error("Chart feature indexing canceled");
}

bool completeGeneration(sqlite3* db, std::string_view source, std::string_view member,
                        std::string_view fingerprint) {
    const Statement existing(db, R"sql(
        SELECT 1 FROM dataset d JOIN dataset_model m ON m.dataset_id = d.id
        WHERE d.source = ?1 AND d.member = ?2 AND d.fingerprint = ?3
    )sql");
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

} // namespace

struct FeatureStore::Impl {
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database{nullptr, sqlite3_close};
    mutable std::mutex mutex;
    mutable int version{};

    Impl(const std::filesystem::path& path, Mode mode) {
        sqlite3* handle{};
        const int flags = mode == Mode::readOnly ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
        const auto opened = sqlite3_open_v2(path.c_str(), &handle, flags, nullptr);
        database.reset(handle);
        if (!database) throw std::runtime_error("Could not allocate chart feature database");
        if (opened != SQLITE_OK) databaseError(handle, "Open chart feature database");
        sqlite3_busy_timeout(handle, 2000);
        version = initialize(handle, mode);
    }

    // Called with mutex held. A read-only v1 connection can outlive migration
    // and should see new models after the writing connection commits.
    bool supportsModel() const {
        if (version == 1) version = readSchemaVersion(database.get());
        return version >= 2;
    }
};

FeatureStore::FeatureStore(const std::filesystem::path& database, Mode mode)
    : impl_(std::make_unique<Impl>(database, mode)) {}

FeatureStore::~FeatureStore() = default;

bool FeatureStore::contains(std::string_view source, std::string_view member, std::string_view fingerprint) const {
    const std::lock_guard lock(impl_->mutex);
    return impl_->supportsModel() && completeGeneration(impl_->database.get(), source, member, fingerprint);
}

void FeatureStore::replace(std::string_view source, std::string_view member, std::string_view fingerprint,
                           const ChartDataset& dataset, std::stop_token stop) {
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    Transaction transaction(db);
    if (completeGeneration(db, source, member, fingerprint)) return;
    removeDatasets(db, "member = ?2", source, member);
    const Statement insertDataset(db, R"sql(
        INSERT INTO dataset (source, member, fingerprint, cell, standard, edition, update_number, producer,
            horizontal_crs, depth_units, elevation_units, depth_datum, elevation_datum, compilation_scale,
            usage_band, source_attributes) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16)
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
    Transaction transaction(db);
    removeDatasets(db, "fingerprint <> ?2", source, fingerprint);
    transaction.commit();
}

std::vector<FeatureSearchResult> FeatureStore::search(const FeatureSearch& query) const {
    if (query.extent && !validExtent(*query.extent)) throw std::invalid_argument("Invalid feature search extent");
    const std::lock_guard lock(impl_->mutex);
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
    const Statement row(impl_->database.get(), "SELECT " + std::string(summaries) +
        ", f.attributes, f.source_attributes, f.geometry, f.scale_minimum, f.scale_maximum" + std::string(features) +
        " WHERE d.source = ?1 AND d.member = ?2 AND f.source_id = ?3");
    row.bind(1, source);
    row.bind(2, member);
    row.bind(3, sourceId);
    if (!row.row()) return std::nullopt;
    return StoredFeature{summary(row), row.text(11), row.text(12), row.blob(13), row.real(14), row.real(15)};
}

std::optional<ChartDataset> FeatureStore::dataset(std::string_view source, std::string_view member) const {
    const std::lock_guard lock(impl_->mutex);
    if (!impl_->supportsModel()) return std::nullopt;
    const auto db = impl_->database.get();
    // Keep the selected metadata row open so the records are read from the same
    // snapshot even if a different connection replaces the cell concurrently.
    const Statement metadata(db, R"sql(
        SELECT d.id, m.record_count, d.standard, d.cell, d.edition, d.update_number, d.producer,
            d.horizontal_crs, d.depth_units, d.elevation_units, d.depth_datum, d.elevation_datum,
            d.compilation_scale, d.usage_band, m.source_attributes
        FROM dataset d JOIN dataset_model m ON m.dataset_id = d.id WHERE d.source = ?1 AND d.member = ?2
    )sql");
    metadata.bind(1, source);
    metadata.bind(2, member);
    if (!metadata.row()) return std::nullopt;
    const auto standard = metadata.text(2);
    if (standard != "S-57" && standard != "S-101") invalidModel();
    const auto sourceAttributes = metadata.blob(14);
    ModelReader reader(sourceAttributes);
    const auto asUnsigned = [&](int column) {
        const auto value = metadata.integer(column);
        if (value < 0 || value > std::numeric_limits<unsigned>::max()) invalidModel();
        return static_cast<unsigned>(value);
    };
    ChartDataset result{
        {standard == "S-101" ? EncStandard::s101 : EncStandard::s57,
         metadata.text(3), metadata.text(4), metadata.text(5), metadata.text(6), metadata.text(7),
         metadata.text(8), metadata.text(9), metadata.text(10), metadata.text(11), asUnsigned(12),
         asUnsigned(13), reader.attributes()},
        {}};
    reader.finish();
    const Statement records(db, R"sql(
        SELECT r.ordinal, r.record_kind, r.source_id, r.source_type, r.type, r.conversion,
            r.payload, coalesce(f.geometry, r.geometry)
        FROM dataset_record r LEFT JOIN feature f ON f.id = r.feature_id
        WHERE r.dataset_id = ?1 ORDER BY r.ordinal
    )sql");
    const auto datasetId = metadata.integer(0);
    records.bind(1, datasetId);
    while (records.row()) {
        if (records.integer(0) != static_cast<sqlite3_int64>(result.features.size())) invalidModel();
        auto& record = result.features.emplace_back();
        record.kind = recordKind(records.integer(1));
        record.sourceId = records.text(2);
        record.sourceType = records.text(3);
        record.type = records.text(4);
        record.conversion = records.text(5);
        decode(record, records.blob(6));
        record.geometry = records.blob(7);
    }
    if (metadata.integer(1) != static_cast<sqlite3_int64>(result.features.size())) invalidModel();
    const Statement links(db, R"sql(
        SELECT record_ordinal, ordinal, target_kind, target_layer, target_id, association, role
        FROM dataset_link WHERE dataset_id = ?1 ORDER BY record_ordinal, ordinal
    )sql");
    links.bind(1, datasetId);
    while (links.row()) {
        const auto recordOrdinal = links.integer(0);
        if (recordOrdinal < 0 || static_cast<std::uint64_t>(recordOrdinal) >= result.features.size()) invalidModel();
        auto& recordLinks = result.features[static_cast<std::size_t>(recordOrdinal)].links;
        if (links.integer(1) != static_cast<sqlite3_int64>(recordLinks.size())) invalidModel();
        recordLinks.push_back({recordKind(links.integer(2)), links.text(3), links.text(4), links.text(5), links.text(6)});
    }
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
        const auto geometry = rows.blob(11);
        if (geometry.empty()) continue;
        OGRGeometry* raw{};
        if (OGRGeometryFactory::createFromWkb(geometry.data(), nullptr, &raw, geometry.size(), wkbVariantIso) !=
            OGRERR_NONE) continue;
        const std::unique_ptr<OGRGeometry> shape(raw);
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

} // namespace chart
