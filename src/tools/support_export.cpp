// Copyright (c) 2026 Mikhail Grushinskiy
// Headless pack generation. The codecs and compositors are shared with the viewer.
#include "cache/cache_file.hpp"
#include "charts/pack_roots.hpp"
#include "downloader/http_fetch.hpp"
#include "downloader/pack_retry.hpp"
#include "hydro/hydro.hpp"
#include "hydro/iwls.hpp"
#include "hydro/forecast_availability.hpp"
#include "hydro/forecast_samples.hpp"
#include "hydro/supplement.hpp"
#include "relief/relief_loader.hpp"
#include "relief/world_relief.hpp"
#include "sqlite/sqlite.hpp"
#include "scheduler/worker_pool.hpp"
#include "terrain/regional_terrain.hpp"
#include "terrain/packed_depth.hpp"
#include "terrain/terrain_source.hpp"
#include "terrain/terrain_store.hpp"

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <array>
#include <deque>
#include <future>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <semaphore>
#include <system_error>
#include <thread>

namespace chart::hydro {
std::string retrieve(const std::filesystem::path&, Product, const Station*, Time, unsigned, std::stop_token);
}

namespace {
using namespace chart;
using namespace std::chrono;
using Path = std::filesystem::path;

// The live pilot must never replace full catalogue acquisition in a pack build.
void hydrography(const Path& cache, unsigned window, bool pilot = false, const Path& snapshot = {}) {
    using namespace chart::hydro;
    if (window == 0 || window > 90) throw std::invalid_argument("Expected 1 to 90 days");
    HttpFetchSession session;
    const auto dir = cache / "hydro";
    std::filesystem::create_directories(dir);
    auto now = floor<seconds>(system_clock::now());
    const auto start = floor<days>(now);
    EventDenials eventDenials;
    for (const auto product : {Product::tide, Product::current}) {
        // A release must prepare exactly the station inventories in its input digest.
        const auto catalogue = [&]() -> std::string {
            if (snapshot.empty()) return retrieve(dir,product,nullptr,start,0,{});
            const auto file = product == Product::tide ? "tidepredictions.json" : "currentpredictions.json";
            const auto bytes = readWholeFile(snapshot/file,12u<<20);
            if (bytes.empty()) throw std::runtime_error("Empty NOAA station inventory");
            return {reinterpret_cast<const char*>(bytes.data()),bytes.size()};
        }();
        auto rows = parseCatalogue(catalogue,product);
        if (pilot) {
            // Honolulu and Nonopapa (its subordinate), Pollock Rip and Eastport.
            std::erase_if(rows, [product](const Station& s) {
                if (product == Product::tide) return s.id != "1612340" && s.id != "1610367";
                return s.bin != 1 || (s.id != "ACT1616" && s.id != "ACT0091");
            });
            if (rows.size() != 2 || rows[0].subordinate == rows[1].subordinate)
                throw std::runtime_error("NOAA pilot station catalogue changed");
        }
        ingest(cache,product,rows);
        const auto file = (dir / "hydro.sqlite").u8string();
        auto db = sqlite::open(reinterpret_cast<const char*>(file.c_str()),SQLITE_OPEN_READWRITE);
        sqlite::Statement find(db.get(),"SELECT id FROM stations WHERE product=? AND external=? AND bin=?");
        sqlite::execute(db.get(),"CREATE TABLE IF NOT EXISTS unavailable(station INTEGER PRIMARY KEY,reason TEXT)");
        for (const auto& station : rows) {
            find.bind(1,int(product)); find.bind(2,station.id); find.bind(3,station.bin);
            if (!find.row()) throw std::runtime_error("Missing station "+station.id);
            const auto key = find.integer(0);
            find.reset();
            const auto markUnavailable = [&](const PredictionUnavailable& error) {
                if (pilot) throw std::runtime_error("Missing pilot forecast for "+station.id);
                chart::hydro::markUnavailable(db.get(),key,error.what());
                std::cout << "Unavailable forecast " << station.id << " bin " << station.bin
                          << ": " << error.what() << '\n';
            };
            if (!station.subordinate) {
                Series series{station,Kind::prediction,{}};
                // NOAA permits a year for regular tides and a month for regular currents.
                const auto step = product == Product::tide ? window : 27u;
                bool unavailable = false;
                for (unsigned offset=0; offset<window; offset+=step) {
                    std::vector<Sample> segment;
                    try {
                        segment = forecastSamples(station,start+days(offset),std::min(step,window-offset),
                            [&](sys_days begin,unsigned span) {
                                std::this_thread::sleep_for(250ms);
                                return retrieve(dir,product,&station,begin,span,{});
                            });
                    } catch (const PredictionUnavailable& error) {
                        if (!series.samples.empty()) throw;
                        // A current range can span several 27-day calls. Require
                        // all of them to be denied before probing extrema.
                        unavailable=true;
                        if (offset+step<window) continue;
                        try {
                            (void)forecastEvents(station,now,window,[&](const std::string& url) {
                                std::this_thread::sleep_for(250ms);
                                return fetchProduct(dir,url,{});
                            });
                        } catch (const PredictionUnavailable&) {
                            if (product==Product::tide)
                                markUnavailable(PredictionUnavailable("NOAA returned no MLLW samples or events for this window"));
                            else markUnavailable(error);
                            break;
                        }
                        throw std::runtime_error("NOAA events available without regular samples for "+station.id);
                    }
                    if (unavailable) throw std::runtime_error("Partial NOAA sample coverage for "+station.id);
                    for (const auto& sample : segment) {
                        if (!series.samples.empty() && sample.utc <= series.samples.back().utc) continue;
                        if (!series.samples.empty() && sample.utc-series.samples.back().utc > minutes(10))
                            throw std::runtime_error("Missing NOAA samples for "+station.id);
                        series.samples.push_back(sample);
                    }
                }
                if (unavailable) continue;
                if (series.samples.empty() || series.samples.front().utc > now ||
                    series.samples.back().utc < start+days(window))
                    throw std::runtime_error("Incomplete NOAA forecast for "+station.id);
                save(cache,series);
            }
            Series events{station,Kind::events,{}};
            // Request extrema/slack only. Live observations stay in the local cache.
            try {
                supplement(db.get(),dir,key,events,Request{product,station.position,window},now,{},false);
            } catch (const PredictionUnavailable& error) {
                if (station.subordinate) {
                    markUnavailable(error);
                    continue;
                }
                // Only a confirmed denial of the entire event window can
                // leave a reference with samples alone. Keep those samples.
                if (pilot) throw;
                eventDenials.emplace_back(key,error.what());
                std::cout << "Unavailable reference events " << station.id << " bin " << station.bin
                          << ": " << error.what() << '\n';
            }
            sqlite::Statement clear(db.get(),"DELETE FROM unavailable WHERE station=?");
            clear.bind(1,key);
            clear.run();
            if (station.subordinate && (!events.nextEvent(now) || events.events.back().utc < start+days(window)-days(1)))
                throw std::runtime_error("Missing or truncated subordinate predictions for "+station.id);
        }
        if (product==Product::current) replaceEventDenials(db.get(),eventDenials);
    }
}

// The pipeline has already checked the notice and pinned the station snapshot.
// CHS predictions are a separate, explicitly selected evaluation product.
void canadianPredictions(const Path& cache, unsigned window, const Path& snapshot) {
    using namespace chart::hydro;
    if (window<1 || window>90) throw std::runtime_error("Invalid IWLS window");
    HttpFetchSession session;
    std::ifstream input(snapshot/"iwls.json");
    const auto sites=iwls::catalogue(nlohmann::json::parse(input));
    std::vector<Station> stations;
    for (const auto& site:sites) stations.push_back(site.station);
    ingest(cache,Product::tide,stations);
    const auto file=(cache/"hydro/hydro.sqlite").u8string();
    auto db=sqlite::open(reinterpret_cast<const char*>(file.c_str()),SQLITE_OPEN_READWRITE);
    sqlite::execute(db.get(),"CREATE TABLE IF NOT EXISTS unavailable(station INTEGER PRIMARY KEY,reason TEXT)");
    const auto start=floor<days>(system_clock::now());
    unsigned unavailable{};
    for (const auto& site:sites) {
        auto series=iwls::forecast(site,start,window,[&](Time from,Time to) {
            const auto url=std::format("https://api-iwls.dfo-mpo.gc.ca/api/v1/stations/{}/data?"
                "time-series-code=wlp&from={:%FT%T}Z&to={:%FT%T}Z&resolution=FIVE_MINUTES",site.key,from,to);
            std::this_thread::sleep_for(250ms);
            return nlohmann::json::parse(packRequest([&]{ return fetchProduct(cache/"hydro",url,{}); }));
        });
        sqlite::Statement find(db.get(),"SELECT id FROM stations WHERE product=2 AND external=? AND bin=?");
        find.bind(1,site.station.id);
        find.bind(2,site.station.bin);
        if (!find.row()) throw std::runtime_error("Missing IWLS station "+site.station.id);
        const auto key=find.integer(0);
        find.reset();
        if (series.samples.empty()) {
            markUnavailable(db.get(),key,"CHS returned no WLP predictions for this inactive station and window");
            ++unavailable;
            std::cout<<"Unavailable IWLS forecast "<<site.station.id<<'\n';
        } else {
            save(cache,series);
            sqlite::Statement clear(db.get(),"DELETE FROM unavailable WHERE station=?");
            clear.bind(1,key);
            clear.run();
        }
    }
    if (unavailable==sites.size()) throw std::runtime_error("No usable IWLS predictions");
    std::cout<<"IWLS prediction stations "<<stations.size()<<'\n';
}

// Run in a new process after relocating the registry. Use the same station
// selection and sample interpolation as the viewer, with an empty cache.
void checkHydroPilot(const Path& packs, const Path& emptyCache) {
    using namespace chart::hydro;
    if (std::filesystem::exists(emptyCache)) throw std::runtime_error("Expected unused cache path");
    setPackRoot(packs);
    const auto now = floor<seconds>(system_clock::now());
    struct Site { Product product; GeoPoint position; const char* id; bool subordinate; };
    constexpr Site sites[]{
        {Product::tide, {-157.86453,21.30333}, "1612340", false},
        {Product::tide, {-160.235,21.87}, "1610367", true},
        {Product::current, {-69.9833,41.55}, "ACT1616", false},
        {Product::current, {-66.98333,44.9}, "ACT0091", true}
    };
    for (const auto& site : sites) {
        const Request query{site.product, site.position, 1, true, 1, 10000};
        const auto report = prepare(emptyCache, query);
        if (report.downloaded || report.stations.size() != 1)
            throw std::runtime_error(std::string("Offline station lookup failed for ")+site.id);
        const auto& series = report.stations.front();
        if (series.station.id != site.id || series.station.subordinate != site.subordinate || series.observed ||
            (site.product == Product::current && series.station.bin != 1))
            throw std::runtime_error(std::string("Incorrect installed product for ")+site.id);
        if (site.subordinate) {
            if (!series.nextEvent(now) || !series.nextEvent(now+days(88)) || series.at(now))
                throw std::runtime_error(std::string("Invalid event coverage for ")+site.id);
        } else if (!series.at(now) || !series.at(now+days(89)) || series.at(series.samples.back().utc+seconds(1))) {
            throw std::runtime_error(std::string("Invalid time series coverage for ")+site.id);
        }
        std::cout << site.id << " samples=" << series.samples.size() << " events=" << series.events.size() << '\n';
    }
    if (std::filesystem::exists(emptyCache)) throw std::runtime_error("Offline lookup populated local cache");
}

// Parse complete records only. Never treat a partial final row as a clean EOF.
void forEachRun(const Path& runs, const auto& visit) {
    std::ifstream input(runs);
    if (!input) throw std::runtime_error("Cannot open terrain runs");
    std::uint64_t count{};
    while (!(input >> std::ws).eof()) {
        int z, y, first, last;
        if (!(input >> z >> y >> first >> last) || !validTerrainTileId({z,first,y}) ||
            !validTerrainTileId({z,last,y}) || first > last)
            throw std::runtime_error("Invalid export tile span");
        visit(z,y,first,last);
        count += static_cast<std::uint64_t>(last-first)+1;
    }
    if (!count || input.bad()) throw std::runtime_error("Cannot read terrain runs");
    std::cout << count << " terrain tiles processed\n";
}

// Child processes that write the GEBCO crops of a large plan.
class GebcoExports {
public:
    GebcoExports() = default;
    GebcoExports(const GebcoExports&) = delete;
    GebcoExports& operator=(const GebcoExports&) = delete;
    ~GebcoExports() {
        for (const auto child : children_) ::kill(child, SIGTERM);
        for (const auto child : children_) (void)status(child);
    }

    // Only safe while this process has a single thread.
    void start(PackReliefPlan& plan, const Path& cache) {
        for (auto& share : splitPackGebco(plan, std::clamp(std::thread::hardware_concurrency(), 1U, 4U))) {
            std::cout.flush();
            const auto child = ::fork();
            if (child < 0) throw std::system_error(errno, std::generic_category(), "Start GEBCO export");
            if (child == 0) ::_exit(run(std::move(share), cache));
            children_.push_back(child);
        }
    }

    void finish() {
        bool failed{};
        while (!children_.empty()) {
            failed |= status(children_.back()) != 0;
            children_.pop_back();
        }
        if (failed) throw std::runtime_error("GEBCO export process failed");
    }

private:
    static int run(PackReliefPlan share, const Path& cache) {
        try {
            // It reads each part of the grids once.
            ::setenv("GDAL_CACHEMAX", "256", 0);
            downloadPackRelief(std::move(share), cache, {});
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << std::endl;
            return 1;
        }
    }

    static int status(pid_t child) {
        int result{};
        while (::waitpid(child, &result, 0) < 0) {
            if (errno != EINTR) return -1;
        }
        return result;
    }

    std::vector<pid_t> children_;
};

void terrainInputs(const Path& cache, const Path& windows, bool transfer) {
    std::ifstream in(windows);
    std::vector<Bounds> areas;
    while (in && !(in >> std::ws).eof()) {
        Bounds area;
        if (!(in >> area.west >> area.south >> area.east >> area.north))
            throw std::runtime_error("Invalid terrain window");
        areas.push_back(area);
    }
    if (in.bad() || areas.empty()) throw std::runtime_error("Missing terrain windows");
    auto plan = planPackRelief(areas);
    std::cout << "windows=" << plan.windows << " requests=" << plan.requests << " unique=" << plan.unique;
    for (const auto& info : reliefProviders()) {
        const auto& tiles = plan.tiles.at(static_cast<std::size_t>(info.id));
        if (!tiles.empty()) std::cout << ' ' << info.key << '=' << tiles.size();
    }
    std::cout << std::endl;
    if (!transfer) return;
    GebcoExports gebco;
    gebco.start(plan, cache);
    downloadPackRelief(std::move(plan),cache,[](auto done,auto total,std::string_view label) {
        if (done==1 || done%256==0 || done==total)
            std::clog << "Regional inputs " << done << '/' << total << ' ' << label << '\n';
    });
    gebco.finish();
    std::filesystem::remove(cache / worldReliefCacheDirectory / worldIdentifierGrid);
}

// This Lake Michigan tile includes NOAA soundings just off Chicago
// (87.63564 W, 41.94191 N). Check the actual worker path without depending
// on an exact sounding value that might change in the next ENC edition.
void checkLakeMichigan(const HeightTile& parent, const Path& index) {
    const auto detail = refinePackedTerrain(parent,{16,16814,24342});
    if (!detail) throw std::runtime_error("Missing Chicago terrain parent");
    const auto tile = applyChartDepths(index,detail);
    std::size_t samples{};
    for (std::size_t i=0; i<tile->elevations.size(); ++i) {
        const auto source=tile->sampleSource(i);
        if (source < tile->contributions.size() && tile->contributions[source].datum=="S57:25" &&
            tile->classification[i]==TerrainSurface::water && tile->elevations[i]>145 &&
            tile->elevations[i]<176) ++samples;
    }
    if (!samples) throw std::runtime_error("Missing Lake Michigan chart depths off Chicago");
    std::cout << "Lake Michigan: " << samples << " IGLD85 seabed samples off Chicago\n";
}

void checkTerrain(const Path& registry, const Path& runs) {
    setPackRoot(registry);
    const auto dir = runs.parent_path();
    if (dir.parent_path().parent_path().filename()=="noaa-lakes-rivers-3d") {
        const auto parent = installedTerrain({12,1050,1521});
        if (!parent) throw std::runtime_error("Missing Chicago terrain");
        checkLakeMichigan(*parent,dir/"depths.sqlite");
    }
    // Only the immutable installed reader is reachable here. No source grids,
    // chart preparation or writable generated-data store are opened.
    forEachRun(runs, [](int zoom, int y, int first, int last) {
        for (TerrainTileId id{zoom, first, y}; id.x <= last; ++id.x) {
            const auto tile = installedTerrain(id);
            if (!tile || tile->id != id || tile->contributions.empty())
                throw std::runtime_error("Missing installed terrain tile or provenance");
        }
    });
}

void terrain(const Path& cache, const Path& runs) {
    WorldTerrainSource world(cache);
    (void)world.refresh();
    RegionalTerrainInventory regional(cache);
    (void)regional.refresh();
    PackTerrainComposer composer;
    TerrainStore output(cache / terrainStoreCacheDirectory / "pack.sqlite3", 1ULL << 40);

    // Tiles next to each other sample the same source crops, so a task takes a
    // square block of them. The rows that a block spans form a band. Bands are
    // written in turn, which keeps the order of the input whatever order the
    // workers finish in.
    struct Row { int zoom, y, first, last; };
    struct Tile {
        TerrainTileId id;
        std::shared_ptr<const HeightTile> heights;
        std::optional<TerrainSamples> samples;
    };
    struct Band {
        std::vector<Tile> tiles;
        std::vector<std::future<void>> blocks;
    };
    constexpr int blockSide = 16;
    std::vector<Row> rows;
    forEachRun(runs, [&](int zoom, int y, int first, int last) { rows.push_back({zoom, y, first, last}); });

    const auto prepare = [&](Tile& tile) {
        tile.heights = world.loadForExport(tile.id);
        if (!tile.heights) throw std::runtime_error("Missing world terrain");
        const auto sources = regional.sources(tile.id);
        if (!sources.rasters.empty()) {
            bool complete{};
            auto composed = composer.compose(*tile.heights, sources, complete);
            if (!complete) throw std::runtime_error("Incomplete regional source coverage");
            if (composed) tile.heights = std::move(composed);
        }
        tile.samples.emplace(*tile.heights);
    };
    std::deque<std::shared_ptr<Band>> bands;
    // The scheduler refuses work beyond a fixed queue. A band of a wide region
    // has more blocks than that, so each one waits for room.
    std::counting_semaphore<> room{0};
    struct Slot {
        std::counting_semaphore<>& room;
        ~Slot() { room.release(); }
    };
    // The main thread mostly waits for the workers. SQLite needs little of it.
    WorkerPool workers(0, {}, WorkerPool::CountPolicy::headless);
    room.release(std::ptrdiff_t{4} * workers.size());
    std::size_t pending{};
    const auto writeBand = [&] {
        const auto band = std::move(bands.front());
        bands.pop_front();
        for (auto& block : band->blocks) block.get();
        std::vector<TerrainCacheEntry> entries;
        entries.reserve(band->tiles.size());
        for (const auto& tile : band->tiles) {
            entries.push_back({"bbn-pack-v1", *tile.heights, {.prepared = true}, &*tile.samples});
        }
        if (output.writeBatch(entries) != entries.size()) throw std::runtime_error("Terrain pack write failed");
        pending -= band->tiles.size();
    };
    for (auto row = rows.begin(); row != rows.end();) {
        auto band = std::make_shared<Band>();
        std::map<int, std::vector<std::size_t>> blocks;
        const auto start = *row;
        for (; row != rows.end() && row->zoom == start.zoom && row->y / blockSide == start.y / blockSide; ++row) {
            for (int x = row->first; x <= row->last; ++x) {
                blocks[x / blockSide].push_back(band->tiles.size());
                band->tiles.push_back({{row->zoom, x, row->y}, {}, {}});
            }
        }
        pending += band->tiles.size();
        for (auto& [column, indices] : blocks) {
            room.acquire();
            band->blocks.push_back(workers.submit(Priority::coarseTerrain, [&prepare, &room, band, indices = std::move(indices)] {
                const Slot slot{room};
                for (const auto index : indices) prepare(band->tiles[index]);
            }));
        }
        bands.push_back(std::move(band));
        // Queue enough blocks to keep every worker busy during a write.
        while (bands.size() > 1 && pending > std::size_t{4} * blockSide * blockSide * workers.size()) writeBand();
    }
    while (!bands.empty()) writeBand();
}
} // namespace

int main(int argc, char** argv) try {
    if (argc==5 && std::string_view(argv[2])=="iwls-snapshot") {
        canadianPredictions(argv[1],std::stoul(argv[3]),argv[4]);
        return 0;
    }
    if (argc == 5 && std::string_view(argv[2]) == "hydro-snapshot") {
        if (!std::filesystem::is_directory(argv[4])) throw std::invalid_argument("Missing NOAA catalogues");
        hydrography(argv[1],std::stoul(argv[3]),false,argv[4]);
        return 0;
    }
    if (argc != 4) throw std::invalid_argument("bbn-support-export CACHE hydro DAYS | CACHE hydro-snapshot DAYS DIRECTORY | CACHE hydro-pilot 90 | PACKS check-hydro-pilot EMPTY-CACHE | CACHE terrain-plan WINDOWS | CACHE terrain-inputs WINDOWS | CACHE terrain RUNS | INSTALLED chart-depths DATABASE | PACKS check-terrain RUNS");
    const std::string action = argv[2];
    if (action == "hydro") hydrography(argv[1],std::stoul(argv[3]));
    else if (action == "hydro-pilot" && std::string_view(argv[3]) == "90") hydrography(argv[1],90,true);
    else if (action == "check-hydro-pilot") checkHydroPilot(argv[1],argv[3]);
    else if (action == "terrain-inputs" || action == "terrain-plan")
        terrainInputs(argv[1],argv[3],action == "terrain-inputs");
    else if (action == "chart-depths") {
        exportChartDepths(argv[1],argv[3]);
        if (Path(argv[1]).parent_path().filename()=="noaa-lakes-rivers") {
            HeightTile lake;
            lake.id = {12,1050,1521};
            lake.elevations.fill(176);
            lake.provenance.source="Copernicus GLO-30 Public";
            checkLakeMichigan(lake,argv[3]);
        }
    }
    else if (action == "terrain") terrain(argv[1],argv[3]);
    else if (action == "check-terrain") checkTerrain(argv[1],argv[3]);
    else throw std::invalid_argument("Unknown export type");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
