/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/coordinates.hpp"
#include "relief/raster_sidecars.hpp"
#include "relief/relief_cache.hpp"
#include "relief/relief_loader.hpp"
#include "terrain/regional_terrain.hpp"
#include "util/gdal_registration.hpp"

#include <gdal_priv.h>
#include <ogr_spatialref.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

using namespace chart;
namespace fs = std::filesystem;
using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;

struct SourceFixture {
    ReliefProvider provider{ReliefProvider::etopo};
    VerticalDatum datum{VerticalDatum::egm2008()};
    const char* rasterDatum{"EGM2008"};
    TerrainTileId id{9, 155, 196};
};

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

TerrainTileId fixtureTile(double longitude, double latitude) {
    constexpr int zoom = 10;
    constexpr auto span = worldWidth / (1 << zoom);
    const auto point = mercator(longitude, latitude);
    return {zoom, static_cast<int>((point.x + worldWidth * 0.5) / span),
            static_cast<int>((worldWidth * 0.5 - point.y) / span)};
}

RegionalReliefInputs rasterFixture(TerrainTileId id, const fs::path& path, float height,
                                   const SourceFixture& fixture, bool incomplete = false, const char* units = "m") {
    registerGdalDrivers();
    auto* manager = GetGDALDriverManager();
    auto* memory = manager->GetDriverByName("MEM");
    expect(memory, "Missing GDAL fixture memory driver");
    const bool gebco = fixture.provider == ReliefProvider::gebco;
    const Dataset source(memory->Create("", 64, 64, 1, gebco ? GDT_Int16 : GDT_Float32, nullptr), GDALClose);
    expect(bool(source), "Could not create fixture elevation raster");
    const auto bounds = terrainTileBounds(id);
    constexpr auto padding = 4;
    const auto west = toGeographic({bounds.west, 0}).longitude;
    const auto east = toGeographic({bounds.east, 0}).longitude;
    const auto north = toGeographic({0, bounds.north}).latitude;
    const auto south = toGeographic({0, bounds.south}).latitude;
    const auto width = (east - west) / (incomplete ? 124 : 64 - 2 * padding);
    const auto row = (north - south) / (64 - 2 * padding);
    const auto left = gebco ? std::clamp(west - padding * width, -180.0, 180.0 - 64 * width) : west - padding * width;
    std::array transform{left, width, 0.0, north + padding * row, 0.0, -row};
    OGRSpatialReference reference;
    expect(reference.importFromEPSG(4326) == OGRERR_NONE && source->SetSpatialRef(&reference) == CE_None &&
           source->SetGeoTransform(transform.data()) == CE_None, "Could not georeference regional fixture");
    auto* band = source->GetRasterBand(1);
    expect(band->Fill(height) == CE_None && band->SetUnitType(units) == CE_None &&
           source->SetMetadataItem("VERTICAL_DATUM", fixture.rasterDatum) == CE_None,
           "Could not populate regional fixture");
    if (gebco) {
        expect(band->SetMetadataItem("NETCDF_VARNAME", "elevation") == CE_None &&
               band->SetMetadataItem("units", units) == CE_None && band->SetNoDataValue(-32767) == CE_None &&
               source->SetMetadataItem("NC_GLOBAL#identifier_product_doi",
                   "DOI: 10.5285/4f68d5c7-45eb-f999-e063-7086abc036fa") == CE_None,
               "Could not identify the native GEBCO fixture");
    }
    auto* output = manager->GetDriverByName(path.extension() == ".nc" ? "netCDF" : "GTiff");
    expect(output, "Missing regional fixture encoding driver");
    Dataset copy(output->CreateCopy(path.c_str(), source.get(), false, nullptr, nullptr, nullptr), GDALClose);
    expect(bool(copy), "Could not save regional fixture elevation raster");
    copy.reset();
    const bool etopo = fixture.provider == ReliefProvider::etopo;
    auto attribution = etopo ? std::string{"ETOPO 2022"} : std::string(reliefProviderInfo(fixture.provider).name);
    if (gebco) attribution += " 2026";
    if (!etopo) {
        expect(relief_detail::verifyRawReliefRaster(path, fixture.provider), "The regional adapter rejected the fixture raster");
    }
    return {{id.zoom, id.x, id.y},
            {{fixture.provider, {.path = path, .datum = fixture.datum, .source = std::move(attribution),
              .identity = rasterIdentity(path), .coverage = ReliefRasterCoverage::nonPositive,
              .nativePreview = etopo ? ReliefNativePreview::none : ReliefNativePreview::combined}}},
            fixture.datum, {}, false};
}

void regionalTileIsContinuous(const FixtureDirectory& fixture, const char* filename, const SourceFixture& source = {}) {
    HeightTile world;
    world.id = source.id;
    world.elevations.fill(-1000);
    world.classification.fill(TerrainSurface::water);
    world.provenance = {"GEBCO", "2026", "Approximate mean sea level", 29'000.0F};
    const auto path = fixture.path / filename;
    auto inputs = rasterFixture(world.id, path, -3000, source);
    expect(regionalTerrainProvider(inputs.rasters.front().raster) == source.provider,
           "Verified sole regional raster did not pass admission");
    auto additional = inputs;
    additional.rasters.push_back({ReliefProvider::bluetopo, inputs.rasters.front().raster});
    expect(!regionalTerrainRaster(additional) && !composeRegionalTerrain(world, additional),
           "A single raster displaced a multi-provider regional surface");
    auto misidentified = inputs;
    misidentified.rasters.front().raster.source = "Other regional provider";
    expect(!regionalTerrainProvider(misidentified.rasters.front().raster) && !regionalTerrainRaster(misidentified),
           "A raster without verified regional provenance passed admission");
    auto unknownDatum = inputs;
    unknownDatum.rasters.front().raster.datum = VerticalDatum::unknown("Fixture without a documented datum");
    expect(!regionalTerrainRaster(unknownDatum), "A raster without its documented datum passed admission");
    auto mismatchedProvider = inputs;
    mismatchedProvider.rasters.front().provider = source.provider == ReliefProvider::etopo ? ReliefProvider::noaaCrm
                                                                                          : ReliefProvider::etopo;
    expect(!regionalTerrainRaster(mismatchedProvider), "Mismatched regional provider metadata passed admission");
    auto key = regionalTerrainGeneration(world, inputs);
    expect(key.has_value(), "Verified source could not generate a normalized regional key");
    const auto composed = composeRegionalTerrain(world, inputs);
    expect(bool(composed) && composed->provenance.datumStatus == TerrainDatumStatus::approximate,
           "Regional composition did not publish a visual-only tile");
    const auto& provider = reliefProviderInfo(source.provider);
    expect(composed->provenance.source.ends_with(provider.name) && composed->provenance.version == provider.version &&
           composed->provenance.datum.ends_with(source.datum.id), "The composite lost its provider and datum provenance");
    expect(composed->elevations[HeightTile::sampleIndex(16, 16)] == -3000 &&
           composed->elevations[HeightTile::sampleIndex(1, 16)] == -1313,
           "Regional height or transition is incorrect");
    if (source.provider == ReliefProvider::gebco) {
        auto annotated = inputs;
        annotated.rasters.front().raster.gebcoTypes = GebcoTypeIdentifiers{gebcoTypeIdentifierPath(path), "late types"};
        const auto withTypes = composeRegionalTerrain(world, annotated);
        expect(regionalTerrainGeneration(world, annotated) == key && withTypes && *withTypes == *composed,
               "TID provenance must not change the normalized elevations");
        const auto nonMetre = rasterFixture(world.id, fixture.path / "gebco-fathoms.nc", -3000, source, false, "fathom");
        expect(regionalTerrainRaster(nonMetre) && !composeRegionalTerrain(world, nonMetre),
               "GEBCO elevation with unexpected native units replaced the terrain fallback");
    }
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
    const auto replacement = rasterFixture(world.id, path, -2800, source);
    expect(!regionalTerrainGeneration(world, inputs) && !composeRegionalTerrain(world, inputs) &&
           regionalTerrainGeneration(world, replacement) != key, "Replaced input was used under its old identity");

    const auto incomplete = rasterFixture(world.id, fixture.path /
        (source.provider == ReliefProvider::gebco ? "incomplete.nc" : "incomplete.tif"), -3000, source, true);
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
        regionalTileIsContinuous(fixture, "gebco.nc", {
            ReliefProvider::gebco, VerticalDatum::regional("GEBCO:2026_NOMINAL_MSL"),
            "GEBCO 2026 nominal mean sea level", fixtureTile(-179.98, -16.45),
        });
        regionalTileIsContinuous(fixture, "ausbathytopo.tif", {
            ReliefProvider::ausBathyTopo, VerticalDatum::regional("AUSBATHYTOPO:2023_NOMINAL_MSL"),
            "AusBathyTopo 2023 nominal mean sea level", fixtureTile(151.32, -33.88),
        });
        regionalTileIsContinuous(fixture, "crm-mainland.tif", {
            ReliefProvider::noaaCrm, VerticalDatum::egm2008(), "EGM2008", fixtureTile(-122.57, 37.81),
        });
        regionalTileIsContinuous(fixture, "crm-hawaii.tif", {
            ReliefProvider::noaaCrm, VerticalDatum::regional("NOAA:CRM:HAWAII_MSL"),
            "NOAA_CRM_HAWAII_MSL", fixtureTile(-155.59, 19.24),
        });
        regionalTileIsContinuous(fixture, "crm-puerto-rico.tif", {
            ReliefProvider::noaaCrm, VerticalDatum::regional("NOAA:CRM:PUERTO_RICO_MSL"),
            "NOAA_CRM_PUERTO_RICO_MSL", fixtureTile(-66.05, 18.52),
        });
        std::cout << "Regional heightfield generations, fallback, and exact anchor edges passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
