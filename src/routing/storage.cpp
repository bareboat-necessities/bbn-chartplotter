#include "mesh.hpp"
#include "compact_store.hpp"
#include "facade/scene.hpp"
#include "charts/charts.hpp"
#include "charts/feature_store.hpp"
#include "charts/pack_roots.hpp"
#include "sqlite/sqlite.hpp"
#include "util/xxhash64.hpp"
#include <ogr_geometry.h>
#include <cstdlib>
#include <set>
#include <cmath>
#include <format>

namespace chart_api::chart {
namespace {
namespace fs = std::filesystem;
fs::path userFile(const StorageOptions &o) {
    if (!o.navigationDatabase.empty())
        return o.navigationDatabase;
#ifdef _WIN32
    if (auto base = std::getenv("LOCALAPPDATA"); base && *base)
        return fs::path(base) / "bbn-chartplotter" / "navigation.sqlite";
#endif
    if (auto base = std::getenv("XDG_DATA_HOME"); base && fs::path(base).is_absolute())
        return fs::path(base) / "chartplotter" / "navigation.sqlite";
    if (auto home = std::getenv("HOME"); home && *home)
        return fs::path(home) / ".local/share/chartplotter/navigation.sqlite";
    throw std::runtime_error("No user data directory");
}

sqlite::Connection open(const fs::path &file) {
    if (!file.parent_path().empty())
        fs::create_directories(file.parent_path());
    auto name = file.u8string();
    auto db = sqlite::open(reinterpret_cast<const char *>(name.c_str()), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    sqlite3_busy_timeout(db.get(), 500);
    return db;
}

sqlite::Connection navigation(const StorageOptions &options) {
    auto db = open(userFile(options));
    sqlite::execute(db.get(), R"(
      CREATE TABLE IF NOT EXISTS profiles_v1(name TEXT PRIMARY KEY,length REAL,beam REAL,draft REAL,air REAL,
        ukc REAL,overhead REAL,lateral REAL,turn REAL,speed REAL,position_error REAL,chart_error REAL,
        depth_error REAL,height_error REAL,squat REAL,motion REAL);
      CREATE TABLE IF NOT EXISTS access_v1(name TEXT PRIMARY KEY,openings INTEGER,locks INTEGER);
      CREATE TABLE IF NOT EXISTS tracking_v1(name TEXT PRIMARY KEY,cross_track REAL NOT NULL);
      CREATE TABLE IF NOT EXISTS estimates_v1(name TEXT PRIMARY KEY,marks INTEGER NOT NULL);
      CREATE TABLE IF NOT EXISTS profile_settings(
        id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL UNIQUE, revision INTEGER NOT NULL DEFAULT 1,
        active INTEGER NOT NULL DEFAULT 0, mode INTEGER NOT NULL DEFAULT 0,
        tides INTEGER NOT NULL DEFAULT 0, currents INTEGER NOT NULL DEFAULT 0);
      CREATE UNIQUE INDEX IF NOT EXISTS one_active ON profile_settings(active) WHERE active=1;
      CREATE TABLE IF NOT EXISTS waypoints_v1(name TEXT PRIMARY KEY,latitude REAL NOT NULL,longitude REAL NOT NULL);
      CREATE TABLE IF NOT EXISTS passages_v1(
        name TEXT NOT NULL,alternative INTEGER NOT NULL,gpx TEXT NOT NULL,
        depth REAL,ukc REAL,overhead REAL,active_leg INTEGER,
        PRIMARY KEY(name,alternative)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS passage_sources_v1(
        name TEXT NOT NULL,alternative INTEGER NOT NULL,ordinal INTEGER NOT NULL,
        source TEXT,member TEXT,fingerprint TEXT,cell TEXT,edition TEXT,update_no TEXT,
        producer TEXT,datum TEXT,units TEXT,scale INTEGER,crs TEXT,
        PRIMARY KEY(name,alternative,ordinal)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS passage_legs_v1(
        name TEXT NOT NULL,alternative INTEGER NOT NULL,ordinal INTEGER NOT NULL,
        distance_nm REAL,bearing REAL,speed_knots REAL,arrival_utc INTEGER,
        charted REAL,available REAL,ukc REAL,overhead REAL,width REAL,
        PRIMARY KEY(name,alternative,ordinal)) WITHOUT ROWID;
      PRAGMA foreign_keys=ON;
      CREATE TABLE IF NOT EXISTS drafts(name TEXT PRIMARY KEY);
      CREATE TABLE IF NOT EXISTS draft_versions(
        version INTEGER PRIMARY KEY AUTOINCREMENT,
        name TEXT NOT NULL UNIQUE REFERENCES drafts(name) ON UPDATE CASCADE ON DELETE CASCADE);
      CREATE TABLE IF NOT EXISTS draft_points(
        draft TEXT REFERENCES drafts(name) ON UPDATE CASCADE ON DELETE CASCADE,
        ordinal INTEGER,id INTEGER,lat REAL,lon REAL,name TEXT,symbol TEXT,mark TEXT,
        radius REAL,generated INTEGER,stop INTEGER,PRIMARY KEY(draft,ordinal)) WITHOUT ROWID;
      CREATE TABLE IF NOT EXISTS mark_style(
        name TEXT PRIMARY KEY REFERENCES waypoints_v1(name) ON DELETE CASCADE,symbol TEXT,radius REAL,stop INTEGER);
      CREATE TABLE IF NOT EXISTS routes_v1(name TEXT PRIMARY KEY,gpx TEXT NOT NULL);
    )");
    // Backfill pre-selection installations without choosing a vessel for the operator.
    sqlite::Statement legacy(db.get(), "SELECT 1 FROM profiles_v1 LEFT JOIN profile_settings USING(name) "
                                       "WHERE id IS NULL LIMIT 1");
    if (legacy.row())
        sqlite::execute(db.get(), "INSERT OR IGNORE INTO profile_settings(name) SELECT name FROM profiles_v1");
    return db;
}
bool named(std::string_view name) { return !name.empty() && name.size() <= 256 && name.find('\0') == name.npos; }
Error storageError(const std::exception &e) { return {ErrorCode::storage, e.what()}; }
} // namespace

Result<void> Routing::saveProfile(std::string_view name, const RoutingProfile &p) const {
    return storeProfile(name, p, false);
}
Result<void> Routing::setActiveProfile(const RoutingProfile &p) const {
    if (p.name.empty())
        return Error{ErrorCode::invalidArgument, "Name the profile before activation"};
    return storeProfile(p.name, p, true);
}
Result<void> Routing::storeProfile(std::string_view name, const RoutingProfile &p, bool activate) const try {
    if (!named(name) || !routing::valid(p) || p.preferredMode < RoutingMode::balanced ||
        p.preferredMode > RoutingMode::minimumWaitingTime ||
        (p.cruisingSpeedKnots && !(*p.cruisingSpeedKnots > 0 && std::isfinite(*p.cruisingSpeedKnots))))
        return Error{ErrorCode::invalidArgument, "Invalid profile"};
    auto db = navigation(engine.options().snapshot().storage);
    sqlite::execute(db.get(), "BEGIN IMMEDIATE");
    sqlite::Statement s(db.get(), "INSERT OR REPLACE INTO profiles_v1 VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
    s.bind(1, name);
    int i = 2;
    for (double x :
         {*p.lengthMeters, *p.beamMeters, *p.draftMeters, *p.airDraftMeters, p.minimumUnderKeelClearanceMeters,
          p.minimumOverheadClearanceMeters, p.minimumLateralClearanceMeters, p.minimumTurningRadiusMeters})
        s.bind(i++, x);
    if (p.cruisingSpeedKnots)
        s.bind(i++, *p.cruisingSpeedKnots);
    else
        s.bindNull(i++);
    for (double x : {p.horizontalPositionUncertaintyMeters, p.chartPositionUncertaintyMeters, p.depthUncertaintyMeters,
                     p.heightUncertaintyMeters, p.squatAllowanceMeters, p.motionAllowanceMeters})
        s.bind(i++, x);
    s.run();
    sqlite::Statement access(db.get(), "INSERT OR REPLACE INTO access_v1 VALUES(?,?,?)");
    access.bind(1, name);
    access.bind(2, int(p.allowOpeningBridges));
    access.bind(3, int(p.allowLocks));
    access.run();
    sqlite::Statement tracking(db.get(), "INSERT OR REPLACE INTO tracking_v1 VALUES(?,?)");
    tracking.bind(1, name);
    tracking.bind(2, p.crossTrackLimitMeters);
    tracking.run();
    sqlite::Statement estimates(db.get(), "INSERT OR REPLACE INTO estimates_v1 VALUES(?,?)");
    estimates.bind(1, name);
    estimates.bind(2, std::int64_t(p.estimated));
    estimates.run();
    if (activate)
        sqlite::execute(db.get(), "UPDATE profile_settings SET active=0 WHERE active=1");
    sqlite::Statement settings(db.get(), R"(
        INSERT INTO profile_settings(name,mode,tides,currents,active) VALUES(?,?,?,?,?)
        ON CONFLICT(name) DO UPDATE SET revision=revision+1,mode=excluded.mode,
        tides=excluded.tides,currents=excluded.currents,active=max(active,excluded.active))");
    settings.bind(1, name);
    settings.bind(2, int(p.preferredMode));
    settings.bind(3, int(p.requireTides));
    settings.bind(4, int(p.requireCurrents));
    settings.bind(5, int(activate));
    settings.run();
    sqlite::execute(db.get(), "COMMIT");
    return {};
} catch (const std::exception &e) {
    return storageError(e);
}

Result<void> Routing::setActiveProfile(std::string_view name) const try {
    if (!profile(name))
        return Error{ErrorCode::unavailable, "No usable vessel profile"};
    auto db = navigation(engine.options().snapshot().storage);
    sqlite::execute(db.get(), "BEGIN IMMEDIATE; UPDATE profile_settings SET active=0 WHERE active=1");
    sqlite::Statement select(db.get(), "UPDATE profile_settings SET active=1 WHERE name=?");
    select.bind(1, name);
    select.run();
    if (!sqlite3_changes(db.get()))
        return Error{ErrorCode::unavailable, "Profile removed"};
    sqlite::execute(db.get(), "COMMIT");
    return {};
} catch (const std::exception &e) {
    return storageError(e);
}
Result<void> Routing::clearActiveProfile() const try {
    auto db = navigation(engine.options().snapshot().storage);
    sqlite::execute(db.get(), "UPDATE profile_settings SET active=0 WHERE active=1");
    return {};
} catch (const std::exception &e) {
    return storageError(e);
}
Result<void> Routing::deleteProfile(std::string_view name) const try {
    auto db = navigation(engine.options().snapshot().storage);
    sqlite::execute(db.get(), "BEGIN IMMEDIATE");
    for (auto table : {"profile_settings", "estimates_v1", "tracking_v1", "access_v1", "profiles_v1"}) {
        sqlite::Statement remove(db.get(), std::format("DELETE FROM {} WHERE name=?", table));
        remove.bind(1, name);
        remove.run();
    }
    sqlite::execute(db.get(), "COMMIT");
    return {};
} catch (const std::exception &e) {
    return storageError(e);
}

static Result<RoutingProfile> loadProfile(const StorageOptions &options, std::optional<std::string_view> name) try {
    auto db = navigation(options);
    sqlite::Statement s(db.get(), std::string(
        "SELECT p.*,a.openings,a.locks,m.id,m.revision,m.mode,m.tides,m.currents,t.cross_track,e.marks "
        "FROM profiles_v1 p LEFT JOIN access_v1 a USING(name) LEFT JOIN tracking_v1 t USING(name) "
        "LEFT JOIN estimates_v1 e USING(name) JOIN profile_settings m USING(name) WHERE ") +
        (name ? "p.name=?" : "m.active=1"));
    if (name)
        s.bind(1, *name);
    if (!s.row())
        return Error{ErrorCode::unavailable, "No such vessel profile"};
    RoutingProfile p{s.real(1), s.real(2),  s.real(3),  s.real(4),  s.real(5),  s.real(6),  s.real(7), s.real(8),
                     {},        s.real(10), s.real(11), s.real(12), s.real(13), s.real(14), s.real(15)};
    p.allowOpeningBridges = s.real(16) == 1;
    p.allowLocks = s.real(17) == 1;
    if (!s.null(9))
        p.cruisingSpeedKnots = s.real(9);
    p.origin = name ? ProfileOrigin::saved : ProfileOrigin::active;
    p.name = s.textView(0);
    p.profileId = s.integer(18);
    p.revision = s.integer(19);
    if (s.integer(20) < 0 || s.integer(20) > int(RoutingMode::minimumWaitingTime))
        return Error{ErrorCode::corruptData, "Invalid routing preference"};
    p.preferredMode = RoutingMode(s.integer(20));
    p.requireTides = s.integer(21);
    p.requireCurrents = s.integer(22);
    if (!s.null(23))
        p.crossTrackLimitMeters = s.real(23);
    if (!s.null(24))
        p.estimated = std::uint32_t(s.integer(24));
    if (!routing::valid(p))
        return Error{ErrorCode::corruptData, "Invalid saved dimensions"};
    return p;
} catch (const std::exception &e) {
    return storageError(e);
}

Result<RoutingProfile> Routing::profile(std::string_view name) const {
    return loadProfile(engine.options().snapshot().storage, name);
}
Result<RoutingProfile> Routing::activeProfile() const {
    return loadProfile(engine.options().snapshot().storage, {});
}

Result<std::vector<std::string>> Routing::profiles() const try {
    auto db = navigation(engine.options().snapshot().storage);
    sqlite::Statement s(db.get(), "SELECT name FROM profiles_v1 ORDER BY name");
    std::vector<std::string> list;
    while (s.row())
        list.push_back(s.text(0));
    return list;
} catch (const std::exception &e) {
    return storageError(e);
}
namespace {
// Read and compare under the same writer lock as the mutation. Unversioned
// drafts from earlier installations acquire their first version on save.
bool currentDraft(sqlite3 *db, std::string_view name, DraftRevision expected) {
    sqlite::Statement q(db, "SELECT coalesce(version,0) FROM drafts LEFT JOIN draft_versions USING(name) WHERE name=?");
    q.bind(1, name);
    return q.row() && DraftRevision(q.integer(0)) == expected;
}
DraftRevision stampDraft(sqlite3 *db, std::string_view name) {
    sqlite::Statement q(db, "INSERT OR REPLACE INTO draft_versions(name) VALUES(?)");
    q.bind(1, name);
    q.run();
    return DraftRevision(sqlite3_last_insert_rowid(db));
}
Error conflict() { return {ErrorCode::invalidState, "Draft changed"}; }
} // namespace
Result<DraftRevision> Routing::saveDraft(const RouteDraft &draft, std::optional<DraftRevision> expected) const try {
    RouteEditor editor;
    if (!named(draft.name) || !editor.apply(draft)) return Error{ErrorCode::invalidArgument,"Invalid draft"};
    auto db=navigation(engine.options().snapshot().storage);
    sqlite::execute(db.get(),"BEGIN IMMEDIATE");
    if (expected) {
        if (!currentDraft(db.get(), draft.name, *expected))
            return conflict();
    } else {
        sqlite::Statement add(db.get(), "INSERT OR IGNORE INTO drafts VALUES(?)");
        add.bind(1, draft.name);
        add.run();
        if (!sqlite3_changes(db.get()))
            return Error{ErrorCode::invalidArgument, "Choose another name"};
    }
    auto revision = stampDraft(db.get(), draft.name);
    sqlite::Statement remove(db.get(), "DELETE FROM draft_points WHERE draft=?");
    remove.bind(1, draft.name);
    remove.run();
    sqlite::Statement insert(db.get(), "INSERT INTO draft_points VALUES(?,?,?,?,?,?,?,?,?,?,?)");
    int ordinal = 0;
    for (const auto &p : editor.draft().points) {
        insert.bind(1, draft.name);
        insert.bind(2, ordinal++);
        insert.bind(3, p.id);
        insert.bind(4, p.position.latitude);
        insert.bind(5, p.position.longitude);
        insert.bind(6, p.name);
        insert.bind(7, p.symbol);
        insert.bind(8, p.mark);
        insert.bind(9, p.arrivalRadiusMeters);
        insert.bind(10, p.generated);
        insert.bind(11, p.stop);
        insert.run();
        insert.reset();
    }
    sqlite::execute(db.get(), "COMMIT");
    return revision;
} catch (const std::exception &e) {
    return storageError(e);
}

Result<SavedDraft> Routing::draft(std::string_view name) const try {
    auto db = navigation(engine.options().snapshot().storage);
    sqlite::Statement query(db.get(), R"(SELECT ordinal,id,lat,lon,p.name,symbol,mark,radius,generated,stop,coalesce(v.version,0)
        FROM drafts d LEFT JOIN draft_versions v ON d.name=v.name LEFT JOIN draft_points p ON d.name=p.draft WHERE d.name=? ORDER BY ordinal)");
    query.bind(1, name);
    if (!query.row())
        return Error{ErrorCode::unavailable, "Unknown draft"};
    auto revision = DraftRevision(query.integer(10));
    RouteDraft result{std::string(name), {}};
    do {
        if (sqlite3_column_type(query.get(), 0) == SQLITE_NULL)
            break;
        if (query.integer(0) != static_cast<int>(result.points.size()) || result.points.size() == 2048)
            return Error{ErrorCode::corruptData, "Invalid draft order"};
        result.points.push_back({{query.real(2), query.real(3)},
                                 static_cast<std::uint64_t>(query.integer(1)),
                                 query.text(4),
                                 query.text(5),
                                 query.text(6),
                                 query.real(7),
                                 bool(query.integer(8)),
                                 bool(query.integer(9))});
    } while (query.row());
    RouteEditor check;
    if (!check.apply(result) || check.draft() != result)
        return Error{ErrorCode::corruptData, "Invalid draft"};
    return SavedDraft{std::move(result), revision};
} catch (const std::exception &e) {
    return storageError(e);
}
Result<std::vector<std::string>> Routing::drafts() const try {
    auto db = navigation(engine.options().snapshot().storage);
    sqlite::Statement q(db.get(), "SELECT name FROM drafts ORDER BY name");
    std::vector<std::string> result;
    while (q.row())
        result.push_back(q.text(0));
    return result;
} catch (const std::exception &e) {
    return storageError(e);
}
Result<DraftRevision> Routing::renameDraft(std::string_view name, std::string_view next, DraftRevision expected) const try {
    if (!named(next))
        return Error{ErrorCode::invalidArgument, "Name required"};
    auto db = navigation(engine.options().snapshot().storage);
    sqlite::execute(db.get(), "BEGIN IMMEDIATE");
    if (!currentDraft(db.get(), name, expected))
        return conflict();
    sqlite::Statement q(db.get(), "UPDATE drafts SET name=? WHERE name=?");
    q.bind(1, next);
    q.bind(2, name);
    q.run();
    auto revision = stampDraft(db.get(), next);
    sqlite::execute(db.get(), "COMMIT");
    return revision;
} catch (const std::exception &e) {
    return storageError(e);
}
Result<DraftRevision> Routing::duplicateDraft(std::string_view name, std::string_view next, DraftRevision expected) const {
    auto copy = draft(name);
    if (!copy)
        return copy.error();
    if (copy.value().revision != expected)
        return conflict();
    copy.value().draft.name = next;
    return saveDraft(copy.value().draft);
}
Result<void> Routing::deleteDraft(std::string_view name, DraftRevision expected) const try {
    auto db = navigation(engine.options().snapshot().storage);
    sqlite::execute(db.get(), "BEGIN IMMEDIATE");
    if (!currentDraft(db.get(), name, expected))
        return conflict();
    sqlite::Statement q(db.get(), "DELETE FROM drafts WHERE name=?");
    q.bind(1, name);
    q.run();
    sqlite::execute(db.get(), "COMMIT");
    return {};
} catch (const std::exception &e) {
    return storageError(e);
}
Result<std::vector<RoutePoint>> Routing::marks() const try {
    auto db = navigation(engine.options().snapshot().storage);
    sqlite::Statement q(db.get(), "SELECT latitude,longitude,name,symbol,coalesce(radius,25),stop FROM waypoints_v1 "
                                  "LEFT JOIN mark_style USING(name) ORDER BY name");
    std::vector<RoutePoint> result;
    while (q.row())
        result.push_back(
            {{q.real(0), q.real(1)}, 0, q.text(2), q.text(3), q.text(2), q.real(4), false, bool(q.integer(5))});
    return result;
} catch (const std::exception &e) {
    return storageError(e);
}
Result<void> Routing::deleteMark(std::string_view name) const try {
    auto db = navigation(engine.options().snapshot().storage);
    sqlite::Statement q(db.get(), "DELETE FROM waypoints_v1 WHERE name=?");
    q.bind(1, name);
    q.run();
    return {};
} catch (const std::exception &e) {
    return storageError(e);
}
namespace {
// A coordinate-only update must preserve any existing symbol and arrival
// policy. REPLACE would delete the old parent and cascade to mark_style.
void putWaypoint(sqlite3 *db, std::string_view name, GeoPosition point) {
    sqlite::Statement insert(db, "INSERT INTO waypoints_v1(name,latitude,longitude) VALUES(?,?,?) "
                                "ON CONFLICT(name) DO UPDATE SET latitude=excluded.latitude,longitude=excluded.longitude");
    insert.bind(1, name);
    insert.bind(2, point.latitude);
    insert.bind(3, point.longitude);
    insert.run();
}
// GPX import and individual edits use the same validation and style insert.
Result<void> storeMarks(const StorageOptions &options, std::span<const RoutePoint> points, bool importing) try {
    auto db = navigation(options);
    sqlite::execute(db.get(), "BEGIN IMMEDIATE");
    sqlite::Statement exists(db.get(), "SELECT 1 FROM waypoints_v1 WHERE name=?");
    sqlite::Statement style(db.get(), "INSERT OR REPLACE INTO mark_style VALUES(?,?,?,?)");
    size_t serial = 0;
    for (const auto &p : points) {
        RouteEditor check;
        if (!check.apply({"", {p}}))
            return Error{ErrorCode::invalidArgument, "Invalid mark"};
        std::string name = p.name;
        if (importing) {
            // GPX names are optional and need not be unique. Do not replace
            // an operator's existing mark when importing a namesake.
            for (;;) {
                if (named(name)) {
                    exists.bind(1, name);
                    const bool taken = exists.row();
                    exists.reset();
                    if (!taken)
                        break;
                }
                name = (p.name.empty() || p.name.size() > 232 ? "WP" : p.name) + (" #" + std::to_string(++serial));
            }
        }
        if (!named(name))
            return Error{ErrorCode::invalidArgument, "Invalid mark"};
        putWaypoint(db.get(), name, p.position);
        style.bind(1, name);
        style.bind(2, p.symbol);
        style.bind(3, p.arrivalRadiusMeters);
        style.bind(4, p.stop);
        style.run();
        style.reset();
    }
    sqlite::execute(db.get(), "COMMIT");
    return {};
} catch (const std::exception &e) {
    return storageError(e);
}
} // namespace

Result<void> Routing::saveMark(const RoutePoint &p) const {
    return storeMarks(engine.options().snapshot().storage, {&p, 1}, false);
}
Result<void> Routing::importMarks(std::span<const RoutePoint> points) const {
    return storeMarks(engine.options().snapshot().storage, points, true);
}

Result<void> Routing::saveWaypoint(std::string_view name, GeoPosition point) const try {
    if (!named(name) || !(std::abs(point.latitude) <= 90 && std::abs(point.longitude) <= 180))
        return Error{ErrorCode::invalidArgument, "Invalid waypoint"};
    auto db = navigation(engine.options().snapshot().storage);
    putWaypoint(db.get(), name, point);
    return {};
} catch (const std::exception &e) {
    return storageError(e);
}
Result<GeoPosition> Routing::waypoint(std::string_view name) const try {
    auto db = navigation(engine.options().snapshot().storage);
    sqlite::Statement s(db.get(), "SELECT latitude,longitude FROM waypoints_v1 WHERE name=?");
    s.bind(1, name);
    if (!s.row())
        return Error{ErrorCode::unavailable, "Unknown waypoint"};
    GeoPosition p{s.real(0), s.real(1)};
    if (!(std::abs(p.latitude) <= 90 && std::abs(p.longitude) <= 180))
        return Error{ErrorCode::corruptData, "Invalid stored waypoint"};
    return p;
} catch (const std::exception &e) {
    return storageError(e);
}

namespace {
void bindValue(sqlite::Statement &stmt, int i, std::optional<double> value) {
    if (value)
        stmt.bind(i, *value);
    else
        stmt.bindNull(i);
}
Result<void> storePlan(const StorageOptions &storage, std::string_view name, std::span<const RouteCandidate> routes,
                       std::optional<size_t> active = {}) try {
    if (!named(name) || routes.empty() || routes.size() > 64)
        return Error{ErrorCode::invalidArgument, "Invalid plan"};
    auto db = navigation(storage);
    sqlite::execute(db.get(), "BEGIN IMMEDIATE");
    for (auto sql : {"DELETE FROM passages_v1 WHERE name=?", "DELETE FROM passage_sources_v1 WHERE name=?",
                     "DELETE FROM passage_legs_v1 WHERE name=?"}) {
        sqlite::Statement erase(db.get(), sql);
        erase.bind(1, name);
        erase.run();
    }
    sqlite::Statement saved(db.get(), "INSERT INTO passages_v1 VALUES(?,?,?,?,?,?,?)");
    sqlite::Statement source(db.get(), "INSERT INTO passage_sources_v1 VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
    sqlite::Statement leg(db.get(), "INSERT INTO passage_legs_v1 VALUES(?,?,?,?,?,?,?,?,?,?,?,?)");
    for (size_t i = 0; i < routes.size(); ++i) {
        auto &route = routes[i];
        if (route.waypoints.size() < 2 || route.waypoints.size() > 2048 ||
            (!route.legs.empty() && route.legs.size() + 1 != route.waypoints.size()) ||
            (active && *active >= route.legs.size()))
            return Error{ErrorCode::invalidArgument, "Invalid itinerary or leg"};
        auto xml = writeRouteGpx(route);
        if (!readRouteGpx(xml))
            return Error{ErrorCode::invalidArgument, "Invalid route coordinates"};
        if (!i) {
            sqlite::Statement first(db.get(), "INSERT OR REPLACE INTO routes_v1 VALUES(?,?)");
            first.bind(1, name);
            first.bind(2, xml);
            first.run();
        }
        saved.bind(1, name);
        saved.bind(2, i);
        saved.bind(3, xml);
        bindValue(saved, 4, route.minimumWaterDepthMeters);
        bindValue(saved, 5, route.minimumUnderKeelClearanceMeters);
        bindValue(saved, 6, route.minimumOverheadClearanceMeters);
        if (active)
            saved.bind(7, *active);
        else
            saved.bindNull(7);
        saved.run();
        size_t n = 0;
        for (const auto &s : route.sources) {
            source.bind(1, name);
            source.bind(2, i);
            source.bind(3, n++);
            source.bind(4, s.source);
            source.bind(5, s.member);
            source.bind(6, s.fingerprint);
            source.bind(7, s.cell);
            source.bind(8, s.edition);
            source.bind(9, s.update);
            source.bind(10, s.producer);
            source.bind(11, s.datum);
            source.bind(12, s.units);
            source.bind(13, s.scale);
            source.bind(14, s.crs);
            source.run();
        }
        n = 0;
        for (const auto &l : route.legs) {
            leg.bind(1, name);
            leg.bind(2, i);
            leg.bind(3, n++);
            leg.bind(4, l.distanceNauticalMiles);
            leg.bind(5, l.bearingTrue);
            bindValue(leg, 6, l.speedOverGroundKnots);
            if (l.estimatedArrival)
                leg.bind(
                    7,
                    std::chrono::duration_cast<std::chrono::seconds>(l.estimatedArrival->time_since_epoch()).count());
            else
                leg.bindNull(7);
            bindValue(leg, 8, l.minimumChartedDepthMeters);
            bindValue(leg, 9, l.minimumAvailableDepthMeters);
            bindValue(leg, 10, l.minimumUnderKeelClearanceMeters);
            bindValue(leg, 11, l.minimumOverheadClearanceMeters);
            bindValue(leg, 12, l.minimumPassageWidthMeters);
            leg.run();
        }
    }
    sqlite::execute(db.get(), "COMMIT");
    return {};
} catch (const std::exception &e) {
    return storageError(e);
}
} // namespace
Result<void> Routing::savePlan(std::string_view name, const RoutingResult &result) const {
    return storePlan(engine.options().snapshot().storage, name, result.candidates);
}
Result<void> Routing::saveRoute(std::string_view name, const RouteCandidate &route) const {
    return storePlan(engine.options().snapshot().storage, name, {&route, 1});
}
Result<void> Routing::saveSession(std::string_view name, const RouteCandidate &route, size_t active) const {
    if (active >= route.legs.size())
        return Error{ErrorCode::invalidArgument, "Invalid session leg"};
    if (route.assumptions || !route.legConditions.empty()) {
        // A checkpoint records progress. It need not offer steering to a
        // virtual waypoint, but still requires a fresh, eligible fix.
        auto nav = engine.navigation().snapshot();
        if (!nav.state.position || nav.stale || nav.state.fix == FixQuality::lost ||
            nav.state.fix == FixQuality::absent ||
            remainingValidityAt(route, active, *nav.state.position, std::chrono::system_clock::now()) !=
                RouteValidity::current)
            return Error{ErrorCode::invalidState, "Revalidate before saving guidance"};
    } else if (needsRevalidation(route))
        return Error{ErrorCode::invalidState, "Revalidate before saving guidance"};
    return storePlan(engine.options().snapshot().storage, name, {&route, 1}, active);
}
Result<std::vector<SavedPassage>> Routing::loadPlan(std::string_view name) const try {
    auto db = navigation(engine.options().snapshot().storage);
    sqlite::Statement plans(
        db.get(),
        "SELECT alternative,gpx,depth,ukc,overhead,active_leg FROM passages_v1 WHERE name=? ORDER BY alternative");
    plans.bind(1, name);
    sqlite::Statement sources(db.get(),
                              "SELECT source,member,fingerprint,cell,edition,update_no,producer,crs,datum,units,scale "
                              "FROM passage_sources_v1 WHERE name=? AND alternative=? ORDER BY ordinal");
    std::vector<SavedPassage> result;
    while (plans.row()) {
        auto points = readRouteGpx(plans.textView(1));
        if (!points || result.size() >= 64)
            return Error{ErrorCode::corruptData, "Invalid saved plan"};
        auto &s = result.emplace_back();
        s.points = std::move(points).value();
        if (!plans.null(2))
            s.minimumDepthMeters = plans.real(2);
        if (!plans.null(3))
            s.minimumUnderKeelClearanceMeters = plans.real(3);
        if (!plans.null(4))
            s.minimumOverheadClearanceMeters = plans.real(4);
        if (!plans.null(5)) {
            s.activeLeg = static_cast<size_t>(plans.integer(5));
            if (*s.activeLeg >= s.points.size() - 1)
                return Error{ErrorCode::corruptData, "Invalid stored leg"};
        }
        sources.bind(1, name);
        sources.bind(2, plans.integer(0));
        while (sources.row())
            s.sources.push_back({sources.text(0), sources.text(1), sources.text(2), sources.text(3), sources.text(4),
                                 sources.text(5), sources.text(6), sources.text(7), sources.text(8), sources.text(9),
                                 static_cast<unsigned>(sources.integer(10))});
        sources.reset();
    }
    if (result.empty())
        return Error{ErrorCode::unavailable, "Unknown plan"};
    return result;
} catch (const std::exception &e) {
    return storageError(e);
}

Result<std::vector<GeoPosition>> Routing::loadRoute(std::string_view name) const try {
    auto db = navigation(engine.options().snapshot().storage);
    sqlite::Statement s(db.get(), "SELECT gpx FROM routes_v1 WHERE name=?");
    s.bind(1, name);
    if (!s.row())
        return Error{ErrorCode::unavailable, "No such route"};
    return readRouteGpx(s.textView(0));
} catch (const std::exception &e) {
    return storageError(e);
}

RouteValidity Routing::evidenceValidity(const RouteCandidate &route) const {
    using enum RouteValidity;
    if (route.intent.forecastRevision && route.forecastGeneration != route.intent.forecastRevision->load())
        return revalidationRequired;
    if (!engine.queries().current(route.revision))
        return chartChanged;
    const auto &p = route.vessel;
    if (p.origin == ProfileOrigin::active || p.origin == ProfileOrigin::saved) {
        auto now = p.origin == ProfileOrigin::active ? effectiveProfile() : profile(p.name);
        if (!now || now.value().profileId != p.profileId || now.value().revision != p.revision ||
            (p.origin == ProfileOrigin::active && now.value().horizontalPositionUncertaintyMeters >
                                                      p.horizontalPositionUncertaintyMeters))
            return profileChanged;
    }
    return current;
}

std::optional<PassageWindow> RouteCandidate::passageWindow() const {
    if (!departureWindow || !duration || !estimatedArrival)
        return {};
    PassageWindow window{departureWindow->earliest, departureWindow->latest, *estimatedArrival,
                         *duration, {}, intent.arrivalUncertainty, minimumUnderKeelClearanceMeters,
                         minimumOverheadClearanceMeters, {}};
    for (size_t i = 0; i < legs.size(); ++i) {
        const auto &leg = legs[i];
        window.transitAllowance += leg.transitAllowance;
        if (leg.waitAfterArrival)
            window.expectedWaiting += leg.waitAfterArrival->delay;
        if (leg.waitAfterArrival || (minimumUnderKeelClearanceMeters && leg.minimumUnderKeelClearanceMeters == minimumUnderKeelClearanceMeters) ||
            (minimumOverheadClearanceMeters && leg.minimumOverheadClearanceMeters == minimumOverheadClearanceMeters) ||
            (i < legConditions.size() && leg.estimatedArrival && intent.departure &&
             legConditions[i].until - (*leg.estimatedArrival - *intent.departure) - intent.arrivalUncertainty ==
                 window.latestDeparture))
            window.limitingLegs.push_back(i);
    }
    return window;
}

RouteValidity Routing::validityAt(const RouteCandidate &route, UtcTime utc) const {
    using enum RouteValidity;
    if (auto status = evidenceValidity(route); status != current)
        return status;
    if (!route.legConditions.empty() && utc >= route.legConditions.front().until)
        return environmentalDataExpired;
    if (route.assumptions && utc >= route.assumptions->until)
        return environmentalDataExpired;
    if (route.assumptions && (!route.departureWindow || !route.duration))
        return revalidationRequired;
    if (route.departureWindow) {
        if (utc < route.departureWindow->earliest)
            return beforeDepartureWindow;
        if (utc > route.departureWindow->latest)
            return departureWindowExpired;
    }
    return current;
}

bool Routing::needsRevalidation(const RouteCandidate &route) const {
    return validity(route) != RouteValidity::current;
}

RoutingTask Routing::validateRemaining(const RouteCandidate &route, size_t active, GeoPosition pos, UtcTime utc) const {
    if (active >= route.legs.size() || route.waypoints.size() != route.legs.size() + 1)
        return {Error{ErrorCode::invalidArgument, "Invalid remaining itinerary"}, {}};
    if (evidenceValidity(route) == RouteValidity::profileChanged)
        return {Error{ErrorCode::invalidState, "Confirm new profile before validating"}, {}};
    std::vector<GeoPosition> points(route.waypoints.begin() + active, route.waypoints.end());
    points.front() = pos;
    if (points.size() > 2 && pos == points[1]) {
        points.erase(points.begin());
        ++active;
    }
    auto request = route.intent;
    request.via = route.via;
    for (size_t i = 1; i <= active && !request.via.empty(); ++i)
        if (route.waypoints[i] == request.via.front())
            request.via.erase(request.via.begin());
    request.vessel = route.vessel;
    request.departure = utc;
    // Verification never initiates a network acquisition.
    if (request.dataPolicy == RoutingDataPolicy::acquireMissing ||
        request.dataPolicy == RoutingDataPolicy::refreshAndAcquire)
        request.dataPolicy = RoutingDataPolicy::allAvailable;
    return validatePassage(std::move(points), std::move(request));
}

RoutingTask Routing::revalidate(const RouteCandidate &route, UtcTime utc) const {
    if (route.waypoints.empty())
        return {Error{ErrorCode::invalidArgument, "Empty itinerary"}, {}};
    return validateRemaining(route, 0, route.waypoints.front(), utc);
}

namespace {
fs::path cacheRoot(const StorageOptions &settings) {
    return settings.cacheDirectory.empty() ? ::chart::defaultCacheDirectory() : settings.cacheDirectory;
}

// Keep one connection and statement set for the scan. Bound write transactions
// by the input batches, and never copy a hit from an installed chart.
class RoutingIndex {
    sqlite::Connection db;
    std::vector<sqlite::Connection> packs;
    std::vector<std::unique_ptr<routing::compact::Reader>> readers;
public:
    RoutingIndex(const StorageOptions &settings, std::span<const fs::path> roots)
        : db(open(cacheRoot(settings) / "routing.sqlite")) {
        sqlite::Statement pageSize(db.get(), "PRAGMA page_size");
        if (pageSize.row() && pageSize.integer(0) > 0 && settings.diskCacheMiB) {
            auto pages = (std::uint64_t(settings.diskCacheMiB) << 20) / pageSize.integer(0);
            pageSize.reset();
            sqlite::execute(db.get(), std::format("PRAGMA max_page_count={}", pages).c_str());
        }
        pageSize.reset();
        routing::compact::initialize(db.get());
        for (const auto &root : roots) {
            const auto path = root / "routing.sqlite";
            if (!fs::exists(path)) continue;
            auto name = path.u8string();
            auto pack = sqlite::open(reinterpret_cast<const char *>(name.c_str()), SQLITE_OPEN_READONLY);
            sqlite::execute(pack.get(), "PRAGMA trusted_schema=OFF");
            packs.push_back(std::move(pack));
            readers.push_back(std::make_unique<routing::compact::Reader>(packs.back().get()));
        }
        readers.push_back(std::make_unique<routing::compact::Reader>(db.get()));
    }

    Result<void> prepare(Observations &data, std::stop_token stop, routing::Mesh *mesh = nullptr) {
        namespace compact = routing::compact;
        sqlite::Transaction tx(db.get(), false);
        compact::Writer writer(db.get());
        std::size_t written = 0;
        for (auto &f : data.features) {
            if (stop.stop_requested()) return Error{ErrorCode::cancelled, "Preparation cancelled"};
            auto &bytes = f.geometryWkb;
            const bool water = routing::meshSource(f.id.type);
            if ((!water && bytes.size() < 512) || f.id.fingerprint.empty()) continue;
            const auto hash = compact::digest(bytes);
            compact::Record hit;
            for (auto &reader : readers) {
                if (reader->read(f.id.fingerprint, hash, bytes, water, hit)) break;
            }
            if ((!water && !hit.outline.empty()) ||
                (water && routing::decodeMesh(hit.mesh, nullptr))) {
                if (water && mesh) routing::decodeMesh(hit.mesh, mesh);
                if (!hit.outline.empty()) bytes = std::move(hit.outline);
                continue;
            }
            compact::Record encoded;
            if (water) {
                std::vector<compact::Point> corners;
                auto portals = routing::triangulate(bytes, stop, corners);
                if (routing::decodeMesh(portals, mesh)) {
                    encoded.count = static_cast<std::int64_t>(portals.size()/24);
                    encoded.mesh = compact::triangles(bytes, portals, corners);
                    if (compact::restoreMesh(bytes, encoded.mesh, encoded.count) != portals)
                        throw std::runtime_error("Routing mesh round trip failed");
                }
            }
            if (bytes.size() >= 512) {
                OGRGeometry *raw{};
                if (OGRGeometryFactory::createFromWkb(bytes.data(), nullptr, &raw, bytes.size(), wkbVariantIso) == OGRERR_NONE) {
                    std::unique_ptr<OGRGeometry> shape(raw);
                    std::unique_ptr<OGRGeometry> simple(shape->getDimension() ? shape->SimplifyPreserveTopology(0.000001) : nullptr);
                    if (simple && simple->WkbSize() < bytes.size()) {
                        compact::Buffer smaller(simple->WkbSize());
                        if (simple->exportToWkb(wkbNDR, smaller.data(), wkbVariantIso) == OGRERR_NONE) {
                            encoded.outline = compact::outline(bytes, smaller);
                            if (compact::restoreOutline(bytes, encoded.outline) != smaller)
                                throw std::runtime_error("Routing outline round trip failed");
                            bytes = std::move(smaller);
                        }
                    }
                }
            }
            if (stop.stop_requested()) return Error{ErrorCode::cancelled, "Preparation cancelled"};
            if (encoded.outline.empty() && encoded.mesh.empty()) continue;
            written += encoded.outline.size();
            if (written >= (8u << 20)) return Error{ErrorCode::resourceLimit, "Preparation write limit reached"};
            writer.save(f.id.fingerprint, hash, encoded);
        }
        tx.commit();
        return {};
    }
};

// Connectivity and outlines are search hints only. Spatial candidates are a superset of
// these shapes. Resolving survey associations here would tie preparation
// to the query budget for a whole region, including non-navigable land.
Result<Operation> prepareOutlines(Engine &engine, std::optional<GeoBounds> region) {
    auto mounts = detail::Scene::packRegistry(engine.rendering());
    return engine.submit([settings = engine.options().snapshot().storage, mounts,
                          region](std::stop_token stop, const auto &progress) -> Result<void> {
        using namespace ::chart;
        const auto b = region.value_or(GeoBounds{-180, -90, 180, 90});
        if (!(std::abs(b.west) <= 180 && std::abs(b.east) <= 180 && b.east != b.west && b.south >= -90 &&
              b.north <= 90 && b.north > b.south))
            return Error{ErrorCode::invalidArgument, "Invalid preparation bounds"};
        const FeatureQueryExtent extent{b.west, b.south, b.east, b.north};
        const auto local =
            settings.featureDatabase.empty() ? cacheRoot(settings) / "features.sqlite" : settings.featureDatabase;
        std::vector<fs::path> paths;
        if (!settings.featureDatabase.empty() || fs::exists(local))
            paths.push_back(local);
        PackScope scope(mounts);
        const auto generation = packGeneration();
        const auto roots = chartPackRoots();
        for (const auto &root : roots)
            if (root / "features.sqlite" != local)
                paths.push_back(root / "features.sqlite");
        bool found = false;
        std::size_t pages = 0;
        // The complete scan is the one place that knows the active
        // source generations. Never evict during partial or failed scans.
        std::set<std::string> generations;
        std::unique_ptr<RoutingIndex> index;
        Observations batch;
        std::size_t bytes = 0;
        auto flush = [&]() -> Result<void> {
            if (stop.stop_requested())
                return Error{ErrorCode::cancelled, "Preparation cancelled"};
            Result<void> outcome;
            try {
                if (!index) index = std::make_unique<RoutingIndex>(settings, roots);
                outcome = index->prepare(batch, stop);
            } catch (const std::exception &e) { return storageError(e); }
            batch.features.clear();
            bytes = 0;
            return outcome;
        };
        std::optional<Error> batchError;
        auto visit = [&](const IndexedFeature &f) {
            if (stop.stop_requested())
                return false;
            found = true;
            if ((f.geometry.size() < 512 && !routing::meshSource(f.summary.sourceType)) || f.summary.fingerprint.empty())
                return true;
            if (!region)
                generations.emplace(f.summary.fingerprint);
            if (bytes + f.geometry.size() > (4U << 20)) {
                if (auto outcome = flush(); !outcome) {
                    batchError = outcome.error();
                    return false;
                }
            }
            auto &feature = batch.features.emplace_back();
            feature.id.fingerprint = f.summary.fingerprint;
            feature.id.type = f.summary.sourceType;
            feature.geometryWkb.assign(f.geometry.begin(), f.geometry.end());
            bytes += f.geometry.size();
            return true;
        };
        for (const auto &path : paths) {
            FeatureStore store(path, FeatureStore::Mode::readOnly);
            auto before = store.revision();
            std::optional<SpatialQueryCursor> cursor;
            do {
                auto scan = store.visitSpatialCandidates(extent, {}, cursor, 250000, [](const auto &) {}, visit, stop);
                if (batchError)
                    return *batchError;
                if (scan.cancelled || stop.stop_requested())
                    return Error{ErrorCode::cancelled, "Preparation cancelled"};
                if (scan.catalogueChanged || scan.cursorScopeMismatch || (scan.candidateLimit && !scan.next))
                    return Error{ErrorCode::unavailable, "Feature catalogue changed or scan truncated"};
                cursor = std::move(scan.next);
                progress(1. - 1. / (2 + pages++));
            } while (cursor);
            if (before != store.revision())
                return Error{ErrorCode::unavailable, "Feature catalogue changed"};
        }
        if (!found && (region || paths.empty()))
            return Error{ErrorCode::noCoverage, "No spatial candidates in bounds"};
        if (auto outcome = flush(); !outcome)
            return outcome;
        if (generation != packGeneration())
            return Error{ErrorCode::unavailable, "Chart pack selection changed"};
        if (!region && !stop.stop_requested()) {
            try {
                auto db = open(cacheRoot(settings) / "routing.sqlite");
                sqlite::execute(db.get(), "CREATE TEMP TABLE live(fingerprint TEXT PRIMARY KEY) WITHOUT ROWID");
                sqlite::Statement add(db.get(), "INSERT INTO live VALUES(?)");
                sqlite::execute(db.get(), "BEGIN");
                for (auto &key : generations) {
                    if (stop.stop_requested())
                        return Error{ErrorCode::cancelled, "Preparation cancelled"};
                    add.bind(1,key);
                    add.run();
                }
                sqlite::execute(db.get(), "DELETE FROM geometry WHERE source IN "
                                          "(SELECT id FROM sources WHERE fingerprint NOT IN (SELECT fingerprint FROM live))");
                sqlite::execute(db.get(), "DELETE FROM sources WHERE fingerprint NOT IN (SELECT fingerprint FROM live)");
                if (stop.stop_requested())
                    return Error{ErrorCode::cancelled, "Preparation cancelled"};
                sqlite::execute(db.get(), "COMMIT");
            } catch (const std::exception &e) {
                return storageError(e);
            }
        }
        return {};
    });
}
} // namespace

Result<Operation> Routing::prepare(GeoBounds bounds) const { return prepareOutlines(engine, bounds); }

Result<Operation> Routing::prepareCached() const { return prepareOutlines(engine, std::nullopt); }

Result<RoutingIndexStatus> Routing::indexStatus(bool verify) const try {
    auto path = cacheRoot(engine.options().snapshot().storage) / "routing.sqlite";
    if (!fs::exists(path))
        return Error{ErrorCode::unavailable, "No routing index"};
    auto name = path.u8string();
    auto db = sqlite::open(reinterpret_cast<const char *>(name.c_str()), SQLITE_OPEN_READONLY);
    sqlite::execute(db.get(), "PRAGMA trusted_schema=OFF");
    auto [outlines, triangles] = routing::compact::counts(db.get(), verify);
    return RoutingIndexStatus{fs::file_size(path), outlines, triangles};
} catch (const std::exception &e) {
    return storageError(e);
}

namespace routing {
// Only reduce geometry for graph construction. The validator always reads original features.
Result<void> prepareGeometry(Observations &data, const StorageOptions &settings, std::stop_token stop, Mesh *mesh) {
    try {
        // Read exactly the immutable pack paths selected by the chart
        // query. A new registry activation must not redirect this request.
        RoutingIndex index(settings, observedPacks(data));
        return index.prepare(data, stop, mesh);
    } catch (const std::exception &e) {
        return storageError(e);
    }
}
} // namespace routing
} // namespace chart_api::chart
