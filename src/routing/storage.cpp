#include "internal.hpp"
#include "charts/charts.hpp"
#include "sqlite/sqlite.hpp"
#include "util/xxhash64.hpp"
#include <ogr_geometry.h>
#include <cstdlib>
#include <numbers>
#include <bbn/chart/coordinates.hpp>
#include <cmath>
#include <format>

namespace bbn::chart {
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
      CREATE TABLE IF NOT EXISTS routes_v1(name TEXT PRIMARY KEY,gpx TEXT NOT NULL);
    )");
    return db;
}
bool named(std::string_view name) { return !name.empty() && name.size() <= 256 && name.find('\0') == name.npos; }
Error storageError(const std::exception &e) { return {ErrorCode::storage, e.what()}; }
} // namespace

Result<void> Routing::saveProfile(std::string_view name, const RoutingProfile &p) const try {
    if (!named(name) || !routing::valid(p) ||
        (p.cruisingSpeedKnots && !(*p.cruisingSpeedKnots > 0 && std::isfinite(*p.cruisingSpeedKnots))))
        return Error{ErrorCode::invalidArgument, "Invalid profile"};
    auto db = navigation(engine.options().snapshot().storage);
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
    return {};
} catch (const std::exception &e) {
    return storageError(e);
}

Result<RoutingProfile> Routing::profile(std::string_view name) const try {
    auto db = navigation(engine.options().snapshot().storage);
    sqlite::Statement s(db.get(), "SELECT * FROM profiles_v1 WHERE name=?");
    s.bind(1, name);
    if (!s.row())
        return Error{ErrorCode::unavailable, "No such vessel profile"};
    RoutingProfile p{s.real(1), s.real(2),  s.real(3),  s.real(4),  s.real(5),  s.real(6),  s.real(7), s.real(8),
                     {},        s.real(10), s.real(11), s.real(12), s.real(13), s.real(14), s.real(15)};
    if (!s.null(9))
        p.cruisingSpeedKnots = s.real(9);
    if (!routing::valid(p))
        return Error{ErrorCode::corruptData, "Invalid saved dimensions"};
    return p;
} catch (const std::exception &e) {
    return storageError(e);
}

Result<void> Routing::saveRoute(std::string_view name, const RouteCandidate &route) const try {
    if (!named(name) || route.waypoints.size() < 2 || route.waypoints.size() > 2048)
        return Error{ErrorCode::invalidArgument, "Invalid route"};
    auto xml = writeRouteGpx(route);
    if (!readRouteGpx(xml))
        return Error{ErrorCode::invalidArgument, "Invalid route coordinates"};
    auto db = navigation(engine.options().snapshot().storage);
    sqlite::Statement s(db.get(), "INSERT OR REPLACE INTO routes_v1 VALUES(?,?)");
    s.bind(1, name);
    s.bind(2, xml);
    s.run();
    return {};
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

Result<RouteGuidance> Routing::guidance(const RouteCandidate &route, std::size_t activeLeg) const {
    auto nav = engine.navigation().snapshot();
    const auto &state = nav.state;
    if (!state.position || nav.stale || state.fix == FixQuality::lost || state.fix == FixQuality::absent)
        return Error{ErrorCode::unavailable, "Fresh position required"};
    if (activeLeg >= route.legs.size() || !(route.distanceNauticalMiles > 0))
        return Error{ErrorCode::invalidArgument, "Invalid route leg"};
    auto &leg = route.legs[activeLeg];
    auto geo = [](GeoPosition p) { return GeoPoint{p.longitude, p.latitude}; };
    auto to = ::chart::geodesicInverse(geo(*state.position), geo(leg.end));
    auto from = ::chart::geodesicInverse(geo(leg.start), geo(*state.position));
    constexpr double radians = std::numbers::pi / 180;
    constexpr double earth = 6371008.8;
    auto angle = (from.initialBearingDegrees - leg.bearingTrue) * radians;
    double arc = from.distanceMetres / earth;
    RouteGuidance g;
    g.activeWaypoint = leg.end;
    g.bearingTrue = to.initialBearingDegrees;
    // Follow the tangent of the WGS84 leg at the projected position.
    // Use a short forward step even at a waypoint, where the remaining
    // displacement can be zero or point back along the leg.
    g.distanceMeters = to.distanceMetres;
    g.crossTrackMeters = earth * std::asin(std::sin(arc) * std::sin(angle));
    g.alongTrackMeters = earth * std::atan2(std::sin(arc) * std::cos(angle), std::cos(arc));
    const auto along = std::clamp(g.alongTrackMeters, 0., leg.distanceNauticalMiles * 1852.);
    const auto start = geo(leg.start);
    const auto here = ::chart::geodesicDirect(start, leg.bearingTrue, along);
    const auto ahead = ::chart::geodesicDirect(start, leg.bearingTrue, along + 10.);
    g.desiredTrackTrue = ::chart::geodesicInverse(here, ahead).initialBearingDegrees;
    g.remainingMeters = g.distanceMeters;
    for (auto i = activeLeg + 1; i < route.legs.size(); ++i)
        g.remainingMeters += route.legs[i].distanceNauticalMiles * 1852;
    g.progress = std::clamp(1 - g.remainingMeters / (route.distanceNauticalMiles * 1852), 0., 1.);
    if (state.speedOverGroundKnots && state.courseOverGroundTrue) {
        g.velocityMadeGoodKnots =
            *state.speedOverGroundKnots * std::cos((*state.courseOverGroundTrue - g.bearingTrue) * radians);
        if (*g.velocityMadeGoodKnots > 0) {
            double seconds = g.distanceMeters * 3600 / (1852 * *g.velocityMadeGoodKnots);
            if (seconds < 365 * 86400.) {
                g.timeToWaypoint = std::chrono::seconds(std::llround(seconds));
                g.arrivalAtWaypoint = state.timestamp + *g.timeToWaypoint;
            }
        }
    }
    return g;
}

Result<Operation> Routing::prepare(GeoBounds bounds) const {
    return engine.submit([bounds, &q = engine.queries(), storage = engine.options().snapshot().storage](
                             std::stop_token stop, const auto &progress) -> Result<void> {
        auto survey = q.routingEvidence(bounds, stop);
        if (!survey)
            return survey.error();
        if (!survey.value().complete)
            return Error{ErrorCode::unavailable, "Incomplete preparation query"};
        if (survey.value().features.empty())
            return Error{ErrorCode::noCoverage, "No features in bounds"};
        progress(.5);
        return routing::prepareGeometry(survey.value(), storage, stop);
    });
}

namespace routing {
// Only reduce geometry for graph construction. The validator always reads original features.
Result<void> prepareGeometry(Observations &data, const StorageOptions &settings, std::stop_token stop) {
    try {
        auto base = settings.cacheDirectory.empty() ? ::chart::defaultCacheDirectory() : settings.cacheDirectory;
        auto db = open(base / "routing.sqlite");
        sqlite::execute(db.get(), "CREATE TABLE IF NOT EXISTS outlines_v1(key TEXT PRIMARY KEY,wkb BLOB NOT "
                                  "NULL,checksum INTEGER NOT NULL) WITHOUT ROWID");
        sqlite::Statement read(db.get(), "SELECT wkb,checksum FROM outlines_v1 WHERE key=?");
        sqlite::Statement write(db.get(), "INSERT OR REPLACE INTO outlines_v1 VALUES(?,?,?)");
        sqlite::execute(db.get(), "BEGIN");
        auto checksum = [](sqlite::Bytes bytes) {
            ::chart::Xxh64 hash;
            hash.add(bytes.data(), bytes.size());
            return static_cast<std::int64_t>(hash.value());
        };
        size_t written = 0;
        for (auto &f : data.features) {
            if (stop.stop_requested())
                return Error{ErrorCode::cancelled, "Preparation cancelled"};
            auto &bytes = f.geometryWkb;
            if (bytes.size() < 512 || f.id.fingerprint.empty())
                continue;
            ::chart::Xxh64 hash;
            hash.add(bytes.data(), bytes.size());
            auto key = std::format("{}:{:016x}", f.id.fingerprint, hash.value());
            read.bind(1, key);
            if (read.row() && !read.bytes(0).empty() && read.bytes(0).size() < bytes.size() &&
                checksum(read.bytes(0)) == read.integer(1)) {
                bytes = read.blob(0);
                read.reset();
                continue;
            }
            read.reset();
            OGRGeometry *raw{};
            if (OGRGeometryFactory::createFromWkb(bytes.data(), nullptr, &raw, bytes.size(), wkbVariantIso) !=
                OGRERR_NONE)
                continue;
            std::unique_ptr<OGRGeometry> shape(raw);
            if (shape->getDimension() == 0)
                continue;
            std::unique_ptr<OGRGeometry> simple(shape->SimplifyPreserveTopology(0.000001));
            if (!simple || simple->WkbSize() >= bytes.size())
                continue;
            std::vector<std::uint8_t> smaller(simple->WkbSize());
            if (simple->exportToWkb(wkbNDR, smaller.data(), wkbVariantIso) != OGRERR_NONE)
                continue;
            bytes = std::move(smaller);
            if (written < (8U << 20)) {
                write.bind(1, key);
                write.bind(2, bytes);
                write.bind(3, checksum(bytes));
                write.run();
                written += bytes.size();
            }
        }
        sqlite::execute(db.get(), "COMMIT");
        if (written >= (8U << 20))
            return Error{ErrorCode::resourceLimit, "Preparation write limit reached"};
        return {};
    } catch (const std::exception &e) {
        return storageError(e);
    }
}
} // namespace routing
} // namespace bbn::chart
