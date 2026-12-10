/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store.hpp"
#include "enc/feature_model.hpp"

#include <ogr_geometry.h>
#include <ogr_spatialref.h>
#include <sqlite3.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <mutex>
#include <numbers>
#include <stdexcept>
#include <tuple>
#include <type_traits>

namespace chart {
namespace {

constexpr int applicationId = 0x42424E46; // BBNF
constexpr int schemaVersion = 1;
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

void initialize(sqlite3* db, FeatureStore::Mode mode) {
    const auto validate = [&] {
        if (scalar(db, "PRAGMA application_id") != applicationId ||
            scalar(db, "PRAGMA user_version") != schemaVersion) {
            throw std::runtime_error("Unrecognized chart feature database or schema version");
        }
    };
    if (mode == FeatureStore::Mode::readOnly) {
        validate();
        return;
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
            execute(db, ("PRAGMA user_version = " + std::to_string(schemaVersion)).c_str());
        }
        validate();
        transaction.commit();
    }
    execute(db, "PRAGMA journal_mode = WAL");
    execute(db, "PRAGMA synchronous = NORMAL");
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

    Impl(const std::filesystem::path& path, Mode mode) {
        sqlite3* handle{};
        const int flags = mode == Mode::readOnly ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
        const auto opened = sqlite3_open_v2(path.c_str(), &handle, flags, nullptr);
        database.reset(handle);
        if (!database) throw std::runtime_error("Could not allocate chart feature database");
        if (opened != SQLITE_OK) databaseError(handle, "Open chart feature database");
        sqlite3_busy_timeout(handle, 2000);
        initialize(handle, mode);
    }
};

FeatureStore::FeatureStore(const std::filesystem::path& database, Mode mode)
    : impl_(std::make_unique<Impl>(database, mode)) {}

FeatureStore::~FeatureStore() = default;

bool FeatureStore::contains(std::string_view source, std::string_view member, std::string_view fingerprint) const {
    const std::lock_guard lock(impl_->mutex);
    const Statement statement(impl_->database.get(),
        "SELECT 1 FROM dataset WHERE source = ?1 AND member = ?2 AND fingerprint = ?3");
    statement.bind(1, source);
    statement.bind(2, member);
    statement.bind(3, fingerprint);
    return statement.row();
}

void FeatureStore::replace(std::string_view source, std::string_view member, std::string_view fingerprint,
                           const ChartDataset& dataset, std::stop_token stop) {
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    Transaction transaction(db);
    {
        const Statement existing(db,
            "SELECT 1 FROM dataset WHERE source = ?1 AND member = ?2 AND fingerprint = ?3");
        existing.bind(1, source);
        existing.bind(2, member);
        existing.bind(3, fingerprint);
        if (existing.row()) return;
    }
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
    const Statement insertFeature(db, R"sql(
        INSERT INTO feature (dataset_id, source_id, type, source_type, name, attributes, source_attributes,
            geometry, scale_minimum, scale_maximum, west, south, east, north)
        VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14)
    )sql");
    const Statement insertExtent(db, "INSERT INTO feature_extent VALUES (?1, ?2, ?3, ?4, ?5)");
    const Statement insertText(db, "INSERT INTO feature_text(rowid, type, source_type, name, attributes) "
                                   "VALUES (?1, ?2, ?3, ?4, ?5)");
    for (const auto& feature : dataset.features) {
        checkStop(stop);
        if (feature.kind != RecordKind::feature) continue;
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
        insertFeature.bind(9, feature.scaleMinimum);
        insertFeature.bind(10, feature.scaleMaximum);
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
