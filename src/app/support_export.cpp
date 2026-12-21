// Copyright (c) 2026 Mikhail Grushinskiy
// Headless pack generation. The codecs and compositors are shared with the viewer.
#include "downloader/http_fetch.hpp"
#include "hydro/hydro.hpp"
#include "hydro/supplement.hpp"
#include "relief/relief_loader.hpp"
#include "sqlite/sqlite.hpp"
#include "terrain/regional_terrain.hpp"
#include "terrain/terrain_source.hpp"
#include "terrain/terrain_store.hpp"

#include <chrono>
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

void terrain(const Path& cache, const Path& runs) {
    WorldTerrainSource world(cache);
    (void)world.refresh();
    RegionalTerrainInventory regional(cache);
    (void)regional.refresh();
    RegionalTerrainNames names;
    TerrainStore output(cache / terrainStoreCacheDirectory / "pack.sqlite3", 1ULL << 40);
    std::vector<std::shared_ptr<const HeightTile>> batch;
    const auto flush = [&] {
        std::vector<TerrainCacheEntry> entries;
        for (const auto& tile : batch) entries.push_back({"bbn-pack-v1", *tile, {.prepared=true}});
        if (!entries.empty() && output.writeBatch(entries) != entries.size())
            throw std::runtime_error("Terrain pack write failed");
        batch.clear();
    };
    std::ifstream input(runs);
    int z, y, first, last;
    while (input >> z >> y >> first >> last) {
        if (!validTerrainTileId({z,first,y}) || !validTerrainTileId({z,last,y}) || first > last)
            throw std::runtime_error("Invalid export tile span");
        for (int x=first; x<=last; ++x) {
            const TerrainTileId id{z,x,y};
            auto tile = world.load(id,{},true);
            if (!tile) throw std::runtime_error("Missing world terrain");
            auto sources = regional.sources(id);
            if (!sources.rasters.empty()) {
                bool complete{};
                auto composed = composeRegionalTerrain(*tile,sources,{},&complete,&names);
                if (!complete) throw std::runtime_error("Incomplete regional source coverage");
                if (composed) tile = std::move(composed);
            }
            batch.push_back(std::move(tile));
            if (batch.size() == 16) flush();
        }
    }
    if (!input.eof()) throw std::runtime_error("Cannot read terrain runs");
    flush();
    world.flushPrepared();
}
} // namespace

int main(int argc, char** argv) try {
    if (argc != 4) throw std::invalid_argument("bbn-support-export CACHE hydro DAYS | CACHE terrain RUNS");
    const std::string action = argv[2];
    if (action == "hydro") hydrography(argv[1],std::stoul(argv[3]));
    else if (action == "terrain") terrain(argv[1],argv[3]);
    else throw std::invalid_argument("Unknown export type");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
