/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/inventory_store.hpp"

#include <sqlite3.h>

#include <cmath>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace chart {
namespace {

[[noreturn]] void error(sqlite3* database) {
    throw std::runtime_error(std::string("Chart inventory: ") + sqlite3_errmsg(database));
}

void execute(sqlite3* database, const char* sql) {
    if (sqlite3_exec(database, sql, nullptr, nullptr, nullptr) != SQLITE_OK) error(database);
}

class Statement {
public:
    Statement(sqlite3* database, const char* sql) : database_(database) {
        if (sqlite3_prepare_v2(database, sql, -1, &statement_, nullptr) != SQLITE_OK) error(database);
    }
    ~Statement() { sqlite3_finalize(statement_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    void bind(int position, std::string_view value) const {
        check(sqlite3_bind_text64(statement_, position, value.empty() ? "" : value.data(), value.size(),
                                  SQLITE_TRANSIENT, SQLITE_UTF8));
    }
    void bind(int position, sqlite3_int64 value) const { check(sqlite3_bind_int64(statement_, position, value)); }
    void real(int position, double value) const { check(sqlite3_bind_double(statement_, position, value)); }
    void bind(int position, std::span<const std::uint8_t> value) const {
        check(sqlite3_bind_blob64(statement_, position, value.data(), value.size(), SQLITE_TRANSIENT));
    }
    bool step() const {
        const auto status = sqlite3_step(statement_);
        if (status == SQLITE_ROW) return true;
        if (status == SQLITE_DONE) return false;
        error(database_);
    }
    std::string text(int column) const {
        const auto* value = sqlite3_column_text(statement_, column);
        return value ? std::string(reinterpret_cast<const char*>(value), sqlite3_column_bytes(statement_, column)) : "";
    }
    sqlite3_int64 integer(int column) const { return sqlite3_column_int64(statement_, column); }
    double real(int column) const { return sqlite3_column_double(statement_, column); }
    std::vector<std::uint8_t> blob(int column) const {
        const auto* bytes = static_cast<const std::uint8_t*>(sqlite3_column_blob(statement_, column));
        const auto size = sqlite3_column_bytes(statement_, column);
        return bytes && size ? std::vector<std::uint8_t>(bytes, bytes + size) : std::vector<std::uint8_t>{};
    }
private:
    void check(int status) const { if (status != SQLITE_OK) error(database_); }

    sqlite3* database_;
    sqlite3_stmt* statement_{};
};

class Transaction {
public:
    explicit Transaction(sqlite3* database) : database_(database) { execute(database_, "BEGIN IMMEDIATE"); }
    ~Transaction() { if (!complete_) sqlite3_exec(database_, "ROLLBACK", nullptr, nullptr, nullptr); }
    void commit() {
        execute(database_, "COMMIT");
        complete_ = true;
    }
private:
    sqlite3* database_;
    bool complete_{};
};

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Chart inventory update canceled");
}

bool validCoverage(Bounds bounds) {
    return bounds.valid() && bounds.west < bounds.east && bounds.east - bounds.west <= 360 &&
           bounds.west >= -360 && bounds.east <= 360 && bounds.south >= -90 && bounds.north <= 90 &&
           bounds.south < bounds.north;
}

constexpr auto revisionColumns = "r.id, r.identity, r.provider, r.source, r.member, r.cell, r.edition, r.update_no, "
    "r.fingerprint, r.scale, r.band, r.archive_index, r.producer, r.issue_date, r.detail, r.provider_version, "
    "r.status, r.quality, r.standard, r.horizontal, r.sounding, r.elevation, r.sounding_units, r.elevation_units, "
    "r.source_bytes, r.generation_manifest";

InventoryRevision readRevision(sqlite3* database, const Statement& row) {
    InventoryRevision result;
    result.publication = row.integer(0);
    result.identity = row.text(1);
    auto& cell = result.cell;
    cell.provider = static_cast<ChartProvider>(row.integer(2));
    cell.source = row.text(3);
    cell.member = row.text(4);
    cell.cell = row.text(5);
    cell.edition = row.text(6);
    cell.update = row.text(7);
    cell.fingerprint = row.text(8);
    cell.compilationScale = static_cast<std::uint32_t>(row.integer(9));
    cell.usageBand = static_cast<std::uint32_t>(row.integer(10));
    if (const auto member = row.integer(11); member >= 0) cell.archiveIndex = static_cast<std::size_t>(member);
    result.producer = row.text(12);
    result.issueDate = row.text(13);
    result.statusDetail = row.text(14);
    result.providerFingerprint = row.text(15);
    result.status = static_cast<InventoryStatus>(row.integer(16));
    result.quality = static_cast<CoverageQuality>(row.integer(17));
    result.standard = row.text(18);
    result.horizontalCrs = row.text(19);
    result.soundingDatum = row.text(20);
    result.elevationDatum = row.text(21);
    result.soundingUnits = row.text(22);
    result.elevationUnits = row.text(23);
    result.sourceBytes = static_cast<std::uint64_t>(row.integer(24));
    result.generationManifest = row.text(25);
    const Statement parts(database, "SELECT west,south,east,north,wkb,excluded FROM part WHERE revision=? ORDER BY id");
    parts.bind(1, row.integer(0));
    while (parts.step()) {
        const Bounds envelope{parts.real(0), parts.real(1), parts.real(2), parts.real(3)};
        auto geometry = parts.blob(4);
        const bool exclusion = parts.integer(5) != 0;
        if (!exclusion) cell.coverage.push_back(envelope);
        if (!geometry.empty()) result.polygons.push_back({envelope, std::move(geometry), exclusion});
    }
    return result;
}

sqlite3_int64 writeRevision(sqlite3* database, const InventoryRevision& revision) {
    if (revision.identity.empty() || revision.cell.fingerprint.empty() || revision.cell.cell.empty()) {
        throw std::invalid_argument("Chart inventory revision is missing its identity, cell name or fingerprint");
    }
    const auto id = [&] {
        // Rollback and retirement can delete the largest revision row. Keep
        // the publication token monotonic independently of retained revisions.
        const Statement next(database, "UPDATE publication_sequence SET last_id=last_id+1 "
            "WHERE singleton=1 AND last_id<9223372036854775807 RETURNING last_id");
        if (!next.step()) throw std::runtime_error("Chart publication sequence exhausted");
        return next.integer(0);
    }();
    const Statement row(database,
        "INSERT INTO revision(identity,provider,source,member,cell,edition,update_no,fingerprint,scale,band,"
        "archive_index,producer,issue_date,detail,provider_version,status,quality,standard,horizontal,sounding,"
        "elevation,sounding_units,elevation_units,source_bytes,generation_manifest,id) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
    const auto& cell = revision.cell;
    row.bind(1, revision.identity);
    row.bind(2, static_cast<sqlite3_int64>(cell.provider));
    row.bind(3, cell.source.generic_string());
    row.bind(4, cell.member);
    row.bind(5, cell.cell);
    row.bind(6, cell.edition);
    row.bind(7, cell.update);
    row.bind(8, cell.fingerprint);
    row.bind(9, static_cast<sqlite3_int64>(cell.compilationScale));
    row.bind(10, static_cast<sqlite3_int64>(cell.usageBand));
    row.bind(11, cell.archiveIndex ? static_cast<sqlite3_int64>(*cell.archiveIndex) : -1);
    row.bind(12, revision.producer);
    row.bind(13, revision.issueDate);
    row.bind(14, revision.statusDetail);
    row.bind(15, revision.providerFingerprint);
    row.bind(16, static_cast<sqlite3_int64>(revision.status));
    row.bind(17, static_cast<sqlite3_int64>(revision.quality));
    row.bind(18, revision.standard);
    row.bind(19, revision.horizontalCrs);
    row.bind(20, revision.soundingDatum);
    row.bind(21, revision.elevationDatum);
    row.bind(22, revision.soundingUnits);
    row.bind(23, revision.elevationUnits);
    row.bind(24, static_cast<sqlite3_int64>(revision.sourceBytes));
    row.bind(25, revision.generationManifest.generic_string());
    row.bind(26, id);
    row.step();
    const auto writePart = [&](Bounds bounds, std::span<const std::uint8_t> wkb, bool exclusion) {
        if (!validCoverage(bounds) || wkb.size() > (32U << 20)) {
            throw std::invalid_argument("Invalid chart inventory coverage geometry");
        }
        const Statement part(database, "INSERT INTO part(revision,west,south,east,north,wkb,excluded) VALUES(?,?,?,?,?,?,?)");
        part.bind(1, id);
        part.real(2, bounds.west);
        part.real(3, bounds.south);
        part.real(4, bounds.east);
        part.real(5, bounds.north);
        part.bind(6, wkb);
        part.bind(7, static_cast<sqlite3_int64>(exclusion));
        part.step();
    };
    if (revision.polygons.empty()) {
        for (const auto bounds : cell.coverage) writePart(bounds, {}, false);
    } else {
        for (const auto& polygon : revision.polygons) writePart(polygon.envelope, polygon.wkb, polygon.exclusion);
    }
    return id;
}

void removeUnreferenced(sqlite3* database) {
    execute(database, "DELETE FROM revision WHERE id NOT IN (SELECT active FROM head) "
                      "AND id NOT IN (SELECT previous FROM head WHERE previous IS NOT NULL)");
}

void setHead(sqlite3* database, std::string_view collection, const InventoryRevision& revision) {
    const auto id = writeRevision(database, revision);
    const Statement write(database, "INSERT INTO head(collection,identity,active) VALUES(?,?,?) "
                                    "ON CONFLICT(collection,identity) DO UPDATE SET previous=active,active=excluded.active");
    write.bind(1, collection);
    write.bind(2, revision.identity);
    write.bind(3, id);
    write.step();
    removeUnreferenced(database);
}

} // namespace

struct InventoryStore::Impl {
    explicit Impl(const std::filesystem::path& path) {
        if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path());
        sqlite3* handle{};
        const auto status = sqlite3_open_v2(path.c_str(), &handle, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
        database.reset(handle);
        if (status != SQLITE_OK) error(database.get());
        sqlite3_busy_timeout(handle, 5000);
        execute(handle, "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; PRAGMA foreign_keys=ON; PRAGMA cache_size=-2048");
        Transaction schema(handle);
        const auto version = [&] {
            const Statement read(handle, "PRAGMA user_version");
            return read.step() ? read.integer(0) : 0;
        }();
        if (version < 0 || version > 3) throw std::runtime_error("Unsupported chart inventory version");
        execute(handle, R"sql(
            CREATE TABLE IF NOT EXISTS revision(
                id INTEGER PRIMARY KEY, identity TEXT NOT NULL, provider INTEGER NOT NULL, source TEXT NOT NULL,
                member TEXT NOT NULL, cell TEXT NOT NULL, edition TEXT NOT NULL, update_no TEXT NOT NULL,
                fingerprint TEXT NOT NULL, scale INTEGER NOT NULL, band INTEGER NOT NULL, archive_index INTEGER NOT NULL,
                producer TEXT NOT NULL, issue_date TEXT NOT NULL, detail TEXT NOT NULL, provider_version TEXT NOT NULL,
                status INTEGER NOT NULL, quality INTEGER NOT NULL, standard TEXT NOT NULL, horizontal TEXT NOT NULL,
                sounding TEXT NOT NULL, elevation TEXT NOT NULL, sounding_units TEXT NOT NULL,
                elevation_units TEXT NOT NULL, source_bytes INTEGER NOT NULL, generation_manifest TEXT NOT NULL DEFAULT '');
            CREATE TABLE IF NOT EXISTS head(
                collection TEXT NOT NULL, identity TEXT NOT NULL,
                active INTEGER NOT NULL REFERENCES revision(id), previous INTEGER REFERENCES revision(id),
                PRIMARY KEY(collection,identity));
            CREATE INDEX IF NOT EXISTS head_active ON head(active,collection);
            CREATE TABLE IF NOT EXISTS catalogue(collection TEXT PRIMARY KEY, fingerprint TEXT NOT NULL);
            CREATE TABLE IF NOT EXISTS part(
                id INTEGER PRIMARY KEY, revision INTEGER NOT NULL REFERENCES revision(id) ON DELETE CASCADE,
                west REAL NOT NULL, south REAL NOT NULL, east REAL NOT NULL, north REAL NOT NULL, wkb BLOB,
                excluded INTEGER NOT NULL);
            CREATE INDEX IF NOT EXISTS part_revision ON part(revision);
            CREATE VIRTUAL TABLE IF NOT EXISTS spatial_parts USING rtree(id,west,east,south,north);
            CREATE TRIGGER IF NOT EXISTS index_part AFTER INSERT ON part WHEN new.excluded=0 BEGIN
                INSERT INTO spatial_parts VALUES(new.id,new.west,new.east,new.south,new.north);
            END;
            CREATE TRIGGER IF NOT EXISTS unindex_part AFTER DELETE ON part BEGIN
                DELETE FROM spatial_parts WHERE id=old.id;
            END;
        )sql");
        if (version == 1) execute(handle, "ALTER TABLE revision ADD COLUMN generation_manifest TEXT NOT NULL DEFAULT ''");
        execute(handle, R"sql(
            CREATE INDEX IF NOT EXISTS revision_source_version ON revision(source,member,fingerprint);
            CREATE INDEX IF NOT EXISTS revision_fingerprint ON revision(fingerprint);
        )sql");
        if (version < 3) execute(handle, R"sql(
            CREATE TABLE publication_sequence (
                singleton INTEGER PRIMARY KEY CHECK(singleton=1), last_id INTEGER NOT NULL);
            INSERT INTO publication_sequence SELECT 1,coalesce(max(id),0) FROM revision;
            PRAGMA user_version=3;
        )sql");
        schema.commit();
    }

    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database{nullptr, sqlite3_close};
    mutable std::mutex mutex;
};

InventoryStore::InventoryStore(const std::filesystem::path& database) : impl_(std::make_unique<Impl>(database)) {}
InventoryStore::~InventoryStore() = default;

std::optional<InventoryRevision> InventoryStore::active(std::string_view collection, std::string_view identity) const {
    const std::scoped_lock lock(impl_->mutex);
    auto* database = impl_->database.get();
    const auto query = std::string("SELECT ") + revisionColumns +
        " FROM head h JOIN revision r ON r.id=h.active WHERE h.collection=? AND h.identity=?";
    const Statement row(database, query.c_str());
    row.bind(1, collection);
    row.bind(2, identity);
    if (!row.step()) return {};
    return readRevision(database, row);
}

std::vector<InventoryRevision> InventoryStore::candidates(std::string_view collection, Bounds view) const {
    if (!view.valid() || view.east - view.west > 360) throw std::invalid_argument("Invalid chart inventory view");
    const auto centre = view.center().x;
    const auto shift = std::remainder(centre, 360.0) - centre;
    view.west += shift;
    view.east += shift;
    const std::scoped_lock lock(impl_->mutex);
    auto* database = impl_->database.get();
    const auto query = std::string("SELECT ") + revisionColumns + R"sql(
        FROM head h JOIN revision r ON r.id=h.active
        JOIN (SELECT DISTINCT p.revision FROM part p JOIN (
            SELECT id FROM spatial_parts WHERE west <= ?1 AND east >= ?2 AND south <= ?7 AND north >= ?8
            UNION SELECT id FROM spatial_parts WHERE west <= ?3 AND east >= ?4 AND south <= ?7 AND north >= ?8
            UNION SELECT id FROM spatial_parts WHERE west <= ?5 AND east >= ?6 AND south <= ?7 AND north >= ?8
        ) candidates ON p.id=candidates.id) selected ON selected.revision=r.id
        WHERE h.collection=?9 ORDER BY h.identity
    )sql";
    const Statement rows(database, query.c_str());
    rows.real(1, view.east);
    rows.real(2, view.west);
    rows.real(3, view.east - 360);
    rows.real(4, view.west - 360);
    rows.real(5, view.east + 360);
    rows.real(6, view.west + 360);
    rows.real(7, view.north);
    rows.real(8, view.south);
    rows.bind(9, collection);
    std::vector<InventoryRevision> result;
    while (rows.step()) result.push_back(readRevision(database, rows));
    return result;
}

void InventoryStore::replaceCatalogue(std::string_view collection, std::string_view fingerprint,
                                      std::span<const InventoryRevision> records, std::stop_token stop) {
    const std::scoped_lock lock(impl_->mutex);
    auto* database = impl_->database.get();
    Transaction update(database);
    {
        const Statement seen(database, "SELECT fingerprint FROM catalogue WHERE collection=?");
        seen.bind(1, collection);
        if (seen.step() && seen.text(0) == fingerprint) return;
    }
    const Statement remove(database, "DELETE FROM head WHERE collection=?");
    remove.bind(1, collection);
    remove.step();
    for (const auto& record : records) {
        checkStop(stop);
        const auto id = writeRevision(database, record);
        const Statement write(database, "INSERT INTO head(collection,identity,active) VALUES(?,?,?)");
        write.bind(1, collection);
        write.bind(2, record.identity);
        write.bind(3, id);
        write.step();
    }
    const Statement stamp(database, "INSERT INTO catalogue VALUES(?,?) "
                                   "ON CONFLICT(collection) DO UPDATE SET fingerprint=excluded.fingerprint");
    stamp.bind(1, collection);
    stamp.bind(2, fingerprint);
    stamp.step();
    removeUnreferenced(database);
    checkStop(stop);
    update.commit();
}

bool InventoryStore::activate(std::string_view collection, const InventoryRevision& revision,
                              std::string_view expected, std::stop_token stop) {
    const std::scoped_lock lock(impl_->mutex);
    auto* database = impl_->database.get();
    Transaction update(database);
    const Statement current(database, "SELECT r.fingerprint FROM head h JOIN revision r ON r.id=h.active "
                                      "WHERE h.collection=? AND h.identity=?");
    current.bind(1, collection);
    current.bind(2, revision.identity);
    const bool exists = current.step();
    const auto old = exists ? current.text(0) : std::string{};
    if (old != expected) return false;
    if (old == revision.cell.fingerprint) return true;
    checkStop(stop);
    setHead(database, collection, revision);
    checkStop(stop);
    update.commit();
    return true;
}

bool InventoryStore::activateGeneration(const InventoryRevision& revision, std::int64_t expectedPublication,
                                        std::stop_token stop) {
    if (revision.generationManifest.empty() || revision.status != InventoryStatus::prepared ||
        revision.generationManifest.is_absolute()) {
        throw std::invalid_argument("A prepared generation requires a relative publication manifest");
    }
    const std::scoped_lock lock(impl_->mutex);
    auto* database = impl_->database.get();
    Transaction update(database);
    const Statement current(database, "SELECT r.id,r.fingerprint,r.generation_manifest "
        "FROM head h JOIN revision r ON r.id=h.active WHERE h.collection='installed' AND h.identity=?");
    current.bind(1, revision.identity);
    const auto exists = current.step();
    if ((exists ? current.integer(0) : 0) != expectedPublication) return false;
    checkStop(stop);
    if (exists && current.text(1) == revision.cell.fingerprint && !current.text(2).empty()) return true;
    setHead(database, "installed", revision);
    checkStop(stop);
    update.commit();
    return true;
}

bool InventoryStore::reconcileLocalArchive(const std::filesystem::path& source, std::string_view fingerprint,
                                            const std::unordered_set<std::string_view>& members, std::stop_token stop) {
    if (members.empty() || fingerprint.empty()) throw std::invalid_argument("Missing validated ENC archive members");
    const std::scoped_lock lock(impl_->mutex);
    auto* database = impl_->database.get();
    Transaction update(database);
    std::vector<std::string> removed;
    std::size_t validated{};
    {
        const Statement rows(database, "SELECT h.identity,r.member,r.fingerprint,r.generation_manifest "
            "FROM head h JOIN revision r ON r.id=h.active "
            "WHERE h.collection='installed' AND r.provider=? AND r.source=? AND r.archive_index>=0");
        rows.bind(1, static_cast<sqlite3_int64>(ChartProvider::local));
        rows.bind(2, source.generic_string());
        while (rows.step()) {
            checkStop(stop);
            if (!members.contains(rows.text(1))) {
                removed.push_back(rows.text(0));
                continue;
            }
            if (rows.text(2) != fingerprint || rows.text(3).empty()) return false;
            ++validated;
        }
    }
    if (validated != members.size()) return false;
    for (const auto& identity : removed) {
        checkStop(stop);
        const Statement retire(database, "DELETE FROM head WHERE collection='installed' AND identity=?");
        retire.bind(1, identity);
        retire.step();
    }
    // Also records that pre-generation rows from this archive no longer
    // constitute a fallback for members with no installed head.
    const Statement stamp(database, "INSERT INTO catalogue VALUES(?,?) "
        "ON CONFLICT(collection) DO UPDATE SET fingerprint=excluded.fingerprint WHERE fingerprint<>excluded.fingerprint");
    stamp.bind(1, "local-archive:" + source.generic_string());
    stamp.bind(2, fingerprint);
    stamp.step();
    if (!removed.empty()) removeUnreferenced(database);
    checkStop(stop);
    update.commit();
    return true;
}

bool InventoryStore::generationProtected(std::string_view fingerprint) const {
    const std::scoped_lock lock(impl_->mutex);
    const Statement row(impl_->database.get(), "SELECT 1 FROM revision r JOIN head h "
        "ON (r.id=h.active OR r.id=h.previous) WHERE h.collection='installed' AND r.fingerprint=? "
        "AND r.generation_manifest<>'' LIMIT 1");
    row.bind(1, fingerprint);
    return row.step();
}

bool InventoryStore::rollback(std::string_view collection, std::string_view identity, std::string_view failed) {
    const std::scoped_lock lock(impl_->mutex);
    auto* database = impl_->database.get();
    Transaction update(database);
    const Statement revert(database, "UPDATE head SET active=previous,previous=NULL WHERE collection=? AND identity=? "
        "AND previous IS NOT NULL AND (SELECT fingerprint FROM revision WHERE id=active)=?");
    revert.bind(1, collection);
    revert.bind(2, identity);
    revert.bind(3, failed);
    revert.step();
    if (!sqlite3_changes(database)) return false;
    removeUnreferenced(database);
    update.commit();
    return true;
}

} // namespace chart
