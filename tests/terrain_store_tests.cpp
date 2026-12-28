/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/pack_grid.hpp"
#include "terrain/terrain_store.hpp"
#include "charts/pack_roots.hpp"
#include "terrain/pack_index.hpp"
#include <fstream>

#include <sqlite3.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <barrier>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace chart;
namespace fs = std::filesystem;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void compactAttribution() {
    HeightTile tile;
    static_assert(sizeof(tile.classification) == 307);
    tile.contributions.emplace_back();
    for (std::size_t i = 0; i < tile.elevations.size(); ++i) {
        tile.classification[i] = static_cast<TerrainSurface>((i ^ (i >> 2)) & 3);
        if (i % 5) tile.elevations[i] = 125;
    }
    for (std::size_t i = tile.elevations.size(); i-- > 0;) {
        expect(tile.classification[i] == static_cast<TerrainSurface>((i ^ (i >> 2)) & 3),
               "Packed surface overwrote a neighbour");
        expect(tile.sampleSource(i) == (i % 5 ? 0 : HeightTile::unknownSource),
               "Implicit attribution changed a missing sample");
    }
    constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
    expect(TerrainGeneration::decode("18446744073709551615") == TerrainGeneration(maximum) &&
           TerrainGeneration::decode("00017").text() == "00017" &&
           TerrainGeneration::decode("18446744073709551616").text() == "18446744073709551616",
           "Generation text was truncated or treated as a different numeric identity");
}

class FixtureDirectory {
public:
    FixtureDirectory() {
        auto path = (fs::temp_directory_path() / "chart_api-terrain-store-XXXXXX").string();
        expect(::mkdtemp(path.data()), "Cannot create terrain store fixture directory");
        path_ = std::move(path);
    }

    ~FixtureDirectory() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }

    [[nodiscard]] fs::path file(const char* name) const { return path_ / name; }

private:
    fs::path path_;
};

HeightTile tile(TerrainTileId id) {
    HeightTile result;
    result.id = id;
    result.maximumError = 13.75F;
    result.provenance = {"fixture", "2026", "NAVD88", 10.0F, 1.25F, TerrainDatumStatus::transformed};
    std::mt19937 random(7342);
    for (auto& elevation : result.elevations) {
        elevation = static_cast<std::int16_t>(static_cast<int>(random() % 22'000) - 11'000);
    }
    result.elevations[HeightTile::sampleIndex(-1, 0)] = HeightTile::noData;
    result.classification[HeightTile::sampleIndex(0, 0)] = TerrainSurface::water;
    result.classification[HeightTile::sampleIndex(1, 0)] = TerrainSurface::drying;
    result.classification[HeightTile::sampleIndex(2, 0)] = TerrainSurface::land;
    return result;
}

void mutate(const fs::path& file, const char* command) {
    sqlite3* connection{};
    const auto opened = sqlite3_open(file.c_str(), &connection);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(connection, sqlite3_close);
    expect(opened == SQLITE_OK, "Could not open SQLite fixture");
    expect(sqlite3_exec(db.get(), command, nullptr, nullptr, nullptr) == SQLITE_OK, "Could not mutate SQLite fixture");
}

int count(const fs::path& file, const char* command) {
    sqlite3* connection{};
    const auto opened = sqlite3_open_v2(file.c_str(), &connection, SQLITE_OPEN_READONLY, nullptr);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(connection, sqlite3_close);
    expect(opened == SQLITE_OK, "Could not inspect SQLite fixture");
    sqlite3_stmt* raw{};
    const auto prepared = sqlite3_prepare_v2(db.get(), command, -1, &raw, nullptr);
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> query(raw, sqlite3_finalize);
    expect(prepared == SQLITE_OK && sqlite3_step(query.get()) == SQLITE_ROW, "Could not count SQLite fixture rows");
    return sqlite3_column_int(query.get(), 0);
}

void compactGrid() {
    auto input = tile({0,0,0});
    input.elevations[0] = 32767;
    input.elevations[1] = HeightTile::noData;
    input.elevations[2] = -32767;
    input.elevations[3] = 32767;
    input.classification[pack_grid::count-1] = TerrainSurface::drying;
    std::array<std::uint8_t,pack_grid::size> bytes{};
    pack_grid::encode(input,bytes);
    HeightTile result;
    expect(pack_grid::decode(bytes,result) && result.elevations==input.elevations &&
           result.classification==input.classification,"Terrain grid changed a sample or class");
    expect(!pack_grid::decode(std::span(bytes).subspan(1),result),"Truncated grid accepted");
    bytes.back() |= 0x80;
    expect(!pack_grid::decode(bytes,result),"Nonzero grid padding accepted");
    bytes.front() = 0;
    bytes.back() = 0;
    expect(!pack_grid::decode(bytes,result),"Unknown terrain encoding accepted");
}

void packRelocation(const FixtureDirectory& fixture) {
    const auto root = fixture.file("packs");
    const auto directory = root / "osea-japan-3d" / "20261221" / terrainStoreCacheDirectory;
    fs::create_directories(directory);
    auto input = tile({5,2,3});
    {
        TerrainStore store(directory / "pack.sqlite3");
        for (int z=0; z<5; ++z)
            expect(store.write("bbn-pack-v5",tile({z,2>>(5-z),3>>(5-z)})), "Missing parent terrain");
        expect(store.write("bbn-pack-v5",input), "Terrain fixture could not be persisted");
    }
    mutate(directory / "pack.sqlite3","PRAGMA journal_mode=DELETE");
    std::ofstream(directory / "runs.txt") << "0 0 0 0\n1 0 0 0\n2 0 0 0\n3 0 0 0\n4 1 1 1\n5 3 2 2\n";
    mutate(root / "registry.sqlite","CREATE TABLE active(id TEXT,revision TEXT,manifest TEXT);"
           "CREATE TABLE footprints(n INTEGER PRIMARY KEY,id TEXT);"
           "CREATE VIRTUAL TABLE extent USING rtree(n,w,e,s,north);"
           "INSERT INTO active VALUES('osea-japan-3d','20261221','{\"version\":5}')");
    const auto relocated = fixture.file("moved # 東京");
    fs::rename(root, relocated);
    setPackRoot(relocated);
    auto result = installedTerrain(input.id);
    expect(result && result->elevations == input.elevations && result->provenance == input.provenance,
           "Relocation damaged the prepared heightfield");
    expect(!installedTerrain({5,3,3}), "Out-of-bounds terrain lookup crossed the run boundary");
    fs::path paired;
    expect(!installedDisplayTerrain(input.id,paired) && !installedRegionalTerrain(input.id),
           "Unpaired regional pack reached the viewer");
    const auto world = relocated/"world-3d"/"full"/terrainStoreCacheDirectory;
    fs::create_directories(world);
    {
        TerrainStore store(world/"pack.sqlite3");
        std::ofstream spans(world/"runs.txt");
        for (int z=0; z<=9; ++z) {
            auto sample = tile({z,32>>(9-z),48>>(9-z)});
            expect(store.write("bbn-pack-v5",sample),"Missing world sample");
            spans << z << ' ' << sample.id.y << ' ' << sample.id.x << ' ' << sample.id.x << '\n';
        }
    }
    mutate(world/"pack.sqlite3","PRAGMA journal_mode=DELETE");
    mutate(relocated/"registry.sqlite",R"(INSERT INTO active VALUES('world-3d','full','{"version":5}'))");
    setPackRoot(relocated);
    auto full = installedWorldTerrain({15,32<<6,48<<6});
    expect(full && full->id==TerrainTileId{9,32,48},"Wrong world ancestor for missing regional chart");
    expect(installedDisplayTerrain(input.id,paired) && paired.empty(),"World tile requested chart references");
    const auto chart = relocated/"osea-japan"/"new";
    fs::create_directories(chart);
    std::ofstream(chart/"features.sqlite").put('x');
    std::ofstream(chart/"depths.sqlite").put('x');
    mutate(relocated/"registry.sqlite",R"(INSERT INTO active VALUES('osea-japan','new','{"version":5}'))");
    setPackRoot(relocated);
    expect(installedDisplayTerrain(input.id,paired) && paired==fs::canonical(chart),
           "Regional terrain did not select the active chart revision");
    const auto runs=relocated / "osea-japan-3d" / "20261221" / terrainStoreCacheDirectory / "runs.txt";
    // A second worker should use the published snapshot without reopening
    // the index. Changing the registry must invalidate it.
    fs::remove(runs);
    expect(std::async(std::launch::async,[&]{return installedTerrain(input.id)!=nullptr;}).get(),
           "Second terrain worker reread the run index");
    for (auto bad : {"", "0 0 0", "0 0 0 0\ntruncated", "2 0 1 2\n2 0 2 3", "2 1 0 0\n1 0 0 0",
                     "0 0 0 0\n2 1 1 1", "0 0 0 0\n1 0 0 0\n2 0 0 2",
                     "0 0 0 0\n1 0 0 0\n2 2 0 0", "0 0 0 0\n1 0 0 1\n1 0 1 1",
                     "2 0 0 4", "25 0 0 0"}) {
        std::ofstream(runs) << bad;
        setPackRoot(relocated);
        bool rejected=false;
        try { (void)installedTerrain(input.id); }
        catch (const std::runtime_error&) { rejected=true; }
        expect(rejected,"Malformed terrain run index was accepted");
    }
    std::ofstream(runs) << "0 0 0 0\n1 0 0 1\n2 0 0 1\n3 0 0 2\n4 1 1 4\n5 3 2 2\n5 3 6 8\n";
    TerrainPackIndex index(runs);
    std::ofstream(runs) << "0 0 0 0\n1 0 0 1\n2 0 0 0\n2 0 3 3\n3 0 6 7\n3 1 0 1\n";
    expect(TerrainPackIndex(runs).size()==9,"Split parent ranges failed on the second child row");
    expect(index.size()==16 && index.maximumZoom()==5 && index.contains(5,2,3) && index.contains(5,8,3) &&
           !index.contains(5,3,3) && !index.contains(5,6,4), "Terrain range lookup failed");
    setPackRoot({});
    expect(!installedTerrain(input.id), "Removed pack remained visible");
}

void sharedCoordinates() {
    constexpr int last = HeightTile::intervals;
    constexpr TerrainTileId first{5, 1, 2};
    constexpr TerrainTileId east{5, 2, 2};
    constexpr TerrainTileId south{5, 1, 3};
    constexpr TerrainTileId child{6, 3, 5};
    for (int i = -1; i <= last + 1; ++i) {
        expect(terrainTileSample(first, last, i) == terrainTileSample(east, 0, i), "East edge mismatch");
        expect(terrainTileSample(first, last + 1, i) == terrainTileSample(east, 1, i), "East halo mismatch");
        expect(terrainTileSample(first, i, last) == terrainTileSample(south, i, 0), "South edge mismatch");
    }
    for (int row = 0; row <= last; row += 2) {
        for (int column = 0; column <= last; column += 2) {
            expect(terrainTileSample(child, column, row) ==
                   terrainTileSample(first, (last + column) / 2, (last + row) / 2),
                   "Parent and child lattices diverged");
        }
    }
    expect(validTerrainTileId({maximumTerrainZoom, (1 << maximumTerrainZoom) - 1, 0}),
           "Highest supported level rejected");
    expect(!validTerrainTileId({maximumTerrainZoom + 1, 0, 0}) &&
           !validTerrainTileId({2, 4, 0}) && !validTerrainTileId({2, 0, -1}), "Invalid grid key accepted");
}

void reopenAndRepair(const FixtureDirectory& fixture) {
    const auto file = fixture.file("store.sqlite");
    auto first = tile({14, 10879, 1698});
    auto second = first;
    second.provenance.datum = "EGM2008";
    second.provenance.datumStatus = TerrainDatumStatus::approximate;
    second.provenance.uncertaintyMetres = -1.0F;
    second.provenance.effectiveResolutionMetres = 37.25F;
    second.elevations[10] = -123;
    second.contributions = {
        {"fixture", "fixture-generation", "NAVD88", 10.0F, 1.25F, TerrainDatumStatus::native, 1},
        {"world", "world-generation", "EGM2008", 50.0F, -1.0F, TerrainDatumStatus::approximate, 1}
    };
    second.sampleSources.assign(second.elevations.size(), HeightTile::unknownSource);
    second.sampleSources[10] = 0;
    second.sampleSources[11] = 1;
    auto glo30 = second;
    glo30.landRefinement = TerrainLandRefinement::copernicus30;
    auto glo90 = second;
    glo90.landRefinement = TerrainLandRefinement::copernicus90;
    {
        TerrainStore store(file);
        expect(!store.read(first.id, "model:v1"), "Empty cache returned a tile");
        expect(store.write("model:v1", first), "Could not publish first normalized tile");
        expect(store.write("model:v2", second), "Could not publish replacement generation");
        expect(store.write("model:glo30", glo30) && store.write("model:glo90", glo90),
               "Could not publish refined regional generations");
        auto malformed = second;
        malformed.sampleSources.pop_back();
        bool rejected{};
        try {
            (void)store.write("malformed", malformed);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        expect(rejected && !store.read(second.id, "malformed"), "The store accepted a partial source map");
        malformed = second;
        malformed.sampleSources[10] = 15;
        rejected = false;
        try {
            (void)store.write("malformed", malformed);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        expect(rejected && !store.read(first.id, "malformed"), "The store accepted an invalid source reference");
    }
    {
        TerrainStore store(file);
        expect(store.read(first.id, "model:v1") == first, "First normalized generation changed on reopen");
        expect(store.read(second.id, "model:v2") == second, "Second normalized generation changed on reopen");
        expect(store.read(glo30.id, "model:glo30") == glo30 && store.read(glo90.id, "model:glo90") == glo90,
               "Refined regional generations changed on reopen");
        expect(!store.read(first.id, "new-source"), "Old tile used for a different source generation");
    }
    // Flip the final byte of the checksummed Zstandard frame.
    mutate(file, "UPDATE terrain_tiles SET samples = CAST(substr(samples, 1, length(samples)-1) || "
                 "CASE WHEN substr(samples,-1,1) = X'01' THEN X'02' ELSE X'01' END AS BLOB)"
                 " WHERE generation='model:v2'");
    {
        TerrainStore store(file);
        expect(!store.read(second.id, "model:v2"), "Damage to normalized payload went undetected");
        expect(count(file, "SELECT count(*) FROM terrain_activity") == 3 &&
               count(file, "SELECT count(*) FROM terrain_tiles WHERE generation='model:v2'") == 0,
               "A corrupt cache miss retained its record or activity");
        expect(store.read(first.id, "model:v1") == first, "A corrupt record hid the healthy generation");
        expect(store.write("model:v2", second), "Could not repair a corrupt normalized tile");
        expect(store.read(second.id, "model:v2") == second, "Repaired record could not be reopened");
    }
    mutate(file, "PRAGMA user_version = 1");
    bool rejected{};
    try {
        const TerrainStore store(file);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    expect(rejected, "Unexpected normalized terrain schema was accepted");
}

void boundedStore(const FixtureDirectory& fixture) {
    const auto file = fixture.file("bounded.sqlite");
    constexpr auto cap = 72U << 10;
    const auto root = tile({0, 0, 0});
    const auto hot = tile({8, 1, 0});
    const auto cheap = tile({8, 2, 0});
    {
        TerrainStore writer(file, cap);
        expect(writer.write("generation", root, {.protectFallback = true}) && writer.write("generation", hot) &&
               writer.write("generation", cheap), "Could not publish retention fixtures");
        {
            TerrainStore repeated(file, cap);
            for (int i = 0; i < 20; ++i) {
                expect(repeated.read(hot.id, "generation") == hot, "Hot tile vanished");
            }
        }
        TerrainStore reader(file, cap);
        for (int i = 0; i < 80; ++i) {
            const auto value = tile({8, i, 1});
            expect(writer.write("generation", value), "Capped cache could not admit newly prepared tile");
            expect(reader.read(value.id, "generation") == value, "Published tile not visible from another connection");
        }
        expect(!reader.read(cheap.id, "generation"), "Capped cache retained a cold entry under pressure");
        expect(reader.read(root.id, "generation") == root, "Capped cache evicted its packaged fallback");
        expect(reader.read(hot.id, "generation") == hot, "Capped cache evicted its frequently accessed tile");
    }
    expect(fs::file_size(file) <= cap, "Normalized store exceeded configured cap");
}

void parallelBatches(const FixtureDirectory& fixture) {
    const auto file = fixture.file("parallel.sqlite");
    constexpr int workerCount = 4;
    constexpr int workerTiles = 24;
    std::barrier coldOpen(workerCount);
    std::vector<std::future<void>> jobs;
    for (int worker = 0; worker < workerCount; ++worker) {
        jobs.push_back(std::async(std::launch::async, [&, worker] {
            coldOpen.arrive_and_wait();
            TerrainStore store(file);
            std::vector<HeightTile> values;
            values.reserve(workerTiles);
            for (int i = 0; i < workerTiles; ++i) values.push_back(tile({6, i, worker}));
            std::vector<TerrainCacheEntry> entries;
            for (const auto& value : values) entries.push_back({"prepared", value, {.prepared = true}});
            std::vector<std::uint8_t> admitted(entries.size());
            expect(store.writeBatch(entries, admitted) == workerTiles &&
                   std::ranges::all_of(admitted, [](auto value) { return value == 1; }),
                   "Concurrent batched publication dropped tiles or misreported their status");
            for (const auto& value : values) {
                expect(store.read(value.id, "prepared") == value, "Concurrent batched publication corrupted a tile");
            }
        }));
    }
    for (auto& job : jobs) job.get();
    expect(count(file, "SELECT count(*) FROM terrain_activity WHERE prepared = 1") == workerCount * workerTiles,
           "Concurrent publication lost retention metadata");
}

void producerEncodedSamples(const FixtureDirectory& fixture) {
    const auto file = fixture.file("encoded.sqlite");
    const auto value = tile({6, 11, 12});
    const TerrainSamples samples(value);
    TerrainStore store(file);
    const std::array entries{TerrainCacheEntry{"stored", value, {}}, TerrainCacheEntry{"produced", value, {}, &samples}};
    expect(store.writeBatch(entries) == entries.size() && store.read(value.id, "produced") == value,
           "Samples encoded by a producer did not round trip");
    expect(count(file, "SELECT count(*) FROM terrain_tiles") == 2 &&
           count(file, "SELECT count(DISTINCT samples) FROM terrain_tiles") == 1,
           "A producer encoded samples differently from the store");
}

void recoverInterruptedPublication(const FixtureDirectory& fixture) {
    const auto file = fixture.file("interrupted.sqlite");
    const auto root = tile({});
    const auto detail = tile({8, 2, 3});
    {
        TerrainStore store(file);
        expect(store.write("prepared", root, {.protectFallback = true}), "Could not prepare the recovery fallback");
    }

    const auto writer = ::fork();
    expect(writer >= 0, "Could not start the recovery writer process");
    if (writer == 0) {
        try {
            TerrainStore store(file);
            expect(store.write("prepared", detail, {.prepared = true}), "Could not commit the recovery detail tile");
            sqlite3* interrupted{};
            expect(sqlite3_open_v2(file.c_str(), &interrupted, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK &&
                   sqlite3_exec(interrupted, "BEGIN IMMEDIATE; UPDATE terrain_tiles SET samples = X'00'",
                                nullptr, nullptr, nullptr) == SQLITE_OK &&
                   sqlite3_db_cacheflush(interrupted) == SQLITE_OK,
                   "Could not leave an unfinished write in the terrain cache");
            // Simulate abrupt process exit without SQLite rollback or checkpoint.
            ::_exit(0);
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            ::_exit(1);
        }
    }

    int status{};
    pid_t waited;
    do {
        waited = ::waitpid(writer, &status, 0);
    } while (waited == -1 && errno == EINTR);
    expect(waited == writer && WIFEXITED(status) && WEXITSTATUS(status) == 0,
           "The interrupted recovery writer did not reach its uncommitted update");
    TerrainStore recovered(file);
    expect(recovered.read(root.id, "prepared") == root && recovered.read(detail.id, "prepared") == detail,
           "Reopening the cache exposed uncommitted data or dropped a committed tile");
    const auto next = tile({8, 3, 3});
    expect(recovered.write("prepared", next) && recovered.read(next.id, "prepared") == next,
           "Terrain preparation could not resume after interrupted publication");
}

void boundedWal(const FixtureDirectory& fixture) {
    const auto file = fixture.file("wal.sqlite");
    const auto value = tile({8, 2, 3});
    TerrainStore writer(file);
    expect(writer.write("generation", value), "Could not anchor WAL test");
    {
        sqlite3* connection{};
        const auto opened = sqlite3_open_v2(file.c_str(), &connection, SQLITE_OPEN_READONLY, nullptr);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(connection, sqlite3_close);
        expect(opened == SQLITE_OK && sqlite3_exec(db.get(), "BEGIN; SELECT * FROM terrain_tiles", nullptr, nullptr,
                   nullptr) == SQLITE_OK, "Could not pin the first WAL snapshot");
        auto changed = value;
        auto accepted = true;
        for (int i = 0; i < 800 && accepted; ++i) {
            changed.elevations[0] = static_cast<std::int16_t>(i);
            accepted = writer.write("generation", changed);
        }
        expect(!accepted, "Pinned reader let the cache append unbounded WAL frames");
        expect(fs::file_size(file.string() + "-wal") <= (2U << 20) + (64U << 10),
               "Cache exceeded its pinned WAL allowance");
    }
    expect(writer.write("generation", value), "Cache did not recover after its pinned reader closed");
}

void inspectDuringSchemaWrite(const FixtureDirectory& fixture) {
    const auto cache = fixture.file("cold-inspect");
    const auto file = cache / terrainStoreCacheDirectory / normalizedTerrainDatabaseName;
    fs::create_directories(file.parent_path());
    mutate(file, "PRAGMA auto_vacuum = INCREMENTAL");
    sqlite3* raw{};
    expect(sqlite3_open(file.c_str(), &raw)==SQLITE_OK,"Open initializing store");
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> writer(raw,sqlite3_close);
    expect(sqlite3_exec(raw,"BEGIN EXCLUSIVE; CREATE TABLE partial(a INTEGER)",nullptr,nullptr,nullptr)==SQLITE_OK,
           "Start uncommitted schema write");
    expect(fs::exists(file.string()+"-journal"),"Fixture has no rollback journal");
    std::promise<void> started;
    auto status=std::async(std::launch::async,[&] {
        started.set_value();
        return normalizedTerrainStatus(cache,false);
    });
    started.get_future().wait();
    const auto state=status.wait_for(std::chrono::milliseconds(25));
    expect(sqlite3_exec(raw,"ROLLBACK",nullptr,nullptr,nullptr)==SQLITE_OK,"Rollback schema write");
    expect(state==std::future_status::timeout && status.get().rows==0,
           "Inspection bypassed the SQLite lock during schema publication");
}

void inspectStore(const FixtureDirectory& fixture) {
    const auto cache = fixture.file("inspection?#");
    const auto database = cache / terrainStoreCacheDirectory / normalizedTerrainDatabaseName;
    const auto wal = fs::path(database.string() + "-wal");
    const auto shared = fs::path(database.string() + "-shm");
    const auto empty = normalizedTerrainStatus(cache, true);
    expect(empty.rows == 0 && empty.invalid == 0 && empty.bytes == 0 && !fs::exists(cache),
           "Inspecting a missing store created files or reported data");

    // A concurrent initializer can expose a blank SQLite file to the
    // inspector before creating the tables and setting the schema version.
    fs::create_directories(database.parent_path());
    mutate(database, "PRAGMA auto_vacuum = INCREMENTAL");
    const auto initializing = normalizedTerrainStatus(cache, true);
    expect(initializing.rows == 0 && initializing.invalid == 0 &&
           initializing.bytes == fs::file_size(database) && !fs::exists(wal) && !fs::exists(shared),
           "Inspecting a not-yet-initialized terrain store failed or mutated it");

    {
        TerrainStore writer(database);
        expect(normalizedTerrainStatus(cache, false, TerrainInspection::concurrent).rows == 0,
               "Concurrent reader saw rows before the first terrain write");
        for (const auto* generation : {"clean", "payload", "provenance", "coordinate", "generation"}) {
            expect(writer.write(generation, tile({4, 1, 1})), "Could not publish verification fixture");
        }
        const auto snapshot = normalizedTerrainStatus(cache, true, TerrainInspection::concurrent);
        expect(snapshot.rows == 5 && snapshot.invalid == 0, "Concurrent reader missed committed terrain");
        const auto live = normalizedTerrainStatus(cache, true);
        expect(live.rows == 5 && live.invalid == 0 && live.bytes == fs::file_size(database) + fs::file_size(wal),
               "Inspector omitted normalized terrain committed in the live WAL");
    }
    expect(!fs::exists(wal) && !fs::exists(shared), "Verification fixture still has SQLite sidecars");
    const auto storedTime = fs::last_write_time(database);
    const auto idle = normalizedTerrainStatus(cache, true);
    expect(idle.rows == 5 && idle.invalid == 0 && idle.bytes == fs::file_size(database),
           "Inspector misreported the checkpointed normalized terrain store");
    expect(!fs::exists(wal) && !fs::exists(shared) && fs::last_write_time(database) == storedTime,
           "Inspecting an idle normalized terrain store mutated its files");

    mutate(database,
        "UPDATE terrain_tiles SET samples = CAST(substr(samples, 1, length(samples)-1) || "
        "CASE WHEN substr(samples,-1,1) = X'01' THEN X'02' ELSE X'01' END AS BLOB) WHERE generation='payload';"
        "UPDATE terrain_tiles SET datum_status=2, datum='' WHERE generation='provenance';"
        "UPDATE terrain_tiles SET x=4294967297 WHERE generation='coordinate';"
        "UPDATE terrain_tiles SET generation='' WHERE generation='generation';");
    const auto summary = normalizedTerrainStatus(cache, false);
    expect(summary.rows == 5 && summary.invalid == 0, "Status unexpectedly decoded records");
    const auto broken = normalizedTerrainStatus(cache, true);
    expect(broken.rows == 5 && broken.invalid == 4, "Verifier accepted broken records or skipped a healthy record");

    mutate(database, "PRAGMA user_version = 1");
    bool rejected{};
    try {
        (void)normalizedTerrainStatus(cache, true);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    expect(rejected, "Inspector accepted an unsupported normalized terrain schema");
}

void pruneStore(const FixtureDirectory& fixture) {
    const auto cache = fixture.file("pruning");
    const auto database = cache / terrainStoreCacheDirectory / normalizedTerrainDatabaseName;
    const auto coarse = tile({0, 0, 0});
    {
        TerrainStore store(database);
        expect(store.write("generation", coarse, {.protectFallback = true}), "Could not cache fallback terrain");
        for (int x = 0; x < 80; ++x) {
            expect(store.write("generation", tile({8, x, 1})), "Could not create fine terrain fixture");
        }
    }
    // A failing second deletion must roll back the first. The protected
    // root is id 1 and all fine tiles have equal retention scores.
    mutate(database, "CREATE TRIGGER stop_trim BEFORE DELETE ON terrain_tiles WHEN old.id=3 "
                     "BEGIN SELECT RAISE(ABORT,'interrupted'); END");
    bool failed{};
    try { (void)pruneNormalizedTerrain(cache, 0); } catch (const std::runtime_error&) { failed = true; }
    expect(failed && count(database, "SELECT count(*) FROM terrain_tiles") == 81, "Interrupted prune leaked a deletion");
    mutate(database, "DROP TRIGGER stop_trim");
    // Give the first victim a different payload and a deterministic rank.
    mutate(database, "UPDATE terrain_tiles SET samples=zeroblob(16000) WHERE id=2;"
                     "UPDATE terrain_activity SET last_access=0 WHERE id=2");
    const auto full = fs::file_size(database);
    const auto small = pruneNormalizedTerrain(cache, full - 1);
    expect(small.rows == 1 && count(database, "SELECT count(*) FROM terrain_tiles WHERE id=2") == 0,
           "Minimal overage evicted more than the first eligible tile");
    {
        sqlite3* raw{};
        expect(sqlite3_open(database.c_str(), &raw) == SQLITE_OK, "Open concurrent reader");
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> reader(raw, sqlite3_close);
        expect(sqlite3_exec(raw, "BEGIN; SELECT count(*) FROM terrain_tiles", nullptr, nullptr, nullptr) == SQLITE_OK,
               "Pin terrain snapshot");
        mutate(database, "UPDATE terrain_activity SET accesses=2 WHERE id=4");
        failed = false;
        try { (void)pruneNormalizedTerrain(cache, 0); } catch (const std::runtime_error&) { failed = true; }
        expect(failed && count(database, "SELECT count(*) FROM terrain_tiles") == 80,
               "A pinned WAL prevented the pre-prune checkpoint but rows were deleted");
    }
    constexpr auto quota = 64U << 10;
    const auto before = normalizedTerrainStatus(cache, false);
    const auto pruned = pruneNormalizedTerrain(cache, quota);
    const auto after = normalizedTerrainStatus(cache, true);
    expect(pruned.rows > 0 && before.rows - after.rows == pruned.rows &&
           before.bytes - after.bytes == pruned.bytes && after.bytes <= quota && after.invalid == 0,
           "Pruning failed to reclaim normalized terrain within the quota");
    TerrainStore store(database);
    expect(store.read(coarse.id, "generation") == coarse, "Pruning evicted coarse terrain before fine terrain");
}

void verifyErrorCertificates(const FixtureDirectory& fixture) {
    const auto file = fixture.file("error-certificates.db");
    constexpr TerrainTileId id{9, 276, 220};
    const TerrainCertificateEntry entry{
        .generation = "world-generation-1",
        .id = id,
        .error = {.surface = TerrainSurface::water, .maximumError = 3.5, .rmsError = 0.15,
                  .maximumParentSpan = 7, .minimumMagnitude = 2000, .maximumMagnitude = 2300,
                  .maximumSlope = 0.005, .maximumSlopeError = 0.002},
    };
    {
        TerrainStore store(file);
        expect(store.writeCertificates(std::array{entry}), "Could not persist terrain certificate");
    }
    {
        TerrainStore store(file);
        TerrainErrorCertificates snapshot;
        snapshot.generations[id.zoom] = "world-generation-2";
        store.readCertificates(snapshot);
        expect(snapshot.edges.empty(), "The certificate must match the current source generation");
        snapshot.generations[id.zoom] = entry.generation;
        store.readCertificates(snapshot);
        expect(snapshot.edges.size() == 1 && snapshot.edges.at(id).maximumError == 3.5 &&
               snapshot.edges.at(id).maximumSlopeError == 0.002,
               "The certificate must preserve exact bounds without a cached heightfield");
    }
    mutate(file, "UPDATE terrain_certificates_v1 SET x = x + 1");
    {
        TerrainStore store(file);
        TerrainErrorCertificates snapshot;
        snapshot.generations[id.zoom] = entry.generation;
        store.readCertificates(snapshot);
        expect(snapshot.edges.empty(), "A damaged key cannot retarget a valid certificate to a different tile");
    }
    mutate(file, "UPDATE terrain_certificates_v1 SET x = x - 1");
    mutate(file, "UPDATE terrain_certificates_v1 SET bounds = zeroblob(length(bounds))");
    TerrainStore store(file);
    TerrainErrorCertificates snapshot;
    snapshot.generations[id.zoom] = entry.generation;
    store.readCertificates(snapshot);
    expect(snapshot.edges.empty(), "Treat a corrupt certificate as unavailable");

    mutate(file, "DROP TABLE terrain_certificates_v1");
    snapshot.edges.emplace(id, entry.error);
    store.readCertificates(snapshot);
    expect(snapshot.edges.empty(), "A missing table must not leave stale edges in a reused snapshot");

    constexpr int limit = 8192;
    std::vector<TerrainCertificateEntry> records;
    records.reserve(limit + 1);
    for (int x = 0; x <= limit; ++x) records.push_back({entry.generation, {14, x, 0}, entry.error});
    snapshot.generations[14] = entry.generation;
    expect(store.writeCertificates(records) && count(file, "SELECT count(*) FROM terrain_certificates_v1") == limit,
           "Persistent certificate retention exceeded its limit");
    store.readCertificates(snapshot);
    expect(snapshot.edges.size() == limit && !snapshot.edges.contains(records.front().id) &&
           snapshot.edges.contains(records.back().id), "Snapshot did not retain the newest bounded set of edges");
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--pack-reference") {
            const auto directory = fs::path(argv[2]) / terrainStoreCacheDirectory;
            fs::create_directories(directory);
            TerrainStore store(directory / "pack.sqlite3");
            expect(store.write("bbn-pack-v5",tile({0,0,0})), "Missing fixture terrain");
            for (int y=0; y<2; ++y)
                for (int x=0; x<2; ++x)
                    expect(store.write("bbn-pack-v5",tile({1,x,y})), "Missing fixture child");
            std::ofstream(directory / "runs.txt") << "0 0 0 0\n1 0 0 1\n1 1 0 1\n";
            return 0;
        }
        compactAttribution();
        sharedCoordinates();
        const FixtureDirectory fixture;
        compactGrid();
        packRelocation(fixture);
        reopenAndRepair(fixture);
        boundedStore(fixture);
        parallelBatches(fixture);
        producerEncodedSamples(fixture);
        recoverInterruptedPublication(fixture);
        boundedWal(fixture);
        inspectDuringSchemaWrite(fixture);
        inspectStore(fixture);
        pruneStore(fixture);
        verifyErrorCertificates(fixture);
        std::cout << "Normalized terrain store, sample lattice and cache limits passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
