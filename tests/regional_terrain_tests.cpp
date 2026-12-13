/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/coordinates.hpp"
#include "relief/raster_sidecars.hpp"
#include "relief/relief_cache.hpp"
#include "relief/relief_loader.hpp"
#include "scheduler/worker_pool.hpp"
#include "terrain/regional_terrain.hpp"
#include "terrain/regional_terrain_store.hpp"
#include "util/gdal_registration.hpp"

#include <gdal_priv.h>
#include <ogr_spatialref.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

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

enum class RasterFootprint { full, west, east, masked };

RegionalReliefInputs rasterFixture(TerrainTileId id, const fs::path& path, float height,
                                   const SourceFixture& fixture, RasterFootprint footprint = RasterFootprint::full,
                                   const char* units = "m",
                                   bool patternedGebco = false, std::optional<float> westHeight = {}) {
    registerGdalDrivers();
    auto* manager = GetGDALDriverManager();
    auto* memory = manager->GetDriverByName("MEM");
    expect(memory, "Missing GDAL fixture memory driver");
    const bool gebco = fixture.provider == ReliefProvider::gebco;
    const bool etopo = fixture.provider == ReliefProvider::etopo;
    const auto bounds = terrainTileBounds(id);
    constexpr auto padding = 4;
    const auto west = toGeographic({bounds.west, 0}).longitude;
    const auto east = toGeographic({bounds.east, 0}).longitude;
    const auto north = toGeographic({0, bounds.north}).latitude;
    const auto south = toGeographic({0, bounds.south}).latitude;
    const bool half = footprint == RasterFootprint::west || footprint == RasterFootprint::east;
    const auto width = (east - west) / ((64 - 2 * padding) * (half ? 2 : 1));
    const auto row = (north - south) / (64 - 2 * padding);
    const auto left = footprint == RasterFootprint::east ? east - (64 - padding) * width : west - padding * width;
    std::array transform{gebco ? std::clamp(left, -180.0, 180.0 - 64 * width) : left,
                         width, 0.0, north + padding * row, 0.0, -row};
    int columns = 64;
    int rows = 64;
    int firstColumn{};
    int firstRow{};
    if (patternedGebco) {
        constexpr auto samplesPerDegree = 240.0;
        firstColumn = static_cast<int>(std::floor((west + 180.0) * samplesPerDegree)) - padding;
        firstRow = static_cast<int>(std::floor((90.0 - north) * samplesPerDegree)) - padding;
        columns = static_cast<int>(std::ceil((east + 180.0) * samplesPerDegree)) + padding - firstColumn;
        rows = static_cast<int>(std::ceil((90.0 - south) * samplesPerDegree)) + padding - firstRow;
        transform = {-180.0 + firstColumn / samplesPerDegree, 1 / samplesPerDegree, 0.0,
                       90.0 - firstRow / samplesPerDegree, 0.0, -1 / samplesPerDegree};
    }
    const Dataset source(memory->Create("", columns, rows, 1, gebco ? GDT_Int16 : GDT_Float32, nullptr), GDALClose);
    expect(bool(source), "Could not create fixture elevation raster");
    OGRSpatialReference reference;
    expect(reference.importFromEPSG(4326) == OGRERR_NONE && source->SetSpatialRef(&reference) == CE_None &&
           source->SetGeoTransform(transform.data()) == CE_None, "Could not georeference regional fixture");
    auto* band = source->GetRasterBand(1);
    expect(band->Fill(height) == CE_None && band->SetUnitType(units) == CE_None &&
           source->SetMetadataItem("VERTICAL_DATUM", fixture.rasterDatum) == CE_None,
           "Could not populate regional fixture");
    if (footprint == RasterFootprint::masked) {
        const int firstGap = columns * 3 / 8;
        const int gapWidth = columns / 4;
        constexpr float missing = -32768;
        std::vector<float> gap(static_cast<std::size_t>(gapWidth) * rows, missing);
        expect(band->SetNoDataValue(missing) == CE_None &&
               band->RasterIO(GF_Write, firstGap, 0, gapWidth, rows, gap.data(), gapWidth, rows,
                              GDT_Float32, 0, 0, nullptr) == CE_None &&
               band->CreateMaskBand(GMF_PER_DATASET) == CE_None, "Could not create a sparse fixture mask");
        const int firstMasked = columns * 3 / 4;
        std::vector<std::uint8_t> mask(static_cast<std::size_t>(columns) * rows, 255);
        for (int y = 0; y < rows; ++y) {
            std::fill_n(mask.begin() + y * columns + firstMasked, columns - firstMasked, 0);
        }
        expect(band->GetMaskBand()->RasterIO(GF_Write, 0, 0, columns, rows, mask.data(), columns, rows,
                                            GDT_Byte, 0, 0, nullptr) == CE_None,
               "Could not mask finite values outside of the donor footprint");
    }
    if (westHeight) {
        const auto half = columns / 2;
        std::vector<float> samples(static_cast<std::size_t>(half) * rows, *westHeight);
        expect(band->RasterIO(GF_Write, 0, 0, half, rows, samples.data(), half, rows, GDT_Float32,
                              0, 0, nullptr) == CE_None, "Could not write the fixture coastline");
    }
    if (patternedGebco) {
        std::vector<std::int16_t> samples(static_cast<std::size_t>(columns) * rows);
        for (int y = 0; y < rows; ++y) {
            for (int x = 0; x < columns; ++x) {
                const auto longitude = firstColumn + x;
                const auto latitude = firstRow + y;
                const auto pattern = (longitude * 73 + latitude * 211 + (longitude % 101) * (latitude % 101) * 31) % 6000;
                samples[y * columns + x] = static_cast<std::int16_t>(pattern - 4000);
            }
        }
        expect(band->RasterIO(GF_Write, 0, 0, columns, rows, samples.data(), columns, rows, GDT_Int16,
                              0, 0, nullptr) == CE_None, "Could not write the shared GEBCO fixture lattice");
    }
    if (etopo) {
        expect(source->SetMetadataItem("NC_GLOBAL#summary", "ETOPO 2022 regional test") == CE_None &&
               source->SetMetadataItem("NC_GLOBAL#description", "EGM2008 height") == CE_None,
               "Could not identify the cached ETOPO fixture");
    }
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
    const auto& provider = reliefProviderInfo(fixture.provider);
    auto attribution = etopo ? std::string{"ETOPO 2022"} : std::string(provider.name);
    if (gebco) attribution += " 2026";
    if (!etopo) {
        expect(relief_detail::verifyRawReliefRaster(path, fixture.provider), "The regional adapter rejected the fixture raster");
    }
    return {{id.zoom, id.x, id.y},
            {{fixture.provider, {.path = path, .landOnly = provider.landOnly,
              .kind = provider.landOnly ? ReliefRasterKind::landDem : ReliefRasterKind::regional,
              .datum = fixture.datum, .source = std::move(attribution),
              .identity = rasterIdentity(path), .coverage = footprint == RasterFootprint::masked ?
                  ReliefRasterCoverage::unchecked : ReliefRasterCoverage::nonPositive,
              .nativePreview = etopo || provider.landOnly ? ReliefNativePreview::none : ReliefNativePreview::combined}}},
            false};
}

std::shared_ptr<const Chart> coverageChart(Bounds bounds, std::initializer_list<Bounds> coverage) {
    Chart chart{.name = "ENC coverage fixture", .bounds = bounds, .tiles = {}};
    Tile fill{.origin = bounds.center(), .bounds = {}, .order = coverageTileOrder,
              .vertices = {}, .layer = ChartLayer::coverage};
    for (const auto& part : coverage) {
        fill.bounds.merge(part);
        for (const auto point : std::array<Point, 6>{{
                 {part.west, part.south}, {part.east, part.south}, {part.east, part.north},
                 {part.west, part.south}, {part.east, part.north}, {part.west, part.north}}}) {
            fill.vertices.push_back({static_cast<float>(point.x - fill.origin.x),
                                     static_cast<float>(point.y - fill.origin.y), 0, 0, color(200, 200, 200)});
        }
    }
    chart.tiles.push_back(std::move(fill));
    return std::make_shared<const Chart>(std::move(chart));
}

void testOfflineAcquisitionAndPreparation(const FixtureDirectory& fixture) {
    const SourceFixture source;
    const auto cache = fixture.path / "acquisition";
    const auto& id = source.id;
    const auto path = cache / "relief-v1" / reliefProviderCacheKey(source.provider) /
        std::to_string(id.zoom) / std::to_string(id.x) / (std::to_string(id.y) + ".nc");
    fs::create_directories(path.parent_path());
    (void)rasterFixture(id, path, -3100, source);
    const auto providers = parseReliefProviders("etopo");
    WorkerPool workers(2);
    ReliefLoader loader(workers, cache, true, true, 0, {}, {.providers = providers});
    const auto bounds = terrainTileBounds(id);
    const View view{bounds.center(), (bounds.east - bounds.west) / 512.0, 0, 65};
    constexpr Point size{192, 96};
    loader.requestViewport(view, size, Activity::idle, true);
    loader.wait();
    const auto raw = loader.takeTerrainInputs();
    expect(raw && raw->size() == 1 && !raw->front().charted && regionalTerrainRaster(raw->front()),
           "Offline acquisition did not publish a verified regional heightfield input");
    const Bounds outer{bounds.west - 16, bounds.south - 16, bounds.east + 16, bounds.north + 16};
    const auto middle = bounds.center();
    const std::array enc{coverageChart(outer, {{outer.west, outer.south, middle.x, outer.north}}),
                         coverageChart(outer, {{middle.x, outer.south, outer.east, outer.north}})};
    loader.setCharts(enc);
    loader.requestViewport(view, size, Activity::idle, true);
    loader.wait();
    const auto charted = loader.takeTerrainInputs();
    expect(charted && charted->size() == 1 && charted->front().charted && !regionalTerrainRaster(charted->front()),
           "The union of available ENC coverage must suppress a fully masked regional anchor");

    auto exploration = view;
    exploration.relief.mode = ReliefPresentation::exploration;
    exploration.relief.showNautical = false;
    loader.requestViewport(exploration, size, Activity::idle, true);
    const auto unmasked = loader.takeTerrainInputs();
    expect(unmasked && !unmasked->front().charted && regionalTerrainRaster(unmasked->front()),
           "Exploration with nautical portrayal disabled must offer the underlying regional terrain");

    auto wrapped = view;
    wrapped.center.x += worldWidth;
    loader.requestViewport(wrapped, size, Activity::idle, true);
    loader.wait();
    const auto wrappedCoverage = loader.takeTerrainInputs();
    expect(wrappedCoverage && wrappedCoverage->front().charted,
           "The same exact coverage must suppress terrain in an adjacent world copy");

    const std::array withHole{coverageChart(outer, {
        {outer.west, outer.south, middle.x - 32, outer.north},
        {middle.x + 32, outer.south, outer.east, outer.north},
        {middle.x - 32, outer.south, middle.x + 32, middle.y - 32},
        {middle.x - 32, middle.y + 32, middle.x + 32, outer.north},
    })};
    loader.setCharts(withHole);
    loader.requestViewport(view, size, Activity::idle, true);
    loader.wait();
    const auto uncovered = loader.takeTerrainInputs();
    expect(uncovered && !uncovered->front().charted && regionalTerrainRaster(uncovered->front()),
           "An ENC no-data hole inside the coverage tile bounds must retain the regional anchor");

    const auto warm = prepareCachedRelief(workers, cache, {}, {}, {}, providers);
    expect(warm.total == 1 && warm.ready == 1 && warm.built + warm.reused == 1 && warm.skipped == 0,
           "Offline preparation did not persist the acquired heightfield");
    const auto corrupt = cache / "relief-v1" / reliefProviderCacheKey(source.provider) /
        std::to_string(id.zoom + 1) / std::to_string(id.x * 2) / (std::to_string(id.y * 2) + ".nc");
    fs::create_directories(corrupt.parent_path());
    std::ofstream(corrupt, std::ios::binary) << "invalid NetCDF";
    const auto cached = prepareCachedRelief(workers, cache, {}, {}, {}, providers);
    expect(cached.total == 2 && cached.ready == 1 && cached.skipped == 0,
           "A valid ancestor must not hide corrupt raw files from offline preparation diagnostics");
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
           "Verified regional raster did not pass admission");
    auto additional = inputs;
    additional.rasters.insert(additional.rasters.begin(), {ReliefProvider::bluetopo, inputs.rasters.front().raster});
    expect(regionalTerrainRaster(additional) == &additional.rasters.back().raster,
           "An unsupported overlapping raster displaced the available visual donor");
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
    const auto overlapped = composeRegionalTerrain(world, additional);
    expect(overlapped && *overlapped == *composed && regionalTerrainGeneration(world, additional) == key,
           "An unsupported source changed the selected heightfield or its key");
    const auto& provider = reliefProviderInfo(source.provider);
    expect(composed->provenance.source.ends_with(provider.name) && composed->provenance.version == provider.version &&
           composed->provenance.datum.ends_with(source.datum.id), "The composite lost its provider and datum provenance");
    expect(composed->elevations[HeightTile::sampleIndex(16, 16)] == -3000 &&
           composed->elevations[HeightTile::sampleIndex(2, 16)] == -2000,
           "Regional height or transition is incorrect");
    if (source.provider == ReliefProvider::gebco) {
        expect(composed->regionalElevations.size() == composed->elevations.size() &&
               composed->regionalElevations[HeightTile::sampleIndex(16, 16)] == -3000,
               "A verified GEBCO crop lost its untapered elevations");
        auto annotated = inputs;
        annotated.rasters.front().raster.gebcoTypes = GebcoTypeIdentifiers{gebcoTypeIdentifierPath(path), "late types"};
        const auto withTypes = composeRegionalTerrain(world, annotated);
        expect(sameRegionalTerrainRasters(inputs, annotated) && regionalTerrainGeneration(world, annotated) == key &&
               withTypes && *withTypes == *composed,
               "TID provenance must not change the normalized elevations");
        const auto nonMetre = rasterFixture(world.id, fixture.path / "gebco-fathoms.nc", -3000, source,
                                           RasterFootprint::full, "fathom");
        expect(regionalTerrainRaster(nonMetre) && !composeRegionalTerrain(world, nonMetre),
               "GEBCO elevation with unexpected native units replaced the terrain fallback");
    } else {
        expect(composed->regionalElevations.empty(), "An unverified shared lattice was offered for border joins");
    }
    constexpr auto last = HeightTile::intervals;
    for (int y = -1; y <= last + 1; ++y) {
        for (int x = -1; x <= last + 1; ++x) {
            if (x > 1 && x < last - 1 && y > 1 && y < last - 1) continue;
            const auto i = HeightTile::sampleIndex(x, y);
            expect(composed->elevations[i] == world.elevations[i] &&
                   composed->classification[i] == world.classification[i],
                   "An anchor changed a shared edge or a sample used by its normal");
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
        (source.provider == ReliefProvider::gebco ? "incomplete.nc" : "incomplete.tif"), -3000, source,
        RasterFootprint::west);
    const auto partial = composeRegionalTerrain(world, incomplete);
    expect(partial && partial->elevations[HeightTile::sampleIndex(8, 16)] == -3000 &&
           partial->elevations[HeightTile::sampleIndex(24, 16)] == -1000 && partial->regionalElevations.empty(),
           "Sparse terrain did not preserve its coarse fallback and non-joinable boundary");
    if (source.provider == ReliefProvider::ausBathyTopo) {
        const auto lower = rasterFixture(world.id, fixture.path / "lower-etopo.nc", -1600, {});
        auto ordered = replacement;
        ordered.rasters.push_back(lower.rasters.front());
        const auto preferred = composeRegionalTerrain(world, ordered);
        expect(preferred && preferred->elevations[HeightTile::sampleIndex(16, 16)] == -2800 &&
               preferred->provenance.source.ends_with(provider.name),
               "The first supported donor must follow acquisition priority");
        ordered.rasters.front() = incomplete.rasters.front();
        expect(!sameRegionalTerrainRasters(incomplete, ordered) &&
               regionalTerrainGeneration(world, incomplete) != regionalTerrainGeneration(world, ordered),
               "A newly available fallback must invalidate the known set of donors");
        const auto alternate = composeRegionalTerrain(world, ordered);
        expect(alternate && alternate->elevations[HeightTile::sampleIndex(16, 16)] == -1600 &&
               alternate->provenance.source.ends_with(reliefProviderInfo(ReliefProvider::etopo).name),
               "An incomplete higher priority donor blocked a complete lower priority donor");

        RegionalTerrainStore store(fixture.path / "alternate-cache", {});
        const auto cold = store.load(world, ordered, {});
        const auto warm = store.load(world, ordered, {});
        expect(cold.tile && cold.persisted && !cold.cached && warm.tile && warm.cached && *warm.tile == *alternate,
               "Offline and viewer normalization cannot reuse the cached lower priority donor");

        const auto next = rasterFixture(world.id, fixture.path / "lower-etopo.nc", -1800, {});
        ordered.rasters.back() = next.rasters.front();
        const auto changedFallback = store.load(world, ordered, {});
        expect(changedFallback.tile && !changedFallback.cached &&
               changedFallback.tile->elevations[HeightTile::sampleIndex(16, 16)] == -1800,
               "A lower priority donor replacement reused a stale cached tile");
        ordered.rasters.front() = replacement.rasters.front();
        const auto changedPreferred = store.load(world, ordered, {});
        expect(changedPreferred.tile && !changedPreferred.cached && *changedPreferred.tile == *preferred,
               "A now-complete preferred donor reused the lower priority cached tile");
    }
    auto child = world;
    child.id = {world.id.zoom + 1, world.id.x * 2, world.id.y * 2};
    expect(!composeRegionalTerrain(child, replacement), "Anchor crop was repurposed as a child with different edges");
    std::stop_source stop;
    stop.request_stop();
    expect(!composeRegionalTerrain(world, replacement, stop.get_token()), "Cancelled regional work published a tile");
}

void sparseRegionalSources(const FixtureDirectory& fixture) {
    HeightTile world;
    world.id = fixtureTile(-122.57, 37.81);
    world.elevations.fill(-1000);
    world.classification.fill(TerrainSurface::water);
    world.provenance = {"GEBCO", "2026", "Approximate mean sea level", 29'000.0F};
    const SourceFixture crm{ReliefProvider::noaaCrm};
    constexpr auto west = HeightTile::sampleIndex(8, 16);
    constexpr auto middle = HeightTile::sampleIndex(16, 16);
    constexpr auto east = HeightTile::sampleIndex(24, 16);
    constexpr auto edge = HeightTile::sampleIndex(1, 16);

    const auto primary = rasterFixture(world.id, fixture.path / "crm-west.tif", -3200, crm, RasterFootprint::west);
    auto mosaic = primary;
    const auto adjacent = rasterFixture(world.id, fixture.path / "crm-east.tif", -3200, crm, RasterFootprint::east);
    mosaic.rasters.push_back(adjacent.rasters.front());
    const auto joined = composeRegionalTerrain(world, mosaic);
    expect(joined && joined->elevations[west] == -3200 && joined->elevations[middle] == -3200 &&
           joined->elevations[east] == -3200 && joined->elevations[edge] == -1000,
           "Matching crops did not cover the full lattice while preserving the tile edge");

    const auto different = rasterFixture(world.id, fixture.path / "crm-other-east.tif", -1900, crm,
                                         RasterFootprint::east);
    mosaic.rasters.back() = different.rasters.front();
    const auto tapered = composeRegionalTerrain(world, mosaic);
    expect(tapered && tapered->elevations[west] == -3200 && tapered->elevations[east] == -1900 &&
           tapered->elevations[middle] > -1900,
           "Disagreeing same-source crops were joined without a transition");

    const auto compatible = rasterFixture(world.id, fixture.path / "sparse-base-etopo.tif", -1800, {});
    mosaic.rasters.back() = compatible.rasters.front();
    const auto refined = composeRegionalTerrain(world, mosaic);
    expect(refined && refined->elevations[west] == -3200 && refined->elevations[east] == -1800 &&
           refined->classification == world.classification &&
           refined->provenance.source.find("NOAA Coastal Relief Models") != std::string::npos &&
           refined->provenance.source.find("NOAA ETOPO") != std::string::npos &&
           refined->provenance.datumStatus == TerrainDatumStatus::approximate,
           "Sparse regional data did not refine a same-datum complete fallback");
    RegionalTerrainStore store(fixture.path / "sparse-cache", {});
    const auto cold = store.load(world, mosaic, {});
    const auto warm = store.load(world, mosaic, {});
    expect(cold.tile && cold.persisted && !cold.cached && warm.tile && warm.cached && *warm.tile == *refined,
           "Sparse composed terrain changed after reopening the normalized tile");

    const SourceFixture hawaii{ReliefProvider::noaaCrm, VerticalDatum::regional("NOAA:CRM:HAWAII_MSL"),
                               "NOAA_CRM_HAWAII_MSL"};
    const auto incompatible = rasterFixture(world.id, fixture.path / "sparse-other-datum.tif", -1900, hawaii,
                                           RasterFootprint::east);
    mosaic.rasters.back() = incompatible.rasters.front();
    const auto separate = composeRegionalTerrain(world, mosaic);
    expect(separate && separate->elevations[west] == -3200 && separate->elevations[east] == -1000 &&
           separate->provenance.datum.ends_with("EGM2008"),
           "An incompatible lower-priority sparse donor changed the mosaic datum");

    const auto masked = rasterFixture(world.id, fixture.path / "crm-masked.tif", -3200, crm, RasterFootprint::masked);
    const auto valid = composeRegionalTerrain(world, masked);
    expect(valid && valid->elevations[west] < -1000 && valid->elevations[middle] == -1000 &&
           valid->elevations[HeightTile::sampleIndex(28, 16)] == -1000,
           "A no-data sample or an explicit invalid mask replaced valid worldwide terrain");

    for (int y = -1; y <= HeightTile::intervals + 1; ++y) {
        for (int x = -1; x <= 7; ++x) {
            const auto i = HeightTile::sampleIndex(x, y);
            world.elevations[i] = 250;
            world.classification[i] = TerrainSurface::land;
        }
    }
    const auto coast = composeRegionalTerrain(world, primary);
    expect(coast && coast->classification == world.classification && coast->elevations[west] == -1000 &&
           coast->elevations[HeightTile::sampleIndex(7, 16)] == 250 &&
           coast->elevations[HeightTile::sampleIndex(12, 16)] < -1000,
           "Sparse merging moved the coastline or failed to refine water away from it");
}

void sharedNativeGebcoBorders(const FixtureDirectory& fixture) {
    const SourceFixture gebco{ReliefProvider::gebco, VerticalDatum::regional("GEBCO:2026_NOMINAL_MSL"),
                              "GEBCO 2026 nominal mean sea level"};
    constexpr int last = HeightTile::intervals;
    const auto crop = [&](int x, int y) {
        HeightTile world;
        world.id = {10, x, y};
        world.elevations.fill(-700);
        world.classification.fill(TerrainSurface::water);
        world.provenance = {"GEBCO", "2026", "Approximate mean sea level", 29'000.0F};
        const auto path = fixture.path / ("pattern-" + std::to_string(x) + "-" + std::to_string(y) + ".nc");
        const auto inputs = rasterFixture(world.id, path, -3000, gebco, RasterFootprint::full, "m", true);
        const auto result = composeRegionalTerrain(world, inputs);
        expect(result && result->regionalElevations.size() == world.elevations.size(),
               "Verified overlapping native crops failed to normalize");
        return result;
    };
    const auto upperLeft = crop(68, 454);
    const auto upperRight = crop(69, 454);
    const auto lowerLeft = crop(68, 455);
    for (int along = -1; along <= last + 1; ++along) {
        for (int offset = -1; offset <= 1; ++offset) {
            const auto east = upperLeft->regionalElevations[HeightTile::sampleIndex(last + offset, along)];
            const auto west = upperRight->regionalElevations[HeightTile::sampleIndex(offset, along)];
            const auto south = upperLeft->regionalElevations[HeightTile::sampleIndex(along, last + offset)];
            const auto north = lowerLeft->regionalElevations[HeightTile::sampleIndex(along, offset)];
            expect(east != HeightTile::noData && east == west && south != HeightTile::noData && south == north,
                   "Adjacent GEBCO crops disagree on a shared edge or its normal halo");
            expect(upperLeft->elevations[HeightTile::sampleIndex(last + offset, along)] == -700 &&
                   upperLeft->elevations[HeightTile::sampleIndex(along, last + offset)] == -700,
                   "An untapered native border modified the portable fallback surface");
        }
    }
}

void copernicusRefinesOnlyGebcoLand(const FixtureDirectory& fixture) {
    const SourceFixture gebco{ReliefProvider::gebco, VerticalDatum::regional("GEBCO:2026_NOMINAL_MSL"),
                              "GEBCO 2026 nominal mean sea level"};
    const SourceFixture glo30{ReliefProvider::copernicus30};
    const SourceFixture glo90{ReliefProvider::copernicus90};
    HeightTile world;
    world.id = {11, 139, 910};
    world.elevations.fill(-700);
    world.classification.fill(TerrainSurface::water);
    world.provenance = {"GEBCO", "2026", "Approximate mean sea level", 29'000.0F};
    const auto primary = rasterFixture(world.id, fixture.path / "coastal-gebco.nc", 200, gebco,
                                       RasterFootprint::full, "m", false, -200);
    const auto fine = rasterFixture(world.id, fixture.path / "copernicus-30.tif", 800, glo30);
    const auto coarse = rasterFixture(world.id, fixture.path / "copernicus-90.tif", 600, glo90);
    const auto noLand = rasterFixture(world.id, fixture.path / "copernicus-empty.tif", 0, glo30);
    const auto unreadable = rasterFixture(world.id, fixture.path / "copernicus-unsupported-unit.tif", 800, glo30,
                                          RasterFootprint::full, "fixture-unknown-unit");
    expect(!regionalTerrainRaster(fine) && !composeRegionalTerrain(world, fine) &&
           !regionalTerrainGeneration(world, fine), "Copernicus alone changed the worldwide surface");

    const auto base = composeRegionalTerrain(world, primary);
    expect(base && base->landRefinement == TerrainLandRefinement::none, "GEBCO-only fixture did not compose");
    auto ordered = primary;
    ordered.rasters.push_back(coarse.rasters.front());
    ordered.rasters.push_back(fine.rasters.front());
    expect(!sameRegionalTerrainRasters(primary, ordered) &&
           regionalTerrainGeneration(world, primary) != regionalTerrainGeneration(world, ordered),
           "A GEBCO land refinement did not invalidate the regional tile");
    const auto refined = composeRegionalTerrain(world, ordered);
    expect(refined && refined->landRefinement == TerrainLandRefinement::copernicus30 &&
           refined->classification == base->classification && refined->provenance == base->provenance,
           "GLO-30 priority or native GEBCO surface metadata changed");

    constexpr auto last = HeightTile::intervals;
    constexpr auto interior = HeightTile::sampleIndex(24, 16);
    expect(refined->elevations[interior] == 800 && refined->regionalElevations[interior] == 800,
           "GLO-30 did not refine both height grids inland");
    bool shoreline{};
    bool taper{};
    for (int y = -1; y <= last + 1; ++y) {
        for (int x = -1; x <= last + 1; ++x) {
            const auto i = HeightTile::sampleIndex(x, y);
            if (std::min({x, y, last - x, last - y}) <= 4 || base->classification[i] != TerrainSurface::land) {
                expect(refined->elevations[i] == base->elevations[i] &&
                       refined->regionalElevations[i] == base->regionalElevations[i],
                       "Copernicus changed a water or preserved edge sample");
            } else if (y == 16 && base->classification[HeightTile::sampleIndex(x - 1, y)] == TerrainSurface::water) {
                expect(refined->elevations[i] == base->elevations[i], "Copernicus changed the shoreline knot");
                shoreline = true;
            } else if (y == 16 && refined->elevations[i] > base->elevations[i] && refined->elevations[i] < 800) {
                taper = true;
            }
        }
    }
    expect(shoreline && taper, "The coastal fixture did not exercise the Copernicus transition");

    RegionalTerrainStore store(fixture.path / "copernicus-cache", {});
    const auto cold = store.load(world, ordered, {});
    const auto warm = store.load(world, ordered, {});
    expect(cold.tile && cold.persisted && !cold.cached && warm.tile && warm.cached && *warm.tile == *refined,
           "The cached GLO-30 refinement changed on reload");
    for (const auto* unavailable : {&noLand, &unreadable}) {
        ordered.rasters.back() = unavailable->rasters.front();
        const auto fallback = store.load(world, ordered, {});
        expect(fallback.tile && !fallback.cached && fallback.tile->landRefinement == TerrainLandRefinement::copernicus90 &&
               fallback.tile->elevations[interior] == 600 && fallback.tile->regionalElevations[interior] == 600,
               "An unusable GLO-30 crop blocked GLO-90 land refinement");
    }
    ordered.charted = true;
    expect(!composeRegionalTerrain(world, ordered) && !regionalTerrainGeneration(world, ordered),
           "A charted anchor was eligible for Copernicus land refinement");

    const auto etopo = rasterFixture(world.id, fixture.path / "non-gebco-land.tif", 200, {});
    auto alternate = etopo;
    alternate.rasters.push_back(fine.rasters.front());
    const auto noRefinement = composeRegionalTerrain(world, alternate);
    expect(noRefinement && noRefinement->landRefinement == TerrainLandRefinement::none &&
           sameRegionalTerrainRasters(etopo, alternate) &&
           regionalTerrainGeneration(world, etopo) == regionalTerrainGeneration(world, alternate),
           "Copernicus changed the terrain or cache key of a non-GEBCO anchor");
    alternate.rasters.push_back(primary.rasters.front());
    const auto preferredEtopo = composeRegionalTerrain(world, alternate);
    expect(preferredEtopo && *preferredEtopo == *noRefinement,
           "Copernicus caused GEBCO to replace the selected regional donor");

    world.elevations.fill(200);
    world.classification.fill(TerrainSurface::land);
    auto flat = rasterFixture(world.id, fixture.path / "flat-gebco.nc", 200, gebco);
    expect(!composeRegionalTerrain(world, flat), "An unchanged GEBCO donor replaced the worldwide tile");
    flat.rasters.push_back(fine.rasters.front());
    const auto fromFlat = composeRegionalTerrain(world, flat);
    expect(fromFlat && fromFlat->elevations[interior] == 800 &&
           fromFlat->landRefinement == TerrainLandRefinement::copernicus30,
           "Matching worldwide and native GEBCO elevations blocked Copernicus refinement");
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
        sharedNativeGebcoBorders(fixture);
        sparseRegionalSources(fixture);
        copernicusRefinesOnlyGebcoLand(fixture);
        testOfflineAcquisitionAndPreparation(fixture);
        std::cout << "Regional heightfield generations, fallback, and exact anchor edges passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
