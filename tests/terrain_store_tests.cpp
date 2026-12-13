/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/terrain_store.hpp"

#include <sqlite3.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>

namespace {

using namespace chart;
namespace fs = std::filesystem;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class FixtureDirectory {
public:
    FixtureDirectory() {
        auto path = (fs::temp_directory_path() / "bbn-terrain-store-XXXXXX").string();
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
    second.elevations[10] = -123;
    second.regionalElevations.assign(first.elevations.begin(), first.elevations.end());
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
        malformed.regionalElevations.pop_back();
        bool rejected{};
        try {
            (void)store.write("malformed", malformed);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        expect(rejected && !store.read(second.id, "malformed"), "The store accepted a partial regional sample grid");
        malformed = first;
        malformed.landRefinement = TerrainLandRefinement::copernicus30;
        rejected = false;
        try {
            (void)store.write("malformed", malformed);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        expect(rejected && !store.read(first.id, "malformed"), "The store accepted a land refinement without a regional grid");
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
    constexpr auto cap = 64U << 10;
    {
        TerrainStore writer(file, cap);
        TerrainStore reader(file, cap);
        for (int i = 0; i < 80; ++i) {
            const auto value = tile({8, i, 1});
            expect(writer.write("generation", value), "Capped cache could not admit newly prepared tile");
            expect(reader.read(value.id, "generation") == value, "Published tile not visible from another connection");
        }
        expect(!reader.read({8, 0, 1}, "generation"), "Capped cache did not reclaim oldest entries");
    }
    expect(fs::file_size(file) <= cap, "Normalized store exceeded configured cap");
}

void inspectStore(const FixtureDirectory& fixture) {
    const auto cache = fixture.file("inspection?#");
    const auto database = cache / terrainStoreCacheDirectory / normalizedTerrainDatabaseName;
    const auto wal = fs::path(database.string() + "-wal");
    const auto shared = fs::path(database.string() + "-shm");
    const auto empty = normalizedTerrainStatus(cache, true);
    expect(empty.rows == 0 && empty.invalid == 0 && empty.bytes == 0 && !fs::exists(cache),
           "Inspecting a missing store created files or reported data");

    {
        TerrainStore writer(database);
        for (const auto* generation : {"clean", "payload", "provenance", "coordinate", "generation"}) {
            expect(writer.write(generation, tile({4, 1, 1})), "Could not publish verification fixture");
        }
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
        expect(store.write("generation", coarse), "Could not cache fallback terrain");
        for (int x = 0; x < 80; ++x) {
            expect(store.write("generation", tile({8, x, 1})), "Could not create fine terrain fixture");
        }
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

} // namespace

int main() {
    try {
        sharedCoordinates();
        const FixtureDirectory fixture;
        reopenAndRepair(fixture);
        boundedStore(fixture);
        inspectStore(fixture);
        pruneStore(fixture);
        std::cout << "Normalized terrain store, sample lattice and cache limits passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
