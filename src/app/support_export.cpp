// Copyright (c) 2026 Mikhail Grushinskiy
// Headless pack generation. The codecs and compositors are shared with the viewer.
#include "charts/pack_roots.hpp"
#include "downloader/http_fetch.hpp"
#include "hydro/hydro.hpp"
#include "hydro/supplement.hpp"
#include "relief/relief_loader.hpp"
#include "sqlite/sqlite.hpp"
#include "scheduler/worker_pool.hpp"
#include "terrain/regional_terrain.hpp"
#include "terrain/terrain_source.hpp"
#include "terrain/terrain_store.hpp"

#include <chrono>
#include <array>
#include <deque>
#include <future>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

namespace chart::hydro {
std::string retrieve(const std::filesystem::path&, Product, const Station*, Time, unsigned, std::stop_token);
}

namespace {
using namespace chart;
using namespace std::chrono;
using Path = std::filesystem::path;

void hydrography(const Path& cache, unsigned window) {
    using namespace chart::hydro;
    if (window == 0 || window > 90) throw std::invalid_argument("Expected 1 to 90 days");
    HttpFetchSession session;
    const auto dir = cache / "hydro";
    std::filesystem::create_directories(dir);
    auto now = floor<seconds>(system_clock::now());
    const auto start = floor<days>(now);
    for (const auto product : {Product::tide, Product::current}) {
        auto rows = parseCatalogue(retrieve(dir,product,nullptr,start,0,{}),product);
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
            if (!station.subordinate) {
                Series series{station,Kind::prediction,{}};
                // NOAA permits a year for regular tides and a month for regular currents.
                const auto step = product == Product::tide ? window : 27u;
                bool unavailable = false;
                for (unsigned offset=0; offset<window; offset+=step) {
                    std::this_thread::sleep_for(250ms);
                    std::vector<Sample> segment;
                    try {
                        segment = parsePredictions(retrieve(dir,product,&station,start+days(offset),
                                                            std::min(step,window-offset),{}),product);
                    } catch (const PredictionUnavailable& error) {
                        if (offset) throw;
                        sqlite::Statement mark(db.get(),"INSERT OR REPLACE INTO unavailable VALUES(?,?)");
                        mark.bind(1,key);
                        mark.bind(2,error.what());
                        mark.run();
                        unavailable = true;
                        break;
                    }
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
            supplement(db.get(),dir,key,events,Request{product,station.position,window},now,{},false);
            if (station.subordinate && !events.nextEvent(now))
                throw std::runtime_error("Missing subordinate predictions for "+station.id);
        }
    }
}

// Parse complete records only. Never treat a partial final row as a clean EOF.
void forEachTile(const Path& runs, const auto& visit) {
    std::ifstream input(runs);
    if (!input) throw std::runtime_error("Cannot open terrain runs");
    std::uint64_t count{};
    while (!(input >> std::ws).eof()) {
        int z, y, first, last;
        if (!(input >> z >> y >> first >> last) || !validTerrainTileId({z,first,y}) ||
            !validTerrainTileId({z,last,y}) || first > last)
            throw std::runtime_error("Invalid export tile span");
        for (int x=first; x<=last; ++x) {
            visit(TerrainTileId{z,x,y});
            ++count;
        }
    }
    if (!count || input.bad()) throw std::runtime_error("Cannot read terrain runs");
    std::cout << count << " terrain tiles processed\n";
}

void checkTerrain(const Path& registry, const Path& runs) {
    setPackRoot(registry);
    // Only the immutable installed reader is reachable here. No source grids,
    // chart preparation or writable generated-data store are opened.
    forEachTile(runs, [](TerrainTileId id) {
        auto tile = installedTerrain(id);
        if (!tile || tile->id != id || tile->contributions.empty())
            throw std::runtime_error("Missing installed terrain tile or provenance");
    });
}

void terrain(const Path& cache, const Path& runs) {
    WorldTerrainSource world(cache);
    (void)world.refresh();
    RegionalTerrainInventory regional(cache);
    (void)regional.refresh();
    RegionalTerrainNames names;
    TerrainStore output(cache / terrainStoreCacheDirectory / "pack.sqlite3", 1ULL << 40);
    // Keep the compositor busy while the single writer compresses each
    // preceding batch. Preserve input order independent of worker completion.
    WorkerPool workers(std::min(8u,defaultWorkerCount()),{},WorkerPool::CountPolicy::headless);
    using Tile = std::shared_ptr<const HeightTile>;
    std::deque<std::future<Tile>> pending;
    const auto compose = [&](TerrainTileId id) {
        auto tile = world.loadForExport(id);
        if (!tile) throw std::runtime_error("Missing world terrain");
        auto sources = regional.sources(id);
        if (!sources.rasters.empty()) {
            bool complete{};
            auto composed = composeRegionalTerrain(*tile,sources,{},&complete,&names);
            if (!complete) throw std::runtime_error("Incomplete regional source coverage");
            if (composed) tile = std::move(composed);
        }
        return tile;
    };
    const auto flush = [&] {
        std::array<Tile,16> batch;
        std::vector<TerrainCacheEntry> entries;
        entries.reserve(batch.size());
        for (auto& tile : batch) {
            if (pending.empty()) break;
            tile = pending.front().get();
            pending.pop_front();
            entries.push_back({"bbn-pack-v1", *tile, {.prepared=true}});
        }
        if (output.writeBatch(entries) != entries.size())
            throw std::runtime_error("Terrain pack write failed");
    };
    forEachTile(runs, [&](TerrainTileId id) {
        pending.push_back(workers.submit(Priority::coarseTerrain, [compose,id] { return compose(id); }));
        if (pending.size() >= 16+workers.size()*2) flush();
    });
    while (!pending.empty()) flush();
}
} // namespace

int main(int argc, char** argv) try {
    if (argc != 4) throw std::invalid_argument("bbn-support-export CACHE hydro DAYS | CACHE terrain RUNS | PACKS check-terrain RUNS");
    const std::string action = argv[2];
    if (action == "hydro") hydrography(argv[1],std::stoul(argv[3]));
    else if (action == "terrain") terrain(argv[1],argv[3]);
    else if (action == "check-terrain") checkTerrain(argv[1],argv[3]);
    else throw std::invalid_argument("Unknown export type");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
