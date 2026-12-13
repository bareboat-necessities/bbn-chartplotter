/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/coordinates.hpp"
#include "relief/raster_sidecars.hpp"
#include "relief/relief_loader.hpp"
#include "terrain/regional_terrain.hpp"
#include "util/gdal_registration.hpp"

#include <gdal_priv.h>
#include <ogr_spatialref.h>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace {

using namespace chart;
namespace fs = std::filesystem;
using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class FixtureDirectory {
public:
    FixtureDirectory() {
        auto pattern = (fs::temp_directory_path() / "bbn-regional-heightfield-XXXXXX").string();
        expect(::mkdtemp(pattern.data()), "Cannot create regional terrain fixture directory");
        path = std::move(pattern);
    }

    ~FixtureDirectory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }

    fs::path path;
};

std::string rasterIdentity(const fs::path& path) {
    if (path.extension() != ".nc") return relief_detail::rawTiffIdentity(path);
    struct stat status{};
    expect(::lstat(path.c_str(), &status) == 0, "Cannot get NetCDF fixture identity");
    return relief_detail::fileIdentity(status) + relief_detail::rasterSidecarIdentity(path, true);
}

RegionalReliefInputs rasterFixture(TerrainTileId id, const fs::path& path, float height,
                                   bool incomplete = false) {
    registerGdalDrivers();
    auto* manager = GetGDALDriverManager();
    auto* memory = manager->GetDriverByName("MEM");
    expect(memory, "Missing GDAL fixture memory driver");
    const Dataset source(memory->Create("", 64, 64, 1, GDT_Float32, nullptr), GDALClose);
    expect(bool(source), "Could not create fixture elevation raster");
    const auto bounds = terrainTileBounds(id);
    constexpr auto padding = 4;
    const auto west = toGeographic({bounds.west, 0}).longitude;
    const auto east = toGeographic({bounds.east, 0}).longitude;
    const auto north = toGeographic({0, bounds.north}).latitude;
    const auto south = toGeographic({0, bounds.south}).latitude;
    const auto width = (east - west) / (incomplete ? 124 : 64 - 2 * padding);
    const auto row = (north - south) / (64 - 2 * padding);
    std::array transform{west - padding * width, width, 0.0, north + padding * row, 0.0, -row};
    OGRSpatialReference reference;
    expect(reference.importFromEPSG(4326) == OGRERR_NONE && source->SetSpatialRef(&reference) == CE_None &&
           source->SetGeoTransform(transform.data()) == CE_None, "Could not georeference ETOPO fixture");
    expect(source->GetRasterBand(1)->Fill(height) == CE_None &&
           source->GetRasterBand(1)->SetUnitType("m") == CE_None, "Could not populate ETOPO fixture");
    auto* output = manager->GetDriverByName(path.extension() == ".nc" ? "netCDF" : "GTiff");
    expect(output, "Missing regional fixture encoding driver");
    Dataset copy(output->CreateCopy(path.c_str(), source.get(), false, nullptr, nullptr, nullptr), GDALClose);
    expect(bool(copy), "Could not save regional fixture elevation raster");
    copy.reset();
    return {{id.zoom, id.x, id.y},
            {{ReliefProvider::etopo, {.path = path, .datum = VerticalDatum::egm2008(), .source = "ETOPO 2022",
              .identity = rasterIdentity(path), .coverage = ReliefRasterCoverage::nonPositive}}},
            VerticalDatum::egm2008(), {}, false};
}

void regionalTileIsContinuous(const FixtureDirectory& fixture, const char* filename) {
    HeightTile world;
    world.id = {9, 155, 196};
    world.elevations.fill(-1000);
    world.classification.fill(TerrainSurface::water);
    world.provenance = {"GEBCO", "2026", "Approximate mean sea level", 29'000.0F};
    const auto path = fixture.path / filename;
    auto inputs = rasterFixture(world.id, path, -3000);
    expect(eligibleRegionalEtopoRaster(inputs.rasters.front().raster),
           "Verified sole ETOPO raster did not pass admission");
    auto additional = inputs;
    additional.rasters.push_back({ReliefProvider::bluetopo, inputs.rasters.front().raster});
    expect(!regionalTerrainRaster(additional) && !composeRegionalTerrain(world, additional),
           "ETOPO displaced a multi-provider regional surface");
    auto misidentified = inputs;
    misidentified.rasters.front().raster.source = "Other regional provider";
    expect(!eligibleRegionalEtopoRaster(misidentified.rasters.front().raster) && !regionalTerrainRaster(misidentified),
           "A raster without verified ETOPO provenance passed admission");
    auto key = regionalTerrainGeneration(world, inputs);
    expect(key.has_value(), "Verified source could not generate a normalized regional key");
    const auto composed = composeRegionalTerrain(world, inputs);
    expect(bool(composed) && composed->provenance.datumStatus == TerrainDatumStatus::approximate,
           "Regional composition did not publish a visual-only tile");
    expect(composed->elevations[HeightTile::sampleIndex(16, 16)] == -3000 &&
           composed->elevations[HeightTile::sampleIndex(1, 16)] == -1313,
           "Regional height or transition is incorrect");
    constexpr auto last = HeightTile::intervals;
    for (int y = -1; y <= last + 1; ++y) {
        for (int x = -1; x <= last + 1; ++x) {
            if (x > 0 && x < last && y > 0 && y < last) continue;
            const auto i = HeightTile::sampleIndex(x, y);
            expect(composed->elevations[i] == world.elevations[i] &&
                   composed->classification[i] == world.classification[i], "An anchor changed its common edge or halo");
        }
    }
    auto newWorld = world;
    --newWorld.elevations[0];
    expect(regionalTerrainGeneration(newWorld, inputs) != key, "Changed world generation reused an old regional tile");
    inputs.charted = true;
    expect(!regionalTerrainRaster(inputs) && !composeRegionalTerrain(world, inputs),
           "Unconstrained raster was accepted over an applicable ENC");
    inputs.charted = false;
    const auto replacement = rasterFixture(world.id, path, -2800);
    expect(!regionalTerrainGeneration(world, inputs) && !composeRegionalTerrain(world, inputs) &&
           regionalTerrainGeneration(world, replacement) != key, "Replaced input was used under its old identity");

    const auto incomplete = rasterFixture(world.id, fixture.path / "incomplete.tif", -3000, true);
    expect(!composeRegionalTerrain(world, incomplete), "A regional footprint with missing samples replaced its fallback");
    auto child = world;
    child.id = {world.id.zoom + 1, world.id.x * 2, world.id.y * 2};
    expect(!composeRegionalTerrain(child, replacement), "Anchor crop was repurposed as a child with different edges");
    std::stop_source stop;
    stop.request_stop();
    expect(!composeRegionalTerrain(world, replacement, stop.get_token()), "Cancelled regional work published a tile");
}

} // namespace

int main() {
    try {
        const FixtureDirectory fixture;
        regionalTileIsContinuous(fixture, "etopo.tif");
        regionalTileIsContinuous(fixture, "etopo.nc");
        std::cout << "Regional heightfield generations, fallback, and exact anchor edges passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
