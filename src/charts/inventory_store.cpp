/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "charts/inventory_store.hpp"
#include "charts/osea_product.hpp"
#include "charts/dataset_generation.hpp"
#include "cache/cache_paths.hpp"

#include "sqlite/sqlite.hpp"
#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <ctime>
#include <fstream>
#include <limits>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace chart {
namespace {

constexpr std::array<std::string_view, 7> dimensions{
    "source", "freshness", "ingestion", "portrayal", "relief", "activation", "access"};
constexpr std::string_view names[][8] = {
    {"advertised", "download-pending", "downloading", "available-locally", "missing", "corrupt", "download-failed"},
    {"unchecked", "current", "update-available", "outdated", "check-failed", "cancelled", "superseded",
     "publisher-currency-unknown"},
    {"not-started", "queued", "in-progress", "indexed", "failed", "cancelled"},
    {"not-prepared", "queued", "preparing", "partially-prepared", "prepared", "failed", "invalidated"},
    {"not-requested", "pending", "partial", "prepared", "unsupported-datum", "missing-sources", "failed", "invalidated"},
    {"staged", "validated", "active", "retired", "failed", "eligible-for-collection"},
    {"unrestricted", "restricted", "authorization-required", "authorized", "expired", "unavailable"}
};

int stateValue(const LifecycleState& state) {
    return std::visit([](auto value) { return static_cast<int>(value); }, state);
}

template<std::size_t Index = 0>
LifecycleState decodeState(std::size_t dimension, int value) {
    if (dimension == Index && value >= 0 && value < 8 && !names[Index][value].empty()) {
        return static_cast<std::variant_alternative_t<Index, LifecycleState>>(value);
    }
    if constexpr (Index + 1 < std::variant_size_v<LifecycleState>) return decodeState<Index + 1>(dimension, value);
    throw std::runtime_error("Invalid state in chart inventory lifecycle");
}

template<class State>
bool oneOf(State state, std::initializer_list<State> choices) {
    return std::ranges::find(choices, state) != choices.end();
}

bool allowed(const LifecycleState& before, const LifecycleState& after) {
    return std::visit([&](auto next) {
        using State = decltype(next);
        const auto old = std::get<State>(before);
        if (old == next) return true;
        if constexpr (std::is_same_v<State, SourceAvailability>) {
            using enum SourceAvailability;
            if (oneOf(next, {pending, local, missing, corrupt})) return true;
            if (next == downloading) return old == pending;
            return next == failed && oneOf(old, {pending, downloading});
        } else if constexpr (std::is_same_v<State, SourceFreshness>) {
            return old != State::superseded && next != State::unchecked;
        } else if constexpr (std::is_same_v<State, IngestionState>) {
            using enum IngestionState;
            if (next == queued) return oneOf(old, {notStarted, failed, cancelled, indexed});
            if (next == running) return old == queued;
            if (next == indexed) return oneOf(old, {notStarted, queued, running, failed, cancelled});
            return oneOf(next, {failed, cancelled}) && oneOf(old, {queued, running});
        } else if constexpr (std::is_same_v<State, PortrayalState>) {
            using enum PortrayalState;
            if (next == queued) return !oneOf(old, {queued, preparing});
            if (next == preparing) return old == queued;
            if (next == prepared) return true; // A cached artifact may be verified directly.
            if (next == invalidated) return old != notPrepared;
            return oneOf(next, {partial, failed}) && oneOf(old, {queued, preparing, partial});
        } else if constexpr (std::is_same_v<State, ReliefState>) {
            return next == State::pending || (old != State::notRequested && next != State::notRequested);
        } else if constexpr (std::is_same_v<State, ActivationState>) {
            using enum ActivationState;
            if (next == staged) return oneOf(old, {failed, retired, collectible});
            return oneOf(next, {validated, failed}) && oneOf(old, {staged, validated});
        } else {
            using enum AccessState;
            if (next == authorized) return oneOf(old, {authorizationRequired, restricted, expired});
            if (next == expired) return old == authorized;
            return oneOf(next, {unrestricted, restricted, authorizationRequired, unavailable});
        }
    }, after);
}

const std::string& ownStamp() {
    thread_local int previousPid{};
    thread_local std::string stamp;
    const auto pid = chart::platform::getpid();
    if (std::exchange(previousPid, pid) != pid) stamp = chart::platform::processStamp(std::to_string(pid));
    return stamp;
}

bool transient(const LifecycleState& state) {
    return oneOf<LifecycleState>(state, {SourceAvailability::pending, SourceAvailability::downloading,
        IngestionState::queued, IngestionState::running, PortrayalState::queued, PortrayalState::preparing,
        ReliefState::pending, ActivationState::staged, ActivationState::validated});
}

void recover(InventoryObservation& observation, const std::string& owner) {
    const auto delimiter = owner.find(':');
    if (delimiter == std::string::npos || !transient(observation.state) || owner == ownStamp() ||
        chart::platform::processStamp(std::string_view(owner).substr(0, delimiter)) == owner) return;
    auto& state = observation.state;
    if (std::holds_alternative<SourceAvailability>(state)) state = SourceAvailability::failed;
    if (std::holds_alternative<IngestionState>(state)) state = IngestionState::cancelled;
    if (std::holds_alternative<PortrayalState>(state)) state = PortrayalState::invalidated;
    if (std::holds_alternative<ReliefState>(state)) state = ReliefState::invalidated;
    if (std::holds_alternative<ActivationState>(state)) state = ActivationState::failed;
    observation.detail = "Previous process stopped before this work finished";
}

using sqlite::execute;
using sqlite::Statement;
using sqlite::Transaction;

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
    "r.source_bytes, r.generation_manifest, r.update_date, r.quality_summary";

constexpr auto polygonQuery = "SELECT west,south,east,north,wkb,excluded FROM part WHERE revision=? ORDER BY id";
constexpr auto boundsQuery = "SELECT west,south,east,north,NULL,0 FROM part WHERE revision=? AND excluded=0 ORDER BY id";

// Sources inside the cache are stored relative to it. Resolve them against
// the canonical cache directory to reproduce the paths the cache builds.
InventoryRevision readRevision(const Statement& row, const Statement* parts, const std::filesystem::path& root) {
    InventoryRevision result;
    result.publication = row.integer(0);
    result.identity = row.text(1);
    auto& cell = result.cell;
    cell.provider = static_cast<ChartProvider>(row.integer(2));
    cell.source = resolveCacheRecordPath(root, row.textView(3));
    cell.member = row.text(4);
    cell.cell = row.text(5);
    cell.edition = row.text(6);
    cell.update = row.text(7);
    cell.fingerprint = row.text(8);
    cell.compilationScale = static_cast<std::uint32_t>(row.integer(9));
    cell.usageBand = static_cast<std::uint32_t>(row.integer(10));
    if (const auto member = row.integer(11); member >= 0) cell.archiveIndex = static_cast<std::size_t>(member);
    result.producer = row.textView(12);
    result.cell.issueDate = row.text(13);
    result.statusDetail = row.text(14);
    result.providerFingerprint = row.text(15);
    result.status = static_cast<InventoryStatus>(row.integer(16));
    result.quality = static_cast<CoverageQuality>(row.integer(17));
    result.standard = row.textView(18);
    result.horizontalCrs = row.textView(19);
    result.soundingDatum = row.text(20);
    result.elevationDatum = row.text(21);
    result.soundingUnits = row.textView(22);
    result.elevationUnits = row.textView(23);
    result.sourceBytes = static_cast<std::uint64_t>(row.integer(24));
    result.generationManifest = row.text(25);
    result.updateDate = row.text(26);
    result.qualitySummary = row.text(27);
    if (!parts) return result;
    parts->bind(1, row.integer(0));
    while (parts->row()) {
        const Bounds envelope{parts->real(0), parts->real(1), parts->real(2), parts->real(3)};
        auto geometry = parts->blob(4);
        const bool exclusion = parts->integer(5) != 0;
        if (!exclusion) cell.coverage.push_back(envelope);
        if (!geometry.empty()) result.polygons.push_back({envelope, std::move(geometry), exclusion});
    }
    parts->reset();
    return result;
}

// The stored spelling of a source. A relative path is relative to the
// working directory, like any other in-memory path.
std::string storedSource(const std::filesystem::path& root, const std::filesystem::path& source) {
    if (source.empty() || source.has_root_path()) return cacheRecordPath(root, source);
    return cacheRecordPath(root, std::filesystem::absolute(source));
}

struct RevisionWriter {
    RevisionWriter(sqlite3* database, const std::filesystem::path& cacheRoot)
        : root(cacheRoot), next(database, "UPDATE publication_sequence SET last_id=last_id+1 "
                         "WHERE singleton=1 AND last_id<9223372036854775807 RETURNING last_id"),
          row(database,
              "INSERT INTO revision(identity,provider,source,member,cell,edition,update_no,fingerprint,scale,band,"
              "archive_index,producer,issue_date,detail,provider_version,status,quality,standard,horizontal,sounding,"
              "elevation,sounding_units,elevation_units,source_bytes,generation_manifest,update_date,quality_summary,id) "
              "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)"),
          part(database, "INSERT INTO part(revision,west,south,east,north,wkb,excluded) VALUES(?,?,?,?,?,?,?)") {}

    std::filesystem::path root;
    Statement next, row, part;
    sqlite3_int64 insert(const InventoryRevision& revision, const CoveragePartSource& coverage = {}) const;
};

sqlite3_int64 RevisionWriter::insert(const InventoryRevision& revision, const CoveragePartSource& coverage) const {
    if (revision.identity.empty() || revision.cell.fingerprint.empty() || revision.cell.cell.empty()) {
        throw std::invalid_argument("Chart inventory revision is missing its identity, cell name or fingerprint");
    }
    if (!next.row()) throw std::runtime_error("Chart publication sequence exhausted");
    const auto id = next.integer(0);
    next.reset();
    const auto& cell = revision.cell;
    row.bind(1, revision.identity);
    row.bind(2, static_cast<sqlite3_int64>(cell.provider));
    row.bind(3, storedSource(root, cell.source));
    row.bind(4, cell.member);
    row.bind(5, cell.cell);
    row.bind(6, cell.edition);
    row.bind(7, cell.update);
    row.bind(8, cell.fingerprint);
    row.bind(9, static_cast<sqlite3_int64>(cell.compilationScale));
    row.bind(10, static_cast<sqlite3_int64>(cell.usageBand));
    row.bind(11, cell.archiveIndex ? static_cast<sqlite3_int64>(*cell.archiveIndex) : -1);
    row.bind(12, revision.producer);
    row.bind(13, revision.cell.issueDate);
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
    row.bind(25, portablePathText(revision.generationManifest));
    row.bind(26, revision.updateDate);
    row.bind(27, revision.qualitySummary);
    row.bind(28, id);
    row.row();
    row.reset();
    const auto writePart = [&](Bounds bounds, std::span<const std::uint8_t> wkb, bool exclusion) {
        if (!validCoverage(bounds) || wkb.size() > (32U << 20)) {
            throw std::invalid_argument("Invalid chart inventory coverage geometry");
        }
        part.bind(1, id);
        part.bind(2, bounds.west);
        part.bind(3, bounds.south);
        part.bind(4, bounds.east);
        part.bind(5, bounds.north);
        if (wkb.empty()) part.bindNull(6);
        else part.bind(6, wkb);
        part.bind(7, static_cast<sqlite3_int64>(exclusion));
        part.row();
        part.reset();
    };
    if (coverage) {
        coverage(writePart);
    } else if (revision.polygons.empty()) {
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

void bindKey(const Statement& row, const InventoryGenerationKey& key) {
    row.bind(1, key.collection);
    row.bind(2, key.identity);
    row.bind(3, key.fingerprint);
}

InventoryObservation readObservation(const Statement& row) {
    InventoryObservation result{decodeState(row.integer(0), static_cast<int>(row.integer(2))), row.text(1),
        row.text(3), row.text(4), static_cast<std::uint64_t>(row.integer(5)), row.integer(6), row.integer(7)};
    recover(result, row.text(8));
    return result;
}

std::optional<InventoryObservation> observation(sqlite3* database, const InventoryGenerationKey& key,
                                                 std::size_t dimension, std::string_view configuration) {
    const Statement row(database, "SELECT dimension,configuration,value,detail,artifact,bytes,retry_after,changed,owner "
        "FROM lifecycle WHERE collection=? AND identity=? AND fingerprint=? AND dimension=? AND configuration=?");
    bindKey(row, key);
    row.bind(4, static_cast<sqlite3_int64>(dimension));
    row.bind(5, configuration);
    if (!row.row()) return {};
    return readObservation(row);
}

void writeObservation(sqlite3* database, const InventoryGenerationKey& key, const InventoryObservation& next) {
    const Statement row(database, R"sql(
        INSERT INTO lifecycle(collection,identity,fingerprint,dimension,configuration,value,
                              detail,artifact,bytes,retry_after,changed,owner)
        VALUES(?,?,?,?,?,?,?,?,?,?,?,?)
        ON CONFLICT(collection,identity,fingerprint,dimension,configuration) DO UPDATE SET
            value=excluded.value, detail=excluded.detail, artifact=excluded.artifact, bytes=excluded.bytes,
            retry_after=excluded.retry_after, changed=excluded.changed, owner=excluded.owner
    )sql");
    bindKey(row, key);
    row.bind(4, static_cast<sqlite3_int64>(next.state.index()));
    row.bind(5, next.configuration);
    row.bind(6, static_cast<sqlite3_int64>(stateValue(next.state)));
    row.bind(7, std::string_view(next.detail).substr(0, 2048));
    row.bind(8, next.artifact.generic_string());
    row.bind(9, static_cast<sqlite3_int64>(next.bytes));
    row.bind(10, static_cast<sqlite3_int64>(next.retryAfter));
    row.bind(11, static_cast<sqlite3_int64>(std::time(nullptr)));
    row.bind(12, transient(next.state) ? std::string_view(ownStamp()) : std::string_view{});
    row.row();
}

void retireInstalled(sqlite3* database, const InventoryGenerationKey& key, std::string_view reason) {
    const Statement retire(database, "DELETE FROM head WHERE collection='installed' AND identity=?");
    retire.bind(1, key.identity);
    retire.row();
    writeObservation(database, key, {ActivationState::retired, {}, std::string(reason)});
    writeObservation(database, key, {SourceFreshness::superseded});
}

void applyObservation(sqlite3* database, const InventoryGenerationKey& key,
                      const InventoryObservation& next, bool observedRelief = false) {
    const auto dimension = next.state.index();
    const bool portrayal = std::holds_alternative<PortrayalState>(next.state);
    const bool relief = std::holds_alternative<ReliefState>(next.state);
    if (key.collection.empty() || key.identity.empty() || (key.fingerprint.empty() && dimension > 1) ||
        (portrayal && next.configuration.empty()) || (!portrayal && !relief && !next.configuration.empty()) ||
        next.artifact.is_absolute() || std::ranges::find(next.artifact, std::filesystem::path("..")) != next.artifact.end() ||
        next.bytes > static_cast<std::uint64_t>(std::numeric_limits<sqlite3_int64>::max()) || next.retryAfter < 0) {
        throw std::invalid_argument("Invalid chart inventory lifecycle observation");
    }
    if (const auto* activation = std::get_if<ActivationState>(&next.state);
        activation && oneOf(*activation, {ActivationState::active, ActivationState::retired, ActivationState::collectible})) {
        throw std::invalid_argument("Activation and collection follow the inventory head");
    }
    static_cast<void>(lifecycleStateName(next.state));
    const auto old = observation(database, key, dimension, next.configuration);
    // The relief loader reports what has actually happened to a pinned
    // generation. Its asynchronous queue can coalesce the preceding pending
    // event into an observed result before either event reaches SQLite.
    if (!(observedRelief && !old && next.state != LifecycleState{ReliefState::notRequested}) &&
        !allowed(old ? old->state : decodeState(dimension, 0), next.state)) {
        throw std::invalid_argument("Illegal chart inventory " + std::string(lifecycleDimension(next.state)) + " transition");
    }
    if (old && old->state == next.state && old->detail == next.detail && old->artifact == next.artifact &&
        old->bytes == next.bytes && old->retryAfter == next.retryAfter) return;
    writeObservation(database, key, next);
    if ((portrayal || relief) && !transient(next.state)) {
        const Statement trim(database, R"sql(
            DELETE FROM lifecycle WHERE collection=?1 AND identity=?2 AND fingerprint=?3 AND dimension=?4
            AND configuration IN (
                SELECT configuration FROM lifecycle WHERE collection=?1 AND identity=?2 AND fingerprint=?3
                AND dimension=?4 AND owner='' AND configuration<>?5
                ORDER BY changed DESC,configuration LIMIT -1 OFFSET 63
            )
        )sql");
        bindKey(trim, key);
        trim.bind(4, static_cast<sqlite3_int64>(dimension));
        trim.bind(5, next.configuration);
        trim.row();
    }
}

bool referencedBundle(sqlite3* database, std::string_view fingerprint) {
    const Statement row(database, "SELECT 1 FROM revision r JOIN head h ON (r.id=h.active OR r.id=h.previous) "
                                 "WHERE h.collection='installed' AND r.fingerprint=? AND r.generation_manifest<>'' LIMIT 1");
    row.bind(1, fingerprint);
    return row.row();
}

void setHead(sqlite3* database, const RevisionWriter& writer, std::string_view collection, const InventoryRevision& revision,
             const CoveragePartSource& coverage = {}) {
    if (collection == "installed") {
        const Statement old(database, "SELECT r.fingerprint FROM head h JOIN revision r ON r.id=h.active "
                                      "WHERE h.collection='installed' AND h.identity=?");
        old.bind(1, revision.identity);
        if (old.row() && old.text(0) != revision.cell.fingerprint) {
            const InventoryGenerationKey retired{"installed", revision.identity, old.text(0)};
            writeObservation(database, retired, {ActivationState::retired});
            writeObservation(database, retired, {SourceFreshness::superseded});
        }
        const InventoryGenerationKey published{"installed", revision.identity, revision.cell.fingerprint};
        writeObservation(database, published, {ActivationState::active, {}, {}, revision.generationManifest});
        writeObservation(database, published, {SourceAvailability::local, {}, {}, {}, revision.sourceBytes});
    }
    // Publishing one cell can orphan only its former rollback revision.
    // A full inventory sweep here makes regional imports quadratic.
    sqlite3_int64 displaced{};
    {
        const Statement previous(database, "SELECT previous FROM head WHERE collection=? AND identity=?");
        previous.bind(1, collection);
        previous.bind(2, revision.identity);
        if (previous.row()) displaced = previous.integer(0);
    }
    const auto id = writer.insert(revision, coverage);
    const Statement write(database, "INSERT INTO head(collection,identity,active) VALUES(?,?,?) "
                                    "ON CONFLICT(collection,identity) DO UPDATE SET previous=active,active=excluded.active");
    write.bind(1, collection);
    write.bind(2, revision.identity);
    write.bind(3, id);
    write.row();
    if (displaced) {
        const Statement retire(database, "DELETE FROM revision WHERE id=?1 "
            "AND NOT EXISTS(SELECT 1 FROM head WHERE active=?1) "
            "AND NOT EXISTS(SELECT 1 FROM head WHERE previous=?1)");
        retire.bind(1, displaced);
        retire.row();
    }
}

} // namespace

std::string_view lifecycleDimension(const LifecycleState& state) {
    return dimensions.at(state.index());
}

std::string_view lifecycleStateName(const LifecycleState& state) {
    const auto value = stateValue(state);
    if (value < 0 || value >= 8 || names[state.index()][value].empty()) {
        throw std::invalid_argument("Invalid chart inventory lifecycle state");
    }
    return names[state.index()][value];
}

namespace {

std::filesystem::path withoutTrailingSeparator(std::filesystem::path directory) {
    if (!directory.has_filename() && directory.has_relative_path()) directory = directory.parent_path();
    return directory;
}

// The cache directory as callers name it, which may pass through a link.
// It is not normalized: "link/.." names the parent of the link's target.
std::filesystem::path absoluteDirectory(const std::filesystem::path& directory) {
    std::error_code error;
    auto absolute = std::filesystem::absolute(directory.empty() ? std::filesystem::path(".") : directory, error);
    return error ? directory : withoutTrailingSeparator(std::move(absolute));
}

// The directory that relative sources name. The cache builds its paths from
// the canonical directory, so resolving against it reproduces them exactly.
std::filesystem::path canonicalDirectory(const std::filesystem::path& directory) {
    auto absolute = absoluteDirectory(directory);
    std::error_code error;
    auto canonical = std::filesystem::weakly_canonical(absolute, error);
    return error ? absolute.lexically_normal() : withoutTrailingSeparator(std::move(canonical));
}

} // namespace

struct InventoryStore::Impl {
    explicit Impl(const std::filesystem::path& path, bool readOnly)
        : cacheDirectory(path.parent_path()), named(absoluteDirectory(path.parent_path())),
          root(canonicalDirectory(path.parent_path())) {
        if (!readOnly && !path.parent_path().empty()) std::filesystem::create_directories(path.parent_path());
        database = sqlite::open(chart::platform::utf8(path).c_str(), readOnly ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, "Open chart inventory");
        auto* handle = database.get();
        sqlite3_busy_timeout(handle, 5000);
        const auto current = [&] {
            const Statement read(handle, "PRAGMA user_version");
            if (!read.row()) throw std::runtime_error("Cannot read chart inventory version");
            const auto version = read.integer(0);
            if (version == schemaVersion) return true;
            if (version == 0) {
                const Statement objects(handle, "SELECT 1 FROM sqlite_schema LIMIT 1");
                const Statement app(handle, "PRAGMA application_id");
                if (!objects.row() && app.row() && app.integer(0) == 0) return false;
            }
            throw std::runtime_error("Unsupported chart inventory version in " + path.string() +
                                     ". Use a fresh cache directory and prepare current chart sources.");
        };
        const bool ready = current();
        if (readOnly) {
            if (!ready) throw std::runtime_error("Empty chart pack inventory");
            execute(handle, "PRAGMA query_only=ON; PRAGMA cache_size=-256");
            return;
        }
        execute(handle, "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; PRAGMA foreign_keys=ON; PRAGMA cache_size=-2048");
        if (ready) return;
        Transaction schema(handle);
        if (current()) return; // Another opener initialized the empty file.
        execute(handle, R"sql(
            CREATE TABLE revision(
                id INTEGER PRIMARY KEY, identity TEXT NOT NULL, provider INTEGER NOT NULL, source TEXT NOT NULL,
                member TEXT NOT NULL, cell TEXT NOT NULL, edition TEXT NOT NULL, update_no TEXT NOT NULL,
                fingerprint TEXT NOT NULL, scale INTEGER NOT NULL, band INTEGER NOT NULL, archive_index INTEGER NOT NULL,
                producer TEXT NOT NULL, issue_date TEXT NOT NULL, detail TEXT NOT NULL, provider_version TEXT NOT NULL,
                status INTEGER NOT NULL, quality INTEGER NOT NULL, standard TEXT NOT NULL, horizontal TEXT NOT NULL,
                sounding TEXT NOT NULL, elevation TEXT NOT NULL, sounding_units TEXT NOT NULL,
                elevation_units TEXT NOT NULL, source_bytes INTEGER NOT NULL, generation_manifest TEXT NOT NULL DEFAULT '',
                update_date TEXT NOT NULL DEFAULT '', quality_summary TEXT NOT NULL DEFAULT '');
            CREATE TABLE head(
                collection TEXT NOT NULL, identity TEXT NOT NULL,
                active INTEGER NOT NULL REFERENCES revision(id), previous INTEGER REFERENCES revision(id),
                PRIMARY KEY(collection,identity));
            CREATE INDEX head_active ON head(active,collection);
            CREATE INDEX head_previous ON head(previous) WHERE previous IS NOT NULL;
            CREATE TABLE catalogue(collection TEXT PRIMARY KEY, fingerprint TEXT NOT NULL);
            CREATE TABLE part(
                id INTEGER PRIMARY KEY, revision INTEGER NOT NULL REFERENCES revision(id) ON DELETE CASCADE,
                west REAL NOT NULL, south REAL NOT NULL, east REAL NOT NULL, north REAL NOT NULL, wkb BLOB,
                excluded INTEGER NOT NULL);
            CREATE INDEX part_revision ON part(revision);
            CREATE VIRTUAL TABLE spatial_parts USING rtree(id,west,east,south,north);
            CREATE TRIGGER index_part AFTER INSERT ON part WHEN new.excluded=0 BEGIN
                INSERT INTO spatial_parts VALUES(new.id,new.west,new.east,new.south,new.north);
            END;
            CREATE TRIGGER unindex_part AFTER DELETE ON part BEGIN
                DELETE FROM spatial_parts WHERE id=old.id;
            END;
            CREATE INDEX revision_source_version ON revision(source,member,fingerprint);
            CREATE INDEX revision_fingerprint ON revision(fingerprint);
            CREATE TABLE lifecycle(
                collection TEXT NOT NULL, identity TEXT NOT NULL, fingerprint TEXT NOT NULL,
                dimension INTEGER NOT NULL CHECK(dimension BETWEEN 0 AND 6), configuration TEXT NOT NULL,
                value INTEGER NOT NULL CHECK(value BETWEEN 0 AND 7), detail TEXT NOT NULL,
                artifact TEXT NOT NULL, bytes INTEGER NOT NULL CHECK(bytes>=0),
                retry_after INTEGER NOT NULL, changed INTEGER NOT NULL, owner TEXT NOT NULL,
                PRIMARY KEY(collection,identity,fingerprint,dimension,configuration)) WITHOUT ROWID;
            CREATE INDEX lifecycle_generation ON lifecycle(fingerprint);
            CREATE TABLE publication_sequence(
                singleton INTEGER PRIMARY KEY CHECK(singleton=1), last_id INTEGER NOT NULL);
            INSERT INTO publication_sequence VALUES(1,0);
        )sql");
        execute(handle, ("PRAGMA user_version=" + std::to_string(schemaVersion)).c_str());
        schema.commit();
    }

    // Progress reports leave the WAL unsynchronized. Every other write first
    // restores FULL and fails rather than publish or withdraw charts without.
    sqlite3* durable() {
        if (relaxed) {
            execute(database.get(), "PRAGMA synchronous=FULL");
            relaxed = false;
        }
        return database.get();
    }

    sqlite::Connection database{nullptr, sqlite3_close};
    std::filesystem::path cacheDirectory;
    // Writers recognize sources inside the cache through either directory.
    std::filesystem::path named;
    // Canonical cache directory for sources stored relative to the cache.
    std::filesystem::path root;
    mutable std::mutex mutex;
    bool relaxed{};
};

InventoryStore::InventoryStore(const std::filesystem::path& database, bool readOnly)
    : impl_(std::make_unique<Impl>(database, readOnly)) {}
InventoryStore::~InventoryStore() = default;

std::optional<InventoryRevision> InventoryStore::active(std::string_view collection, std::string_view identity,
                                                       bool includeCoverage) const {
    const std::scoped_lock lock(impl_->mutex);
    auto* database = impl_->database.get();
    const auto query = std::string("SELECT ") + revisionColumns +
        " FROM head h JOIN revision r ON r.id=h.active WHERE h.collection=? AND h.identity=?" + currentProductSql();
    const Statement row(database, query.c_str());
    row.bind(1, collection);
    row.bind(2, identity);
    if (!row.row()) return {};
    if (!includeCoverage) return readRevision(row, nullptr, impl_->root);
    const Statement parts(database, polygonQuery);
    return readRevision(row, &parts, impl_->root);
}

std::vector<InventoryRevision> InventoryStore::candidates(std::string_view collection, Bounds view,
                                                          std::optional<ChartProvider> provider,
                                                          InventoryCoverage coverage) const {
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
        WHERE h.collection=?9
    )sql" + currentProductSql() + (provider ? " AND r.provider=?10" : "") + " ORDER BY h.identity";
    const Statement rows(database, query.c_str());
    rows.bind(1, view.east);
    rows.bind(2, view.west);
    rows.bind(3, view.east - 360);
    rows.bind(4, view.west - 360);
    rows.bind(5, view.east + 360);
    rows.bind(6, view.west + 360);
    rows.bind(7, view.north);
    rows.bind(8, view.south);
    rows.bind(9, collection);
    if (provider) rows.bind(10, static_cast<sqlite3_int64>(*provider));
    std::vector<InventoryRevision> result;
    std::optional<Statement> parts;
    if (coverage != InventoryCoverage::none)
        parts.emplace(database, coverage == InventoryCoverage::bounds ? boundsQuery : polygonQuery);
    while (rows.row()) result.push_back(readRevision(rows, parts ? &*parts : nullptr, impl_->root));
    return result;
}

std::vector<InstalledChartGeneration> InventoryStore::installedGenerations(
        std::stop_token stop, bool* skippedObsoleteOsea) const {
    checkStop(stop);
    const std::scoped_lock lock(impl_->mutex);
    // Report incompatible heads in the same snapshot without exposing them
    // to offline discovery or scanning the inventory a second time.
    const Statement rows(impl_->database.get(),
        "SELECT r.provider,h.identity,r.generation_manifest," + currentProductPredicate() + R"sql(
        FROM head h JOIN revision r ON r.id=h.active
        WHERE h.collection='installed' AND r.generation_manifest<>''
        ORDER BY h.identity
    )sql");
    std::vector<InstalledChartGeneration> result;
    if (skippedObsoleteOsea) *skippedObsoleteOsea = false;
    while (rows.row()) {
        checkStop(stop);
        if (!rows.integer(3)) {
            if (skippedObsoleteOsea) *skippedObsoleteOsea = true;
            continue;
        }
        result.push_back({static_cast<ChartProvider>(rows.integer(0)), rows.text(1), rows.text(2)});
    }
    return result;
}

void InventoryStore::refreshCatalogue(std::string_view collection, std::string_view fingerprint,
                                      const std::function<std::vector<InventoryRevision>()>& build,
                                      std::stop_token stop, bool retainWithdrawals) {
    checkStop(stop);
    {
        const std::scoped_lock lock(impl_->mutex);
        const Statement seen(impl_->database.get(), "SELECT fingerprint FROM catalogue WHERE collection=?");
        seen.bind(1, collection);
        if (seen.row() && seen.text(0) == fingerprint) return;
    }
    replaceCatalogue(collection, fingerprint, build(), stop, retainWithdrawals);
}

void InventoryStore::replaceCatalogue(std::string_view collection, std::string_view fingerprint,
                                      std::span<const InventoryRevision> records, std::stop_token stop,
                                      bool retainWithdrawals) {
    const std::scoped_lock lock(impl_->mutex);
    auto* database = impl_->durable();
    Transaction update(database);
    {
        const Statement seen(database, "SELECT fingerprint FROM catalogue WHERE collection=?");
        seen.bind(1, collection);
        if (seen.row() && seen.text(0) == fingerprint) return;
    }
    std::vector<InventoryRevision> withdrawn;
    if (retainWithdrawals) {
        std::unordered_set<std::string_view> advertised;
        for (const auto& record : records) advertised.insert(record.identity);
        const auto query = std::string("SELECT ") + revisionColumns +
            " FROM head h JOIN revision r ON r.id=h.active WHERE h.collection=?";
        const Statement old(database, query.c_str());
        old.bind(1, collection);
        const Statement parts(database, polygonQuery);
        while (old.row()) {
            checkStop(stop);
            if (advertised.contains(old.text(1))) continue;
            auto record = readRevision(old, &parts, impl_->root);
            record.status = InventoryStatus::withdrawn;
            record.statusDetail = "Removed from the provider catalogue";
            withdrawn.push_back(std::move(record));
        }
    }
    const Statement remove(database, "DELETE FROM head WHERE collection=?");
    remove.bind(1, collection);
    remove.row();
    const RevisionWriter writer(database, impl_->named);
    const Statement write(database, "INSERT INTO head(collection,identity,active) VALUES(?,?,?)");
    const auto install = [&](const InventoryRevision& record) {
        checkStop(stop);
        const auto id = writer.insert(record);
        write.bind(1, collection);
        write.bind(2, record.identity);
        write.bind(3, id);
        write.row();
        write.reset();
    };
    for (const auto& record : records) install(record);
    for (const auto& record : withdrawn) install(record);
    const Statement stamp(database, "INSERT INTO catalogue VALUES(?,?) "
                                   "ON CONFLICT(collection) DO UPDATE SET fingerprint=excluded.fingerprint");
    stamp.bind(1, collection);
    stamp.bind(2, fingerprint);
    stamp.row();
    removeUnreferenced(database);
    checkStop(stop);
    update.commit();
}

bool InventoryStore::activate(std::string_view collection, const InventoryRevision& revision,
                              std::string_view expected, std::stop_token stop) {
    const std::scoped_lock lock(impl_->mutex);
    auto* database = impl_->durable();
    Transaction update(database);
    const Statement current(database, "SELECT r.fingerprint FROM head h JOIN revision r ON r.id=h.active "
                                      "WHERE h.collection=? AND h.identity=?" + currentProductSql());
    current.bind(1, collection);
    current.bind(2, revision.identity);
    const bool exists = current.row();
    const auto old = exists ? current.text(0) : std::string{};
    if (old != expected) return false;
    if (old == revision.cell.fingerprint) return true;
    checkStop(stop);
    setHead(database, RevisionWriter(database, impl_->named), collection, revision);
    checkStop(stop);
    update.commit();
    return true;
}

bool InventoryStore::activateGeneration(const InventoryRevision& revision, std::int64_t expectedPublication,
                                        std::stop_token stop, const CoveragePartSource& coverage,
                                        std::span<const InventoryObservation> pending) {
    const Activation cell{revision, expectedPublication, coverage, pending};
    return activateGroup({&cell, 1}, stop);
}

bool InventoryStore::activateGroup(std::span<const Activation> group, std::stop_token stop) {
    if (group.empty()) return true;
    const std::scoped_lock lock(impl_->mutex);
    auto* database = impl_->durable();
    Transaction update(database);
    const RevisionWriter writer(database, impl_->named);
    const Statement current(database, "SELECT r.id,r.fingerprint,r.generation_manifest "
        "FROM head h JOIN revision r ON r.id=h.active WHERE h.collection='installed' AND h.identity=?" + currentProductSql());
    for (const auto& [revision, expectedPublication, coverage, pending] : group) {
        checkStop(stop);
        if (revision.generationManifest.empty() || revision.status != InventoryStatus::prepared ||
            revision.generationManifest.is_absolute()) {
            throw std::invalid_argument("A prepared generation requires a relative publication manifest");
        }
        current.bind(1, revision.identity);
        const auto exists = current.row();
        if ((exists ? current.integer(0) : 0) != expectedPublication) return false;
        const bool unchanged = exists && current.text(1) == revision.cell.fingerprint && !current.text(2).empty();
        current.reset();
        if (unchanged) continue;
        const InventoryGenerationKey key{"installed", revision.identity, revision.cell.fingerprint};
        for (const auto& next : pending) applyObservation(database, key, next);
        if (const auto state = observation(database, key, LifecycleState{ActivationState::staged}.index(), {});
            state && state->state != LifecycleState{ActivationState::validated}) {
            throw std::logic_error("A staged chart generation must be validated before activation");
        }
        setHead(database, writer, "installed", revision, coverage);
    }
    checkStop(stop);
    update.commit();
    return true;
}

bool InventoryStore::withdraw(std::string_view identity, std::string_view reason) {
    const std::scoped_lock lock(impl_->mutex);
    auto* database = impl_->durable();
    Transaction update(database);
    InventoryGenerationKey key{"installed", std::string(identity), {}};
    {
        const Statement head(database, "SELECT r.fingerprint FROM head h JOIN revision r ON r.id=h.active "
                                       "WHERE h.collection='installed' AND h.identity=?");
        head.bind(1, identity);
        if (!head.row()) return false;
        key.fingerprint = head.text(0);
    }
    retireInstalled(database, key, reason);
    removeUnreferenced(database);
    update.commit();
    return true;
}

bool InventoryStore::reconcileLocalArchive(const std::filesystem::path& source, std::string_view fingerprint,
                                            const std::unordered_set<std::string_view>& members, std::stop_token stop) {
    if (members.empty() || fingerprint.empty()) throw std::invalid_argument("Missing validated ENC archive members");
    const std::scoped_lock lock(impl_->mutex);
    auto* database = impl_->durable();
    Transaction update(database);
    std::vector<InventoryGenerationKey> removed;
    std::size_t validated{};
    {
        const Statement rows(database, "SELECT h.identity,r.member,r.fingerprint,r.generation_manifest "
            "FROM head h JOIN revision r ON r.id=h.active "
            "WHERE h.collection='installed' AND r.provider=? AND r.source=? AND r.archive_index>=0");
        rows.bind(1, static_cast<sqlite3_int64>(ChartProvider::local));
        rows.bind(2, storedSource(impl_->named, source));
        while (rows.row()) {
            checkStop(stop);
            if (!members.contains(rows.text(1))) {
                removed.push_back({"installed", rows.text(0), rows.text(2)});
                continue;
            }
            if (rows.text(2) != fingerprint || rows.text(3).empty()) return false;
            ++validated;
        }
    }
    if (validated != members.size()) return false;
    for (const auto& key : removed) {
        checkStop(stop);
        retireInstalled(database, key, "Removed from the validated replacement archive");
    }
    // Also records that pre-generation rows from this archive no longer
    // constitute a fallback for members with no installed head.
    const Statement stamp(database, "INSERT INTO catalogue VALUES(?,?) "
        "ON CONFLICT(collection) DO UPDATE SET fingerprint=excluded.fingerprint WHERE fingerprint<>excluded.fingerprint");
    stamp.bind(1, "local-archive:" + storedSource(impl_->named, source));
    stamp.bind(2, fingerprint);
    stamp.row();
    if (!removed.empty()) removeUnreferenced(database);
    checkStop(stop);
    update.commit();
    return true;
}

bool InventoryStore::generationProtected(std::string_view fingerprint) const {
    const std::scoped_lock lock(impl_->mutex);
    return referencedBundle(impl_->database.get(), fingerprint);
}

bool InventoryStore::rollback(std::string_view collection, std::string_view identity, std::string_view failed) {
    const std::scoped_lock lock(impl_->mutex);
    auto* database = impl_->durable();
    Transaction update(database);
    const Statement previous(database, "SELECT r.fingerprint,r.generation_manifest FROM head h JOIN revision r "
        "ON r.id=h.previous WHERE h.collection=? AND h.identity=?" + currentProductSql());
    previous.bind(1, collection);
    previous.bind(2, identity);
    if (!previous.row()) return false;
    const Statement revert(database, "UPDATE head SET active=previous,previous=NULL WHERE collection=? AND identity=? "
        "AND previous IS NOT NULL AND (SELECT fingerprint FROM revision WHERE id=active)=?");
    revert.bind(1, collection);
    revert.bind(2, identity);
    revert.bind(3, failed);
    revert.row();
    if (!sqlite3_changes(database)) return false;
    if (collection == "installed") {
        writeObservation(database, {"installed", std::string(identity), std::string(failed)},
                         {ActivationState::failed, {}, "Publication rolled back"});
        const InventoryGenerationKey restored{"installed", std::string(identity), previous.text(0)};
        writeObservation(database, restored, {ActivationState::active, {}, {}, previous.text(1)});
        writeObservation(database, restored,
                         {SourceFreshness::outdated, {}, "Using the previous publication after rollback"});
    }
    removeUnreferenced(database);
    update.commit();
    return true;
}

void InventoryStore::recordState(const InventoryGenerationKey& key, const InventoryObservation& next) {
    recordState(key, next, false);
}

void InventoryStore::recordState(const InventoryGenerationKey& key, const InventoryObservation& next,
                                 bool observedRelief) {
    const std::scoped_lock lock(impl_->mutex);
    auto* database = impl_->database.get();
    // A cell reports about nine progress states before its activation. They
    // need no WAL sync each: the next synchronized commit, at the latest the
    // activation, makes them durable. A power loss can drop only the reports
    // made since the last synchronized commit.
    if (!impl_->relaxed) {
        impl_->relaxed = true;
        execute(database, "PRAGMA synchronous=NORMAL");
    }
    Transaction update(database);
    applyObservation(database, key, next, observedRelief);
    update.commit();
}

void InventoryStore::recordPreparedPortrayal(const InventoryGenerationKey& key, std::string_view configuration,
                                            const std::filesystem::path& artifact) {
    {
        const std::scoped_lock lock(impl_->mutex);
        const auto old = observation(impl_->database.get(), key, LifecycleState{PortrayalState::prepared}.index(),
                                     configuration);
        if (old && old->state == LifecycleState{PortrayalState::prepared} && old->artifact == artifact) return;
    }
    std::error_code error;
    const auto bytes = std::filesystem::file_size(impl_->cacheDirectory / artifact, error);
    recordState(key, {PortrayalState::prepared, std::string(configuration), {}, artifact, error ? 0 : bytes});
}

void InventoryStore::recordRelief(const DatasetVersionRef& version, const InventoryObservation& next) {
    if (!std::holds_alternative<ReliefState>(next.state)) throw std::invalid_argument("Invalid relief lifecycle state");
    std::string identity;
    {
        const std::scoped_lock lock(impl_->mutex);
        const Statement row(impl_->database.get(), "SELECT h.identity FROM head h JOIN revision r ON "
            "(r.id=h.active OR r.id=h.previous) WHERE h.collection='installed' AND r.source=? AND r.member=? "
            "AND r.fingerprint=? LIMIT 1");
        row.bind(1, absolutePathText(version.source)
                        ? cacheRecordPath(impl_->named, pathFromPortableText(version.source)) : version.source);
        row.bind(2, version.member);
        row.bind(3, version.fingerprint);
        if (!row.row()) return;
        identity = row.text(0);
    }
    recordState({"installed", std::move(identity), version.fingerprint}, next, true);
}

namespace {

std::int64_t cachedAccessTime(const std::filesystem::path& path) {
    chart::platform::FileInfo file{};
    return chart::platform::stat(path, &file) == 0 ? file.st_atim.tv_sec : 0;
}

bool newerAdvertisedVersion(std::string_view edition, std::string_view update, const ChartInventoryCell& installed) {
    const auto number = [](std::string_view text) -> std::optional<unsigned> {
        if (text.empty()) return {};
        unsigned value{};
        const auto end = text.data() + text.size();
        const auto parsed = std::from_chars(text.data(), end, value);
        if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
        return value;
    };
    const auto advertisedEdition = number(edition);
    const auto installedEdition = number(installed.edition);
    if (!advertisedEdition || !installedEdition) return false;
    if (*advertisedEdition != *installedEdition) return *advertisedEdition > *installedEdition;
    const auto advertisedUpdate = number(update);
    const auto installedUpdate = number(installed.update);
    return advertisedUpdate && installedUpdate && *advertisedUpdate > *installedUpdate;
}

bool unleased(const std::filesystem::path& cache, std::string_view fingerprint) {
    if (!datasetGenerationFingerprint(fingerprint)) return false;
    const int descriptor = openDatasetGenerationLease(cache / generationDirectory / fingerprint);
    if (descriptor < 0) return false;
    const bool free = chart::platform::flock(descriptor, LOCK_EX | LOCK_NB) == 0;
    chart::platform::close(descriptor);
    return free;
}

} // namespace

std::vector<InventoryLifecycle> InventoryStore::lifecycle(std::string_view collection, std::string_view identity,
                                                          std::size_t limit) const {
    const std::scoped_lock lock(impl_->mutex);
    auto* database = impl_->database.get();
    const Statement keys(database, R"sql(
        SELECT collection,identity,fingerprint FROM (
            SELECT h.collection,h.identity,r.fingerprint FROM head h JOIN revision r ON (r.id=h.active OR r.id=h.previous)
            WHERE (?1='' OR h.collection=?1) AND (?2='' OR h.identity=?2)
            UNION
            SELECT collection,identity,fingerprint FROM lifecycle
            WHERE (?1='' OR collection=?1) AND (?2='' OR identity=?2)
        ) ORDER BY collection,identity,fingerprint LIMIT ?3
    )sql");
    keys.bind(1, collection);
    keys.bind(2, identity);
    keys.bind(3, static_cast<sqlite3_int64>(std::min<std::size_t>(limit, 1000)));
    const auto revisionQuery = std::string("SELECT ") + revisionColumns +
        ",r.id=h.active FROM head h JOIN revision r ON (r.id=h.active OR r.id=h.previous) "
        "WHERE h.collection=? AND h.identity=? AND r.fingerprint=? ORDER BY r.id=h.active DESC LIMIT 1";
    std::vector<InventoryLifecycle> result;
    while (keys.row()) {
        InventoryLifecycle entry{{keys.text(0), keys.text(1), keys.text(2)}, {}, {}, 0, false};
        const Statement revision(database, revisionQuery.c_str());
        bindKey(revision, entry.key);
        const bool referenced = revision.row();
        if (referenced) {
            const Statement parts(database, polygonQuery);
            entry.revision = readRevision(revision, &parts, impl_->root);
        }
        const Statement rows(database, "SELECT dimension,configuration,value,detail,artifact,bytes,retry_after,changed,"
            "owner FROM lifecycle WHERE collection=? AND identity=? AND fingerprint=? ORDER BY dimension,configuration");
        bindKey(rows, entry.key);
        while (rows.row()) {
            auto item = readObservation(rows);
            if (const auto* activation = std::get_if<ActivationState>(&item.state);
                activation && oneOf(*activation, {ActivationState::retired, ActivationState::failed}) &&
                !referenced && !referencedBundle(database, entry.key.fingerprint) &&
                unleased(impl_->cacheDirectory, entry.key.fingerprint)) item.state = ActivationState::collectible;
            if (!item.artifact.empty()) {
                const auto artifact = impl_->cacheDirectory / item.artifact;
                entry.lastAccess = std::max(entry.lastAccess, cachedAccessTime(artifact));
                std::error_code error;
                if (item.state == LifecycleState{PortrayalState::prepared} &&
                    !std::filesystem::is_regular_file(artifact, error)) {
                    item.state = PortrayalState::invalidated;
                    item.detail = "Prepared mesh was evicted or is unavailable";
                }
            }
            entry.observations.push_back(std::move(item));
        }
        const auto setDefault = [&](LifecycleState state) {
            if (std::ranges::none_of(entry.observations, [&](const auto& item) {
                return item.state.index() == state.index();
            })) entry.observations.push_back({state});
        };
        if (referenced && entry.key.collection == "installed") {
            setDefault(SourceAvailability::local);
            setDefault(revision.integer(28) ? ActivationState::active : ActivationState::retired);
            if (!entry.revision->generationManifest.empty()) {
                auto mesh = entry.revision->generationManifest;
                mesh.replace_extension(".mesh");
                std::error_code error;
                const auto bytes = std::filesystem::file_size(impl_->cacheDirectory / mesh, error);
                if (!error) {
                    entry.lastAccess = std::max(entry.lastAccess, cachedAccessTime(impl_->cacheDirectory / mesh));
                    if (std::ranges::none_of(entry.observations, [](const auto& item) {
                        return std::holds_alternative<PortrayalState>(item.state);
                    })) entry.observations.push_back({PortrayalState::prepared, "published", {}, mesh, bytes});
                }
            }
            const Statement remote(database, "SELECT r.status,r.edition,r.update_no FROM head h JOIN revision r ON r.id=h.active "
                                             "WHERE h.collection<>'installed' AND h.identity=? AND r.provider=?");
            remote.bind(1, entry.key.identity);
            remote.bind(2, static_cast<sqlite3_int64>(entry.revision->cell.provider));
            bool updateAvailable = false;
            while (remote.row()) {
                entry.withdrawn |= remote.integer(0) == static_cast<sqlite3_int64>(InventoryStatus::withdrawn);
                updateAvailable |= newerAdvertisedVersion(remote.text(1), remote.text(2), entry.revision->cell);
            }
            if (entry.withdrawn && entry.revision->cell.provider != ChartProvider::noaa) {
                const auto seen = std::ranges::find_if(entry.observations, [](const auto& item) {
                    return std::holds_alternative<SourceFreshness>(item.state);
                });
                if (seen == entry.observations.end()) setDefault(SourceFreshness::outdated);
                else if (oneOf(std::get<SourceFreshness>(seen->state),
                               {SourceFreshness::current, SourceFreshness::publisherCurrencyUnknown})) {
                    seen->state = SourceFreshness::outdated;
                }
            } else if (!entry.withdrawn && updateAvailable) {
                const auto seen = std::ranges::find_if(entry.observations, [](const auto& item) {
                    return std::holds_alternative<SourceFreshness>(item.state);
                });
                if (seen == entry.observations.end()) setDefault(SourceFreshness::updateAvailable);
                else if (oneOf(std::get<SourceFreshness>(seen->state),
                               {SourceFreshness::unchecked, SourceFreshness::current, SourceFreshness::outdated,
                                SourceFreshness::publisherCurrencyUnknown})) {
                    seen->state = SourceFreshness::updateAvailable;
                }
            }
        } else if (entry.revision) {
            entry.withdrawn = entry.revision->status == InventoryStatus::withdrawn;
            setDefault(SourceAvailability::advertised);
        }
        setDefault(SourceFreshness::unchecked);
        setDefault(IngestionState::notStarted);
        setDefault(PortrayalState::notPrepared);
        setDefault(ReliefState::notRequested);
        setDefault(AccessState::unrestricted);
        result.push_back(std::move(entry));
    }
    return result;
}

void InventoryStore::forgetGenerationObservations(std::string_view fingerprint) {
    if (fingerprint.empty()) throw std::invalid_argument("A collected chart generation needs a fingerprint");
    const std::scoped_lock lock(impl_->mutex);
    const Statement remove(impl_->durable(), R"sql(
        DELETE FROM lifecycle WHERE fingerprint=?1 AND collection='installed' AND NOT EXISTS(
            SELECT 1 FROM head h JOIN revision r ON (r.id=h.active OR r.id=h.previous)
            WHERE h.collection='installed' AND r.fingerprint=?1 AND r.generation_manifest<>''
        )
    )sql");
    remove.bind(1, fingerprint);
    remove.row();
}

} // namespace chart
