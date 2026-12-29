#include "hydro/civil_time.hpp"
#include "hydro/packed_harmonics.hpp"
#include "hydro/norway.hpp"
#include "hydro/supplement.hpp"
#include "hydro/hydro.hpp"
#include "charts/pack_roots.hpp"
#include "cache/cache_file.hpp"
#include "cache/cache_lock.hpp"
#include "downloader/http_fetch.hpp"
#include "serde/binary.hpp"
#include "sqlite/sqlite.hpp"
#include "util/xxhash64.hpp"

#include <format>
#include <numbers>
#include <optional>
#include <system_error>
#include <thread>

namespace chart::hydro {
using namespace std::chrono;
using namespace std::chrono_literals;
using Path = std::filesystem::path;
using sqlite::Statement;
std::string retrieve(const Path&, Product, const Station*, Time, unsigned, std::stop_token);

namespace {
constexpr int productId(Provider provider, Product product) {
    return static_cast<int>(provider)*2 + static_cast<int>(product);
}
std::string filename(Provider provider, std::uint64_t key) {
    return std::format("{}/{:016x}.bin", provider == Provider::xtide ? "xtide" :
        provider == Provider::norway ? "norway" : provider == Provider::canada ? "canada" : "noaa",key);
}
sqlite::Connection openStore(const Path& cache) {
    auto dir = cache / "hydro";
    std::filesystem::create_directories(dir / "noaa");
    auto name = (dir / "hydro.sqlite").u8string();
    auto db = sqlite::open(reinterpret_cast<const char*>(name.c_str()), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    sqlite3_busy_timeout(db.get(), 2000);
    sqlite::execute(db.get(), R"(
        PRAGMA journal_mode=WAL;
        PRAGMA wal_autocheckpoint=128;
        PRAGMA cache_size=-1024;
        CREATE TABLE IF NOT EXISTS stations(
          id INTEGER PRIMARY KEY, product INTEGER, external TEXT, bin INTEGER, name TEXT,
          lon INTEGER, lat INTEGER, depth REAL, subordinate INTEGER, reference TEXT, checked INTEGER,
          UNIQUE(product,external,bin));
        CREATE VIRTUAL TABLE IF NOT EXISTS bounds USING rtree_i32(id,x0,x1,y0,y1);
        CREATE TABLE IF NOT EXISTS files(
          path TEXT PRIMARY KEY, bytes INTEGER, checksum INTEGER, start INTEGER, end INTEGER);
        CREATE TABLE IF NOT EXISTS supplemental(
          station INTEGER, kind INTEGER, checked INTEGER, checksum INTEGER, PRIMARY KEY(station,kind)) WITHOUT ROWID;
        CREATE TABLE IF NOT EXISTS products(
          station INTEGER, kind INTEGER, path TEXT, PRIMARY KEY(station,kind)) WITHOUT ROWID;
    )");
    return db;
}

std::uint64_t checksum(serde::View bytes) {
    Xxh64 hash;
    hash.add(bytes.data(), bytes.size());
    return hash.value();
}

std::vector<Sample> load(sqlite3* db, const Path& cache, std::int64_t id, Time now, Provider provider) {
    Statement q(db, "SELECT path, bytes, checksum, start, end FROM products JOIN files USING(path) "
                    "WHERE station=? AND kind=?3 AND start<=?2 AND end>=?2");
    q.bind(1,id);
    q.bind(2,now.time_since_epoch().count());
    q.bind(3,int(provider == Provider::xtide ? Kind::harmonic : Kind::prediction));
    if (!q.row()) return {};
    const auto key = std::uint64_t(q.integer(2));
    const auto name = filename(provider,key);
    if (q.textView(0) != name) return {};
    auto bytes = readWholeFile(cache / "hydro" / name, 2<<20);
    if (bytes.size()!=std::size_t(q.integer(1)) || checksum(bytes)!=key || bytes.size()%16) return {};
    serde::Reader reader(bytes);
    std::vector<Sample> out;
    out.reserve(bytes.size()/16);
    for (std::size_t i=0; i<bytes.size()/16; ++i) {
        auto t = Time(seconds(reader.fixed<std::uint64_t>()));
        out.push_back({t,reader.fixed<float>(),reader.fixed<float>()});
    }
    return out;
}

// A station rowid and its product files belong to the same database.
// Never resolve a packed product using a writable database's rowid.
template<class F>
void withInstalledHydro(F visit) {
    const auto mounted = [] {
        for (const auto& root : packRoots())
            if (root.parent_path().filename() == "tides-currents") return root;
        return Path{};
    };
    // An update deletes the revision that it replaces, unless a lease is held.
    std::optional<CacheLock> lease;
    auto root = mounted();
    while (!root.empty()) {
        lease.reset();
        try {
            lease.emplace(Path(root) += ".lease", std::stop_token{}, LOCK_SH);
        } catch (const std::system_error& error) {
            // Whoever may not write here can still read the pack.
            if (error.code() != std::errc::permission_denied &&
                error.code() != std::errc::read_only_file_system) throw;
        }
        // The update can have come before the lease.
        auto current = mounted();
        if (current == root) break;
        root = std::move(current);
    }
    if (root.empty()) return;
    const auto path = (root / "hydro" / "hydro.sqlite").u8string();
    auto db = sqlite::open(reinterpret_cast<const char*>(path.c_str()), SQLITE_OPEN_READONLY);
    sqlite::execute(db.get(), "PRAGMA trusted_schema=OFF; PRAGMA cache_size=-512");
    visit(db.get(),root);
}

using Candidate = std::pair<std::int64_t, Station>;
std::vector<Candidate> candidates(sqlite3* db, const Request& r) {
    std::vector<Candidate> result;
    const auto p = r.position;
    const double dy = r.radiusMetres / 110000.;
    const auto lat = std::abs(p.latitude)+dy;
    const double dx = lat >= 89.9 ? 180 : std::min(180.,dy/std::cos(lat*std::numbers::pi/180));
    // Keep the R-tree outermost. The product index alone scans the whole regional catalog.
    Statement q(db, "SELECT id,external,name,lon,lat,bin,depth,subordinate,reference FROM bounds "
        "CROSS JOIN stations USING(id) WHERE x1>=? AND x0<=? AND y1>=? AND y0<=? AND product=?");
    for (double x : {p.longitude, p.longitude-360, p.longitude+360}) {
        if (x+dx < -180 || x-dx > 180) continue;
        q.bind(1,(x-dx)*1e7); q.bind(2,(x+dx)*1e7);
        q.bind(3,(p.latitude-dy)*1e7); q.bind(4,(p.latitude+dy)*1e7);
        q.bind(5,productId(r.provider,r.product));
        while (q.row()) {
            Station s{};
            s.position = {q.integer(3)/1e7,q.integer(4)/1e7};
            const auto g = geodesicInverse(p,s.position);
            if (g.distanceMetres > r.radiusMetres) continue;
            s.distance = g.distanceMetres;
            s.bearing = g.initialBearingDegrees;
            s.id = q.text(1); s.name = q.text(2); s.product = r.product; s.provider = r.provider;
            s.bin = int(q.integer(5));
            if (!q.null(6)) s.depthMetres = q.real(6);
            s.subordinate = q.integer(7);
            s.reference = q.text(8);
            result.emplace_back(q.integer(0),std::move(s));
        }
        q.reset();
    }
    std::ranges::sort(result, {}, [](const Candidate& c) {
        const auto& s = c.second;
        return std::tuple{s.distance,std::string_view(s.id),s.depthMetres.value_or(std::numeric_limits<double>::infinity()),s.bin};
    });
    return result;
}

bool hasModel(sqlite3* db,std::int64_t id) {
    sqlite::Statement q(db,"SELECT 1 FROM harmonic_sites WHERE id=?");
    q.bind(1,id);
    return q.row();
}

std::vector<Candidate> installedCandidates(sqlite3* db,Request r) {
    auto rows=candidates(db,r);
    if (r.provider==Provider::noaa && harmonicPack(db)) {
        r.provider=Provider::xtide;
        for (auto& entry:candidates(db,r))
            if (hasModel(db,entry.first)) rows.push_back(std::move(entry));
        std::ranges::stable_sort(rows,{},[](const Candidate& c){return c.second.distance;});
    }
    return rows;
}
}

struct StationIndex::Impl {
    Path file;
    explicit Impl(const Path& cache) : file(cache / "hydro" / "hydro.sqlite") {}
};
StationIndex::StationIndex(const Path& cache) : impl_(std::make_unique<Impl>(cache)) {}
StationIndex::~StationIndex() = default;
std::vector<Station> StationIndex::nearby(Request r) const {
    if (!(r.radiusMetres > 0 && r.radiusMetres <= 100000 &&
        std::abs(r.position.latitude)<=90 && std::abs(r.position.longitude)<=180))
        throw std::invalid_argument("Invalid station query");
    std::vector<Station> out;
    if (std::filesystem::is_regular_file(impl_->file)) {
        const auto name = impl_->file.u8string();
        auto db = sqlite::open(reinterpret_cast<const char*>(name.c_str()),SQLITE_OPEN_READONLY);
        sqlite3_busy_timeout(db.get(),2000);
        for (auto& entry : candidates(db.get(),r)) {
            if (out.size() >= r.limit) break;
            out.push_back(std::move(entry.second));
        }
    }
    withInstalledHydro([&](sqlite3* db, const Path&) {
        for (auto& [id, station] : installedCandidates(db,r)) {
            if (std::ranges::none_of(out,[&](const Station& local) {
                    return local.id == station.id && local.bin == station.bin;
                })) out.push_back(std::move(station));
        }
    });
    std::ranges::stable_sort(out,{},&Station::distance);
    if (out.size() > r.limit) out.resize(r.limit);
    return out;
}

void ingest(const Path& cache, Product product, const std::vector<Station>& stations) {
    if (stations.empty()) throw std::invalid_argument("Empty catalogue");
    const auto provider = stations.front().provider;
    auto db = openStore(cache);
    sqlite::Transaction tx(db.get());
    Statement mark(db.get(), "UPDATE stations SET checked=0 WHERE product=?");
    mark.bind(1,productId(provider,product)); mark.run();
    Statement put(db.get(), "INSERT INTO stations(product,external,bin,name,lon,lat,depth,subordinate,reference,checked)"
        " VALUES(?,?,?,?,?,?,?,?,?,unixepoch()) ON CONFLICT(product,external,bin) DO UPDATE SET "
        "name=excluded.name,lon=excluded.lon,lat=excluded.lat,depth=excluded.depth,subordinate=excluded.subordinate,"
        "reference=excluded.reference,checked=excluded.checked RETURNING id");
    Statement index(db.get(),"INSERT OR REPLACE INTO bounds VALUES(?1,?2,?2,?3,?3)");
    for (const auto& s : stations) {
        if (s.provider != provider || s.product != product || s.id.empty() || !(std::abs(s.position.latitude)<=90 &&
            std::abs(s.position.longitude)<=180)) throw std::invalid_argument("Invalid station");
        const auto x = std::llround(s.position.longitude*1e7), y = std::llround(s.position.latitude*1e7);
        put.bind(1,productId(provider,product)); put.bind(2,s.id); put.bind(3,s.bin); put.bind(4,s.name);
        put.bind(5,x); put.bind(6,y);
        if (s.depthMetres) put.bind(7,*s.depthMetres); else put.bindNull(7);
        put.bind(8,int(s.subordinate)); put.bind(9,s.reference);
        if (!put.row()) throw std::runtime_error("Station insertion failed");
        index.bind(1,put.integer(0)); index.bind(2,x); index.bind(3,y);
        put.reset(); index.run(); index.reset();
    }
    sqlite::execute(db.get(),"DELETE FROM bounds WHERE id IN (SELECT id FROM stations WHERE checked=0);"
        "DELETE FROM supplemental WHERE station IN (SELECT id FROM stations WHERE checked=0);"
        "DELETE FROM products WHERE station IN (SELECT id FROM stations WHERE checked=0);"
        "DELETE FROM stations WHERE checked=0;");
    tx.commit();
}

void save(const Path& cache, const Series& series) {
    auto db = openStore(cache);
    if (series.samples.empty()) throw std::invalid_argument("No hydrographic samples");
    serde::Writer writer(2<<20);
    std::optional<Time> previous;
    for (auto s : series.samples) {
        if ((previous && s.utc <= *previous) || !std::isfinite(s.value) || !std::isfinite(s.north))
            throw std::invalid_argument("Invalid sample");
        writer.fixed<std::uint64_t>(s.utc.time_since_epoch().count());
        writer.fixed(s.value); writer.fixed(s.north);
        previous = s.utc;
    }
    auto hash = checksum(writer.data());
    auto name = filename(series.station.provider,hash);
    std::filesystem::create_directories((cache / "hydro" / name).parent_path());
    publishFile(cache / "hydro" / name, {writer.data()}, true);
    sqlite::Transaction tx(db.get());
    Statement file(db.get(),"INSERT OR REPLACE INTO files VALUES(?,?,?,?,?)");
    file.bind(1,name); file.bind(2,writer.data().size()); file.bind(3,std::bit_cast<std::int64_t>(hash));
    file.bind(4,series.samples.front().utc.time_since_epoch().count());
    file.bind(5,series.samples.back().utc.time_since_epoch().count());
    file.run();
    Statement link(db.get(),"INSERT OR REPLACE INTO products SELECT id,?,? FROM stations "
                           "WHERE product=? AND external=? AND bin=?");
    link.bind(1,int(series.kind)); link.bind(2,name); link.bind(3,productId(series.station.provider,series.station.product));
    link.bind(4,series.station.id); link.bind(5,series.station.bin); link.run();
    if (!sqlite3_changes(db.get())) throw std::runtime_error("Unknown hydrographic station");
    tx.commit();
}

std::optional<Sample> Series::at(Time utc) const {
    auto b = std::ranges::lower_bound(samples, utc, {}, &Sample::utc);
    if (b == samples.end()) return {};
    if (b->utc == utc) return *b;
    if (b == samples.begin() || kind == Kind::observation) return {};
    const auto a = b-1;
    if (b->utc-a->utc > 10min &&
        !(station.provider==Provider::canada && kind==Kind::prediction &&
          samples[1].utc-samples[0].utc==15min && b->utc-a->utc==15min))
        return {};
    const auto t = float((utc-a->utc).count()) / (b->utc-a->utc).count();
    return Sample{utc,std::lerp(a->value,b->value,t),std::lerp(a->north,b->north,t)};
}

static Report prepareLocal(const Path& cache, Request request, std::stop_token stop) {
    if (request.days < 1 || request.days > 28 || request.limit > 64 ||
        !(request.radiusMetres > 0 && request.radiusMetres <= 100000 &&
          std::abs(request.position.latitude)<=90 && std::abs(request.position.longitude)<=180))
        throw std::invalid_argument("Invalid hydrographic region or window");
    const auto dir = cache / "hydro";
    // Offline queries on a new machine can be satisfied entirely by installed
    // files. Do not create empty databases, WALs or locks for these lookups.
    if (request.offline && !std::filesystem::is_regular_file(dir / "hydro.sqlite")) return {};
    CacheLock lock(dir / "prepare.lock", stop);
    auto db = openStore(cache);
    HttpFetchSession session;
    const auto now = floor<seconds>(system_clock::now());
    const auto start = floor<days>(now);
    Report report;
    Statement count(db.get(),"SELECT count(*),min(checked) FROM stations WHERE product=?");
    count.bind(1,productId(request.provider,request.product));
    if (!count.row()) throw std::runtime_error("Missing station inventory");
    report.catalogue = unsigned(count.integer(0));
    bool refresh = !report.catalogue || Time(seconds(count.integer(1))) + days(7) < now;
    count.reset();
    const bool norwegian = request.provider == Provider::norway && request.product == Product::tide;
    if (request.provider != Provider::noaa && !norwegian) request.offline = true;
    if (!request.offline && refresh) {
        auto rows = norwegian ? norwegianStations(kartverket(dir,nullptr,start,0,stop)) :
            parseCatalogue(retrieve(dir,request.product,nullptr,start,0,stop),request.product);
        ingest(cache,request.product,rows);
        report.catalogue = unsigned(rows.size());
    }
    unsigned attempts{};
    auto nearby = candidates(db.get(),request);
    for (auto& [id,station] : nearby) {
        if (stop.stop_requested() || report.stations.size()>=request.limit) break;
        // Prefer independent sites over multiple depth bins at one site.
        if (station.subordinate || std::ranges::any_of(report.stations,[&](const Series& s) {
                return s.station.id==station.id;
            })) continue;
        Series series{station,request.provider == Provider::xtide ? Kind::harmonic : Kind::prediction,{}};
        try { series.samples = load(db.get(),cache,id,now,request.provider); }
        catch (const std::runtime_error&) { series.samples.clear(); }
        if (!request.offline && attempts < request.limit &&
            (series.samples.empty() || series.samples.back().utc < start + days(request.days))) {
            ++attempts;
            try {
                std::this_thread::sleep_for(250ms);
                auto samples = norwegian ?
                    norwegianLevels(kartverket(dir,&station,start,request.days,stop),station.id) :
                    parsePredictions(retrieve(dir,request.product,&station,start,request.days,stop),request.product);
                if (samples.front().utc > now || samples.back().utc < start + days(request.days))
                    throw std::runtime_error("Truncated station predictions");
                series.samples = std::move(samples);
                save(cache,series);
                ++report.downloaded;
            } catch (const std::exception&) {
                if (stop.stop_requested()) break;
            }
        }
        if (request.provider == Provider::noaa && !series.samples.empty() && !stop.stop_requested())
            supplement(db.get(),dir,id,series,request,now,stop);
        if (!series.samples.empty()) prepareCivilTime(series,stationZone(station));
        if (!series.samples.empty()) report.stations.push_back(std::move(series));
    }
    // Subordinate corrections are applied by NOAA. Only discrete extrema
    // and slack predictions are available. Never synthesize a curve.
    if (request.provider == Provider::noaa) {
        unsigned remaining=std::min(2u,request.limit);
        for (const auto& [id,station] : nearby) {
            if (!remaining || stop.stop_requested()) break;
            if (!station.subordinate || std::ranges::any_of(report.stations,[&](const Series& s) {
                    return s.station.id==station.id;
                })) continue;
            --remaining;
            Series events{station,Kind::events,{}};
            supplement(db.get(),dir,id,events,request,now,stop);
            if (!events.nextEvent(now)) continue;
            prepareCivilTime(events,stationZone(station));
            report.stations.push_back(std::move(events));
        }
    }
    return report;
}

Report prepare(const Path& cache, Request request, std::stop_token stop) {
    if (request.days<1 || request.days>28 || request.limit>64 ||
        !(request.radiusMetres>0 && request.radiusMetres<=100000 &&
          std::abs(request.position.latitude)<=90 && std::abs(request.position.longitude)<=180))
        throw std::invalid_argument("Invalid hydrographic region or window");
    // Prefer a nearby installed model before attempting a provider download.
    // Preserve the online fallback outside its coverage.
    bool installed=false;
    if (request.provider==Provider::noaa || request.provider==Provider::xtide) {
        withInstalledHydro([&](sqlite3* db,const Path&) {
            if (!harmonicPack(db)) return;
            auto query=request;
            query.provider=Provider::xtide;
            installed=installed || std::ranges::any_of(candidates(db,query),
                [&](const Candidate& c){ return hasModel(db,c.first); });
        });
    }
    auto report = installed ? Report{} : prepareLocal(cache,request,stop);
    const auto original=request;
    request.offline = true;
    const auto now = floor<seconds>(system_clock::now());
    withInstalledHydro([&](sqlite3* db, const Path& root) {
        const bool models=harmonicPack(db);
        sqlite::Statement count(db,"SELECT count(*) FROM stations WHERE product IN (?,?)");
        count.bind(1,productId(request.provider,request.product));
        count.bind(2,productId(models && request.provider==Provider::noaa ?
                               Provider::xtide : request.provider,request.product));
        if (count.row()) report.catalogue=std::max(report.catalogue,unsigned(count.integer(0)));
        unsigned accepted{};
        for (auto& [id, station] : installedCandidates(db,request)) {
            if (stop.stop_requested() || accepted >= request.limit) break;
            if (std::ranges::any_of(report.stations,[&](const Series& local) {
                    return local.station.id == station.id;
                })) continue;
            Series series{station,station.subordinate ? Kind::events :
                request.provider == Provider::xtide ? Kind::harmonic : Kind::prediction,{}};
            const bool harmonic=models && station.provider==Provider::xtide && hasModel(db,id);
            if (harmonic) series=evaluateHarmonics(db,id,station,now,request.days);
            else series.samples = load(db,root,id,now,request.provider);
            if (!harmonic && request.provider == Provider::noaa)
                supplement(db,root / "hydro",id,series,request,now,stop);
            if (series.samples.empty() && !series.nextEvent(now)) continue;
            if (series.observed && !series.observed->recent(now)) series.observed.reset();
            prepareCivilTime(series,stationZone(station));
            report.stations.push_back(std::move(series));
            ++accepted;
        }
        std::ranges::stable_sort(report.stations,{},[](const Series& s) { return s.station.distance; });
        if (report.stations.size() > request.limit) report.stations.resize(request.limit);
    });
    if (installed && report.stations.empty() && !stop.stop_requested())
        return prepareLocal(cache,original,stop);
    return report;
}
}
