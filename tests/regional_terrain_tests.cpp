/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/coordinates.hpp"
#include "relief/raster_sidecars.hpp"
#include "relief/relief_cache.hpp"
#include "relief/relief_loader.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "terrain/chart_surface.hpp"
#include "terrain/terrain_canvas.hpp"
#include "terrain/regional_terrain.hpp"
#include "terrain/regional_terrain_store.hpp"
#include "util/gdal_registration.hpp"

#include <gdal_priv.h>
#include <ogr_spatialref.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <future>
#include <latch>
#include <thread>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <random>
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
        auto pattern = (fs::temp_directory_path() / "chart_api-regional-heightfield-XXXXXX").string();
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
    auto identity = relief_detail::rasterIdentity(path);
    expect(!identity.empty(), "Cannot get raster fixture identity");
    return identity;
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

void testVisibleAcquisitionMemoryRetry(const FixtureDirectory& fixture) {
    using namespace std::chrono_literals;
    const SourceFixture source;
    const auto bounds = terrainTileBounds(source.id);
    const View view{bounds.center(), (bounds.east - bounds.west) / 512.0, 0, 65};
    auto resources = std::make_shared<ResourceManager>(ResourceBudgets{.temporaryBytes = 4U << 20});
    auto held = resources->tryReserve(ResourceKind::preparation, 4U << 20, Priority::visibleChart);
    expect(held.has_value(), "Could not occupy the transfer budget");
    WorkerPool workers(2, resources);
    std::atomic<unsigned> calls{};
    ReliefLoader loader(workers, fixture.path / "transfer-pressure", false, true, 0, {}, {
        .download = [&](std::string_view, const fs::path& path, std::stop_token) {
            ++calls;
            (void)rasterFixture(source.id, path, -3100, source);
        }, .retry = 30s, .providers = parseReliefProviders("etopo")}, resources);
    loader.requestViewport(view, {192, 96}, Activity::idle, true);
    const auto waitFor = [&](bool limited) {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        do {
            if (auto update = loader.take(); update && update->ready &&
                (update->resourceLimited != 0) == limited) return true;
            std::this_thread::sleep_for(5ms);
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    };
    expect(waitFor(true) && calls == 0, "An exhausted transfer budget must postpone the visible download");
    held.reset();
    expect(waitFor(false) && calls == 1, "Memory recovery should not wait for network backoff or another pan");
    const auto inputs = loader.takeTerrainInputs();
    expect(inputs && !inputs->empty() && regionalTerrainRaster(inputs->front()), "The retried raster was lost");
}

void testBackgroundRelief(const FixtureDirectory& fixture) {
    using namespace std::chrono_literals;
    const SourceFixture source;
    const auto bounds = terrainTileBounds(source.id);
    const View view{bounds.center(), (bounds.east - bounds.west) / 512.0, 0, 0};
    constexpr Point size{192, 96};
    const auto cache = fixture.path / "background";
    const auto providers = parseReliefProviders("etopo");
    WorkerPool workers(1);
    const auto wait = [](auto done) {
        const auto deadline = std::chrono::steady_clock::now() + 4s;
        while (std::chrono::steady_clock::now() < deadline) {
            if (done()) return true;
            std::this_thread::sleep_for(10ms);
        }
        return false;
    };
    const auto prepared = [&] {
        return normalizedTerrainStatus(cache, false, TerrainInspection::concurrent).rows >= 1;
    };
    std::atomic<bool> started{}, release{}, aborted{};
    std::atomic<int> calls{};
    {
        ReliefLoader loader(workers, cache, false, false, 0, {}, {
            .download = [&](std::string_view, const fs::path& path, std::stop_token stop) {
                ++calls;
                started = true;
                while (!release && !stop.stop_requested()) std::this_thread::sleep_for(1ms);
                if (stop.stop_requested()) {
                    aborted = true;
                    return;
                }
                (void)rasterFixture(source.id, path, -3100, source);
            }, .providers = providers});
        loader.requestViewport(view, size, Activity::idle, true);
        expect(wait([&] { return started.load(); }), "A flat interactive view never started terrain acquisition");
        loader.requestViewport(view, size, Activity::idle, false);
        release = true;
        expect(wait(prepared) && !aborted && calls == 1,
               "Leaving the viewport lost a pending terrain transfer or its preparation");
    }
    const auto warm = prepareCachedRelief(workers, cache, {}, {}, {}, providers);
    expect(warm.ready == 1 && warm.reused == 1, "The online background result was not reusable offline");

    // Keep only the raw acquisition. Opening a different area offline must
    // prewarm this cached tile without enabling any presentation work.
    fs::remove_all(cache / terrainStoreCacheDirectory);
    {
        TerrainCanvas canvas(workers, {.cacheDirectory = cache, .resources = {}, .wake = {},
                                       .providers = providers, .offline = true});
        const auto frame = canvas.update(view, size, Activity::idle, false, false, false);
        expect(frame.surface.tiles.empty() && frame.regionalReady && wait(prepared),
               "An offline flat view did not prepare its cache independently of drawing");
    }
    const auto offline = prepareCachedRelief(workers, cache, {}, {}, {}, providers);
    expect(offline.reused == 1, "The offline background pass left the regional tile unprepared");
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
    View view{bounds.center(), (bounds.east - bounds.west) / 512.0, 0, 65};
    view.relief.mode = ReliefPresentation::nautical3d;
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
    expect(charted && charted->size() == 1 && charted->front().charted && regionalTerrainRaster(charted->front()),
           "Exact ENC coverage should leave cached terrain sources available");

    auto wrapped = view;
    wrapped.center.x += worldWidth;
    for (const auto mode : {ReliefPresentation::automatic, ReliefPresentation::exploration}) {
        auto tilted = view;
        tilted.relief.mode = mode;
        loader.requestViewport(tilted, size, Activity::idle, true);
        loader.wait();
        const auto unmasked = loader.takeTerrainInputs();
        expect(unmasked && unmasked->size() == 1 && !unmasked->front().charted &&
                   regionalTerrainRaster(unmasked->front()),
               "Chart annotations must not suppress regional terrain in tilted and exploration views");

        loader.requestViewport(wrapped, size, Activity::idle, true);
        loader.wait();
        const auto wrappedCoverage = loader.takeTerrainInputs();
        expect(wrappedCoverage && wrappedCoverage->size() == 1 && wrappedCoverage->front().charted,
               "Nautical 3D must restore the exact chart mask in the adjacent world copy");
    }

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
    expect(regionalTerrainProvider(inputs.rasters.front().raster()) == source.provider,
           "Verified regional raster did not pass admission");
    auto additional = inputs;
    additional.rasters.insert(additional.rasters.begin(), {ReliefProvider::bluetopo, inputs.rasters.front().raster()});
    expect(regionalTerrainRaster(additional) == &additional.rasters.back().raster(),
           "An unsupported overlapping raster displaced the available visual donor");
    auto misidentified = inputs;
    {
        auto replacement = misidentified.rasters.front().raster();
        replacement.source = "Other regional provider";
        misidentified.rasters.front() = {source.provider, std::move(replacement)};
    }
    expect(!regionalTerrainProvider(misidentified.rasters.front().raster()) && !regionalTerrainRaster(misidentified),
           "A raster without verified regional provenance passed admission");
    auto unknownDatum = inputs;
    {
        auto replacement = unknownDatum.rasters.front().raster();
        replacement.datum = VerticalDatum::unknown("Fixture without a documented datum");
        unknownDatum.rasters.front() = {source.provider, std::move(replacement)};
    }
    expect(!regionalTerrainRaster(unknownDatum), "A raster without its documented datum passed admission");
    auto mismatchedProvider = inputs;
    mismatchedProvider.rasters.front().provider = source.provider == ReliefProvider::etopo ? ReliefProvider::noaaCrm
                                                                                          : ReliefProvider::etopo;
    expect(!regionalTerrainRaster(mismatchedProvider), "Mismatched regional provider metadata passed admission");
    auto key = regionalTerrainGeneration(world, inputs);
    expect(key.has_value(), "Verified source could not generate a normalized regional key");
    const auto composed = composeRegionalTerrain(world, inputs);
    expect(bool(composed), "Regional composition did not publish a canonical tile");
    const auto overlapped = composeRegionalTerrain(world, additional);
    expect(overlapped && *overlapped == *composed && regionalTerrainGeneration(world, additional) == key,
           "An unsupported source changed the selected heightfield or its key");
    const auto& provider = reliefProviderInfo(source.provider);
    expect(composed->provenance.source.ends_with(provider.name) &&
           composed->provenance.resolutionMetres > 0 &&
           composed->provenance.effectiveResolutionMetres >= composed->provenance.resolutionMetres &&
           composed->provenance.uncertaintyMetres < 0 &&
           composed->contributions.back().datum == source.datum.id &&
           !composed->contributions.back().generation.empty(),
           "The composite lost its source, generation, resolution, or vertical datum");
    expect(composed->elevations[HeightTile::sampleIndex(16, 16)] == -3000 &&
           composed->elevations[HeightTile::sampleIndex(4, 16)] == -3000,
           "The regional crop was tapered to a synthetic tile border");
    if (source.provider == ReliefProvider::gebco) {
        auto annotated = inputs;
        {
            auto replacement = annotated.rasters.front().raster();
            replacement.gebcoTypes = GebcoTypeIdentifiers{gebcoTypeIdentifierPath(path), "late types"};
            annotated.rasters.front() = {source.provider, std::move(replacement)};
        }
        const auto withTypes = composeRegionalTerrain(world, annotated);
        expect(regionalTerrainGeneration(world, annotated) == key &&
               withTypes && *withTypes == *composed,
               "TID provenance must not change the normalized elevations");
        const auto nonMetre = rasterFixture(world.id, fixture.path / "gebco-fathoms.nc", -3000, source,
                                           RasterFootprint::full, "fathom");
        bool rejected{};
        try {
            rejected = !composeRegionalTerrain(world, nonMetre);
        } catch (const std::runtime_error&) {
            rejected = true;
        }
        expect(rejected, "GEBCO elevation with unexpected native units replaced the terrain fallback");
    }
    auto newWorld = world;
    --newWorld.elevations[0];
    expect(regionalTerrainGeneration(newWorld, inputs) != key, "Changed world generation reused an old regional tile");
    inputs.charted = true;
    RegionalTerrainNames names;
    const auto charted = composeRegionalTerrain(world, inputs, {}, nullptr, &names);
    const auto sibling = composeRegionalTerrain(world, inputs, {}, nullptr, &names);
    expect(charted && sibling && charted->provenance.source.c_str() == sibling->provenance.source.c_str() &&
           charted->contributions.back().source.c_str() == sibling->contributions.back().source.c_str(),
           "Composition copied common regional source metadata");
    expect(regionalTerrainRaster(inputs) && charted && *charted == *composed &&
           regionalTerrainGeneration(world, inputs) == key, "Chart coverage changed a normalized heightfield");
    {
        PackTerrainComposer composer;
        for (int i = 0; i < 2; ++i) {
            bool complete{};
            const auto packed = composer.compose(world, inputs, complete);
            expect(complete && packed && *packed == *charted, "Sharing a decoded raster changed terrain");
        }
        auto stale = inputs;
        auto record = inputs.rasters.front().raster();
        record.identity += "-stale";
        stale.rasters.front() = {source.provider, std::move(record)};
        bool complete{};
        expect(!composer.compose(world, stale, complete), "Export used a stale raster generation");
    }
    inputs.charted = false;
    const auto replacement = rasterFixture(world.id, path, -2800, source);
    bool replaced{};
    expect(!regionalTerrainGeneration(world, inputs, &replaced) && replaced && !composeRegionalTerrain(world, inputs) &&
           regionalTerrainGeneration(world, replacement) != key, "Replaced input was used under its old identity");
    RegionalTerrainStore staleStore({}, {});
    bool postponed{};
    try {
        (void)staleStore.load(world, inputs, {});
    } catch (const std::runtime_error&) {
        postponed = true;
    }
    expect(postponed && staleStore.load(world, replacement, {}).tile,
           "A stale input generation entered preparation instead of its verified replacement");

    const auto incomplete = rasterFixture(world.id, fixture.path /
        (source.provider == ReliefProvider::gebco ? "incomplete.nc" : "incomplete.tif"), -3000, source,
        RasterFootprint::west);
    const auto partial = composeRegionalTerrain(world, incomplete);
    expect(partial && partial->elevations[HeightTile::sampleIndex(8, 16)] == -3000 &&
           partial->elevations[HeightTile::sampleIndex(24, 16)] == -1000,
           "Sparse terrain did not preserve the fallback outside its actual support");
    if (source.provider == ReliefProvider::ausBathyTopo) {
        const auto lower = rasterFixture(world.id, fixture.path / "lower-etopo.nc", -1600, {});
        auto ordered = replacement;
        ordered.rasters.push_back(lower.rasters.front());
        const auto preferred = composeRegionalTerrain(world, ordered);
        expect(preferred && preferred->elevations[HeightTile::sampleIndex(16, 16)] == -2800 &&
               preferred->provenance.source.ends_with(provider.name),
               "The first supported donor must follow acquisition priority");
        ordered.rasters.front() = incomplete.rasters.front();
        expect(regionalTerrainGeneration(world, incomplete) != regionalTerrainGeneration(world, ordered),
               "A newly available fallback must invalidate the known set of donors");
        const auto alternate = composeRegionalTerrain(world, ordered);
        expect(alternate && alternate->elevations[HeightTile::sampleIndex(24, 16)] == -1600 &&
               alternate->provenance.source.ends_with(reliefProviderInfo(ReliefProvider::etopo).name),
               "An incomplete higher priority donor blocked a complete lower priority donor");

        RegionalTerrainStore store(fixture.path / "alternate-cache", {});
        const auto cold = store.load(world, ordered, {});
        const auto warm = store.load(world, ordered, {});
        expect(cold.tile && cold.persisted && !cold.cached && warm.tile && warm.cached && *warm.tile == *alternate,
               "Offline and viewer normalization cannot reuse the cached lower priority donor");

        const auto preparationCache = fixture.path / "prepared-cache";
        RegionalTerrainStore preparation(preparationCache, {});
        auto prepared = preparation.load(world, ordered, {}, true);
        expect(prepared.tile && !prepared.persisted && !prepared.pendingGeneration.empty() &&
               normalizedTerrainStatus(preparationCache, false).rows == 0,
               "Headless normalization published a candidate before its batch");
        const std::array batch{&prepared};
        preparation.persistPrepared(batch, {});
        const auto preparedHit = preparation.load(world, ordered, {}, true);
        expect(prepared.persisted && prepared.pendingGeneration.empty() && preparedHit.cached &&
               *preparedHit.tile == *alternate,
               "Headless batch did not publish a reusable normalized heightfield");

        const auto next = rasterFixture(world.id, fixture.path / "lower-etopo.nc", -1800, {});
        ordered.rasters.back() = next.rasters.front();
        const auto changedFallback = store.load(world, ordered, {});
        expect(changedFallback.tile && !changedFallback.cached &&
               changedFallback.tile->elevations[HeightTile::sampleIndex(24, 16)] == -1800,
               "A lower priority donor replacement reused a stale cached tile");
        ordered.rasters.front() = replacement.rasters.front();
        const auto changedPreferred = store.load(world, ordered, {});
        expect(changedPreferred.tile && !changedPreferred.cached && *changedPreferred.tile == *preferred,
               "A now-complete preferred donor reused the lower priority cached tile");
    }
    auto child = world;
    child.id = {world.id.zoom + 1, world.id.x * 2, world.id.y * 2};
    const auto descendant = composeRegionalTerrain(child, replacement);
    expect(descendant && descendant->id == child.id &&
           descendant->elevations[HeightTile::sampleIndex(16, 16)] == -2800,
           "A regional source was not reused for its descendant");
    std::stop_source stop;
    stop.request_stop();
    expect(!composeRegionalTerrain(world, replacement, stop.get_token()), "Cancelled regional work published a tile");
}

struct IrregularRaster {
    const char* name;
    ReliefProvider provider{ReliefProvider::noaaCrm};
    int epsg{4326};
    bool noData{}, mask{}, alpha{};
    double rotation{};
    TerrainTileId id{10, 163, 395};
};

// Noise around sea level with gaps, over only a part of the tile, so that
// sampling meets coastlines, missing pixels and every edge of the raster.
RegionalReliefInputs irregularFixture(const FixtureDirectory& fixture, const IrregularRaster& kind) {
    registerGdalDrivers();
    constexpr int columns = 70, rows = 53;
    const auto bounds = terrainTileBounds(kind.id);
    OGRSpatialReference mercator, reference;
    expect(mercator.importFromEPSG(3857) == OGRERR_NONE && reference.importFromEPSG(kind.epsg) == OGRERR_NONE,
           "Missing coordinate system of an irregular fixture");
    mercator.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    reference.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    const std::unique_ptr<OGRCoordinateTransformation, decltype(&OGRCoordinateTransformation::DestroyCT)> project(
        OGRCreateCoordinateTransformation(&mercator, &reference), OGRCoordinateTransformation::DestroyCT);
    const auto side = bounds.east - bounds.west;
    // A raster at the antimeridian starts in the previous world copy.
    const bool wraps = kind.id.x == 0;
    std::array x{bounds.west + (wraps ? 0.0 : 0.13) * side, bounds.west + 0.91 * side};
    std::array y{bounds.north + 0.2 * side, bounds.south + 0.07 * side};
    expect(project && project->Transform(2, x.data(), y.data()), "Cannot place an irregular fixture");
    if (wraps) x[0] -= 0.4 * (x[1] - x[0]);
    const auto width = (x[1] - x[0]) / columns;
    const auto height = (y[1] - y[0]) / rows;
    const std::array transform{x[0], width, kind.rotation * width, y[0], kind.rotation * height, height};
    const int bands = kind.alpha ? 2 : 1;
    auto* manager = GetGDALDriverManager();
    const Dataset source(manager->GetDriverByName("MEM")->Create("", columns, rows, bands, GDT_Float32, nullptr), GDALClose);
    expect(source && source->SetSpatialRef(&reference) == CE_None &&
           source->SetGeoTransform(const_cast<double*>(transform.data())) == CE_None, "Cannot create an irregular fixture");
    std::mt19937 random(4711);
    std::uniform_real_distribution<float> noise(-9.0F, 9.0F);
    std::vector<float> samples(columns * rows), opacity(columns * rows, 255);
    std::vector<std::uint8_t> mask(columns * rows, 255);
    for (int i = 0; i < columns * rows; ++i) {
        samples[i] = 14.0F * std::sin(static_cast<float>(i % columns) * 0.21F) +
                     11.0F * std::cos(static_cast<float>(i / columns) * 0.17F) + noise(random);
        const auto chance = random() % 60;
        if (chance == 0) samples[i] = std::numeric_limits<float>::quiet_NaN();
        if (chance == 1) samples[i] = 20'000; // Outside any elevation on Earth.
        if (chance == 2 && kind.noData) samples[i] = -32768;
        if (chance == 3) mask[i] = 0;
        if (chance == 4) opacity[i] = 0;
    }
    const auto write = [&](GDALRasterBand* band, void* data, GDALDataType type) {
        expect(band && band->RasterIO(GF_Write, 0, 0, columns, rows, data, columns, rows, type, 0, 0, nullptr) == CE_None,
               "Cannot fill an irregular fixture");
    };
    write(source->GetRasterBand(1), samples.data(), GDT_Float32);
    if (kind.noData) source->GetRasterBand(1)->SetNoDataValue(-32768);
    if (kind.mask) {
        expect(source->CreateMaskBand(GMF_PER_DATASET) == CE_None, "Cannot mask an irregular fixture");
        write(source->GetRasterBand(1)->GetMaskBand(), mask.data(), GDT_Byte);
    }
    if (kind.alpha) {
        write(source->GetRasterBand(2), opacity.data(), GDT_Float32);
        source->GetRasterBand(2)->SetColorInterpretation(GCI_AlphaBand);
    }
    const auto path = fixture.path / (std::string("irregular-") + kind.name + ".tif");
    Dataset copy(manager->GetDriverByName("GTiff")->CreateCopy(path.c_str(), source.get(), false, nullptr, nullptr, nullptr),
                 GDALClose);
    expect(bool(copy), "Cannot save an irregular fixture");
    copy.reset();
    const auto& provider = reliefProviderInfo(kind.provider);
    return {{kind.id.zoom, kind.id.x, kind.id.y},
            {{kind.provider, {.path = path, .landOnly = provider.landOnly,
              .kind = provider.landOnly ? ReliefRasterKind::landDem : ReliefRasterKind::regional,
              .datum = VerticalDatum::egm2008(), .source = std::string(provider.name),
              .identity = rasterIdentity(path), .coverage = ReliefRasterCoverage::unchecked,
              .nativePreview = provider.landOnly ? ReliefNativePreview::none : ReliefNativePreview::combined}}},
            false};
}

// The export decodes whole rasters and samples a tile row by row. The viewer
// reads blocks and samples one point at a time. They must agree exactly.
void exportMatchesViewer(const FixtureDirectory& fixture) {
    const std::array kinds{
        IrregularRaster{.name = "geographic"},
        IrregularRaster{.name = "nodata", .noData = true},
        IrregularRaster{.name = "masked", .mask = true},
        IrregularRaster{.name = "alpha", .alpha = true},
        IrregularRaster{.name = "land", .provider = ReliefProvider::copernicus30, .noData = true},
        IrregularRaster{.name = "coarse-land", .provider = ReliefProvider::copernicus90},
        IrregularRaster{.name = "mercator", .epsg = 3857, .noData = true},
        IrregularRaster{.name = "nad83", .epsg = 4269, .noData = true},
        IrregularRaster{.name = "utm", .epsg = 32610, .noData = true},
        IrregularRaster{.name = "rotated", .noData = true, .rotation = 0.09},
        IrregularRaster{.name = "antimeridian", .noData = true, .id = {10, 0, 454}},
    };
    PackTerrainComposer composer;
    PackTerrainComposer forgetful(1); // Keeps no raster beyond its current users.
    std::vector<RegionalReliefInputs> inputs;
    for (const auto& kind : kinds) inputs.push_back(irregularFixture(fixture, kind));
    // Overlapping sources also exercise the blending between them.
    auto mixed = inputs.front();
    for (std::size_t i = 1; i < inputs.size(); ++i) {
        if (kinds[i].id == kinds.front().id) mixed.rasters.push_back(inputs[i].rasters.front());
    }
    inputs.push_back(std::move(mixed));
    // Last, so that a failure waits for the other checks before their inputs go.
    std::vector<std::future<int>> checks;
    for (const auto& item : inputs) {
        checks.push_back(std::async(std::launch::async, [&] {
            int changed{};
            for (int zoom = 8; zoom <= 13; ++zoom) {
                const auto shift = zoom - 10;
                const int count = shift > 0 ? 1 << shift : 1;
                for (int row = 0; row < count; ++row) {
                    for (int column = 0; column < count; ++column) {
                        HeightTile world;
                        world.id = shift > 0 ? TerrainTileId{zoom, (item.tile.x << shift) + column, (item.tile.y << shift) + row}
                                             : TerrainTileId{zoom, item.tile.x >> -shift, item.tile.y >> -shift};
                        world.provenance = {"GEBCO", "2026", "Approximate mean sea level", 450.0F};
                        for (std::size_t i = 0; i < world.elevations.size(); ++i) {
                            world.elevations[i] = static_cast<std::int16_t>(i % 3 ? -7 : 6);
                            world.classification[i] = i % 3 ? TerrainSurface::water : TerrainSurface::land;
                        }
                        const auto expected = composeRegionalTerrain(world, item);
                        for (auto* packs : {&composer, &forgetful}) {
                            bool complete{};
                            const auto packed = packs->compose(world, item, complete);
                            expect(complete && bool(packed) == bool(expected) && (!packed || *packed == *expected),
                                   "The export and the viewer sampled an irregular raster differently");
                        }
                        changed += bool(expected);
                    }
                }
            }
            return changed;
        }));
    }
    for (auto& check : checks) {
        expect(check.get() > 20, "An irregular raster did not contribute to its tiles");
    }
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
           joined->elevations[east] == -3200 && joined->elevations[edge] == -3200,
           "Matching crops did not cover the full lattice across the tile edge");

    const auto different = rasterFixture(world.id, fixture.path / "crm-other-east.tif", -1900, crm,
                                         RasterFootprint::east);
    mosaic.rasters.back() = different.rasters.front();
    const auto tapered = composeRegionalTerrain(world, mosaic);
    const auto transitioning = HeightTile::sampleIndex(15, 16);
    expect(tapered && tapered->elevations[west] == -3200 && tapered->elevations[east] == -1900 &&
           tapered->elevations[transitioning] > -3200 && tapered->elevations[transitioning] < -1900,
           "Disagreeing same-source crops were joined without a transition");

    const auto compatible = rasterFixture(world.id, fixture.path / "sparse-base-etopo.tif", -1800, {});
    mosaic.rasters.back() = compatible.rasters.front();
    const auto refined = composeRegionalTerrain(world, mosaic);
    expect(refined && refined->elevations[west] == -3200 && refined->elevations[east] == -1800 &&
           refined->classification == world.classification &&
           refined->provenance.source.find("NOAA Coastal Relief Models") != std::string::npos &&
           refined->provenance.source.find("NOAA ETOPO") != std::string::npos &&
           refined->provenance.datum == "EGM2008",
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
    expect(separate && separate->elevations[west] == -3200 && separate->elevations[east] == -1900 &&
           separate->provenance.datumStatus == TerrainDatumStatus::approximate,
           "Distinct datum domains were not attributed as approximate");

    const auto masked = rasterFixture(world.id, fixture.path / "crm-masked.tif", -3200, crm, RasterFootprint::masked);
    const auto valid = composeRegionalTerrain(world, masked);
    expect(valid && valid->elevations[west] < -1000 && valid->elevations[middle] == -1000 &&
           valid->elevations[HeightTile::sampleIndex(28, 16)] == -1000,
           "A no-data sample or an explicit invalid mask replaced valid worldwide terrain");

    const auto drying = HeightTile::sampleIndex(7, 16);
    world.elevations[drying] = 250;
    world.classification[drying] = TerrainSurface::drying;
    const auto coast = composeRegionalTerrain(world, primary);
    expect(coast && coast->classification[drying] == TerrainSurface::drying && coast->elevations[drying] == 250 &&
           coast->elevations[HeightTile::sampleIndex(12, 16)] == -3200,
           "Sparse merging lost an explicit drying sample or failed to refine water");

}

void sharedNativeGebcoBorders(const FixtureDirectory& fixture) {
    const SourceFixture gebco{ReliefProvider::gebco, VerticalDatum::regional("GEBCO:2026_NOMINAL_MSL"),
                              "GEBCO 2026 nominal mean sea level"};
    constexpr int last = HeightTile::intervals;
    RegionalTerrainInventory inventory({}, parseReliefProviders("gebco,noaa-crm"));
    std::vector<RegionalReliefInputs> acquisitions;
    const std::array ids{TerrainTileId{10, 68, 454}, TerrainTileId{10, 69, 454},
                         TerrainTileId{10, 68, 455}, TerrainTileId{10, 69, 455}};
    for (const auto id : ids) {
        const auto path = fixture.path / ("pattern-" + std::to_string(id.x) + "-" + std::to_string(id.y) + ".nc");
        acquisitions.push_back(rasterFixture(id, path, -3000, gebco, RasterFootprint::full, "m", true));
    }
    const auto changed = inventory.registerSources(acquisitions);
    expect(changed.size() == 16 && inventory.detailDomains().size() == ids.size(),
           "Regional inventory did not publish neighboring invalidation domains");
    expect(inventory.registerSources(acquisitions).empty() && inventory.registerSources({}).empty(),
           "Revisiting sources or leaving a viewport invalidated an unchanged inventory");
    const auto crop = [&](TerrainTileId id) {
        HeightTile world;
        world.id = id;
        world.elevations.fill(-700);
        world.classification.fill(TerrainSurface::water);
        world.provenance = {"GEBCO", "2026", "Approximate mean sea level", 29'000.0F};
        const auto result = composeRegionalTerrain(world, inventory.sources(id));
        if (!result) throw std::runtime_error("Regional source did not cover fixture " +
            std::to_string(id.zoom) + '/' + std::to_string(id.x) + '/' + std::to_string(id.y));
        return result;
    };
    const auto upperLeft = crop(ids[0]);
    expect(upperLeft->maximumError > 0, "Patterned regional crop lost its geometric error");
    const auto upperRight = crop(ids[1]);
    const auto lowerLeft = crop(ids[2]);
    const auto lowerRight = crop(ids[3]);
    for (int along = -1; along <= last + 1; ++along) {
        for (int offset = -1; offset <= 1; ++offset) {
            const auto east = upperLeft->elevations[HeightTile::sampleIndex(last + offset, along)];
            const auto west = upperRight->elevations[HeightTile::sampleIndex(offset, along)];
            const auto south = upperLeft->elevations[HeightTile::sampleIndex(along, last + offset)];
            const auto north = lowerLeft->elevations[HeightTile::sampleIndex(along, offset)];
            expect(east != HeightTile::noData && east == west && south != HeightTile::noData && south == north,
                   "Adjacent crops disagree on a shared edge or its normal halo");
        }
    }
    for (int dx = -1; dx <= 1; ++dx) {
        for (int dy = -1; dy <= 1; ++dy) {
            const auto i = HeightTile::sampleIndex(last + dx, last + dy);
            const auto j = HeightTile::sampleIndex(dx, dy);
            expect(upperLeft->elevations[i] == lowerRight->elevations[j] &&
                   upperLeft->classification[i] == lowerRight->classification[j],
                   "Four-way corner samples or material differ");
        }
    }
    const auto child = crop({11, ids[0].x * 2 + 1, ids[0].y * 2 + 1});
    for (int y = 0; y <= last; y += 2) {
        for (int x = 0; x <= last; x += 2) {
            expect(child->elevations[HeightTile::sampleIndex(x, y)] ==
                   upperLeft->elevations[HeightTile::sampleIndex(last / 2 + x / 2, last / 2 + y / 2)],
                   "Parent and child reconstructed a different elevation at the same position");
        }
    }
    const auto fine = rasterFixture(child->id, fixture.path / "fine-crm.tif", -4444,
                                    {ReliefProvider::noaaCrm});
    expect(!inventory.registerSources(std::span(&fine, 1)).empty(), "Finer source was not registered incrementally");
    const auto retained = inventory.sources(child->id);
    const auto repeated = inventory.sources(child->id);
    expect(!retained.rasters.empty() && !repeated.rasters.empty() &&
           &retained.rasters.front().raster() == &repeated.rasters.front().raster(),
           "Inventory snapshots copied the raster path and metadata");
    const auto refined = crop(child->id);
    expect(refined->elevations[HeightTile::sampleIndex(16, 16)] == -4444 &&
           inventory.sources(child->id).rasters.size() >= 2 && inventory.detailDomains().size() == ids.size() + 1,
           "An overlapping fine source eliminated its regional ancestors");
    expect(crop(ids[3])->elevations[HeightTile::sampleIndex(16, 16)] ==
           lowerRight->elevations[HeightTile::sampleIndex(16, 16)], "A regional insertion changed distant elevation");

    const SourceFixture crm{ReliefProvider::noaaCrm};
    const auto seamWest = rasterFixture({10, 1023, 454}, fixture.path / "seam-west.tif", -4400, crm);
    const auto seamEast = rasterFixture({10, 0, 454}, fixture.path / "seam-east.tif", -4400, crm);
    const std::array seam{seamWest, seamEast};
    expect(!inventory.registerSources(seam).empty(), "Antimeridian sources were not registered");
    HeightTile world;
    world.elevations.fill(-1200);
    world.classification.fill(TerrainSurface::water);
    world.id = {10, 1023, 454};
    const auto west = composeRegionalTerrain(world, inventory.sources(world.id));
    world.id.x = 0;
    const auto east = composeRegionalTerrain(world, inventory.sources(world.id));
    expect(west && east, "Antimeridian source was not indexed");
    for (int x = -1; x <= 1; ++x) {
        expect(west->elevations[HeightTile::sampleIndex(last + x, 16)] == -4400 &&
               west->elevations[HeightTile::sampleIndex(last + x, 16)] == east->elevations[HeightTile::sampleIndex(x, 16)],
               "Antimeridian edge and normal halo did not reconstruct the same world surface");
    }
}

void mixedProviderSharedEdge(const FixtureDirectory& fixture) {
    const TerrainTileId leftId{10, 100, 40};
    const TerrainTileId rightId{10, 101, 40};
    const SourceFixture crm{ReliefProvider::noaaCrm};
    const auto left = rasterFixture(leftId, fixture.path / "polar-etopo.tif", -2100, {});
    const auto right = rasterFixture(rightId, fixture.path / "polar-crm.tif", -3300, crm);
    const std::array sources{left, right};
    RegionalTerrainInventory inventory({}, parseReliefProviders("etopo,noaa-crm"));
    expect(!inventory.registerSources(sources).empty(), "Cannot index mixed polar latitude sources");

    HeightTile world;
    world.elevations.fill(-1100);
    world.classification.fill(TerrainSurface::water);
    world.id = leftId;
    const auto west = composeRegionalTerrain(world, inventory.sources(leftId));
    world.id = rightId;
    const auto east = composeRegionalTerrain(world, inventory.sources(rightId));
    expect(west && east, "Mixed provider polar edge failed to normalize");
    constexpr auto last = HeightTile::intervals;
    for (int y = 0; y <= last; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const auto a = HeightTile::sampleIndex(last + x, y);
            const auto b = HeightTile::sampleIndex(x, y);
            expect(west->elevations[a] == east->elevations[b] && west->elevations[a] < -1100 &&
                   west->classification[a] == east->classification[b],
                   "Mixed compatible providers reconstructed a different edge or normal at high latitude");
        }
    }
}

void mixedResolutionSparseCorner(const FixtureDirectory& fixture) {
    const TerrainTileId parent{9, 68, 194};
    const TerrainTileId northwest{10, parent.x * 2, parent.y * 2};
    const TerrainTileId northeast{10, northwest.x + 1, northwest.y};
    const TerrainTileId southwest{10, northwest.x, northwest.y + 1};
    const TerrainTileId southeast{10, northeast.x, southwest.y};
    const SourceFixture gebco{ReliefProvider::gebco, VerticalDatum::regional("GEBCO:2026_NOMINAL_MSL"),
                              "GEBCO 2026 nominal mean sea level"};
    const SourceFixture crm{ReliefProvider::noaaCrm};
    const std::array sources{
        rasterFixture(parent, fixture.path / "corner-etopo.tif", -1800, {}),
        rasterFixture(northeast, fixture.path / "corner-gebco.nc", -2400, gebco),
        rasterFixture(northwest, fixture.path / "corner-crm.tif", -3200, crm, RasterFootprint::masked),
    };
    RegionalTerrainInventory inventory({}, parseReliefProviders("gebco,etopo,noaa-crm"));
    expect(!inventory.registerSources(sources).empty(), "Cannot index overlapping mixed-resolution sources");

    const auto tile = [&](TerrainTileId id) {
        HeightTile world;
        world.id = id;
        world.elevations.fill(-900);
        world.classification.fill(TerrainSurface::water);
        world.provenance = {"GEBCO", "2026", "Approximate mean sea level", 29'000.0F};
        const auto result = composeRegionalTerrain(world, inventory.sources(id));
        expect(bool(result), "Overlapping sources failed to compose");
        return result;
    };
    const auto nw = tile(northwest);
    const auto ne = tile(northeast);
    const auto sw = tile(southwest);
    const auto se = tile(southeast);
    expect(nw->elevations[HeightTile::sampleIndex(8, 16)] == -3200 &&
           nw->elevations[HeightTile::sampleIndex(16, 16)] == -1800 &&
           ne->elevations[HeightTile::sampleIndex(16, 16)] == -2400 &&
           se->elevations[HeightTile::sampleIndex(16, 16)] == -1800,
           "The finer donors did not refine independently or the NoData hole did not use the coarse source");

    const auto sameSample = [](const HeightTile& a, int ax, int ay, const HeightTile& b, int bx, int by) {
        const auto i = HeightTile::sampleIndex(ax, ay);
        const auto j = HeightTile::sampleIndex(bx, by);
        expect(a.elevations[i] == b.elevations[j] && a.elevations[i] >= -3200 && a.elevations[i] <= -1800 &&
               a.classification[i] == TerrainSurface::water && a.classification[i] == b.classification[j],
               "Mixed-resolution donors changed a shared sample or normal halo");
    };
    constexpr auto edge = HeightTile::intervals;
    for (int along = -1; along <= edge + 1; ++along) {
        for (int offset = -1; offset <= 1; ++offset) {
            sameSample(*nw, edge + offset, along, *ne, offset, along);
            sameSample(*sw, edge + offset, along, *se, offset, along);
            sameSample(*nw, along, edge + offset, *sw, along, offset);
            sameSample(*ne, along, edge + offset, *se, along, offset);
        }
    }
}

void persistentRegionalInventory(const FixtureDirectory& fixture) {
    const auto cache = fixture.path / "inventory";
    fs::create_directories(cache);
    const auto selection = parseReliefProviders("etopo,noaa-crm");
    const SourceFixture etopo;
    const SourceFixture crm{ReliefProvider::noaaCrm};
    const auto path = cache / "etopo.tif";
    auto coarse = rasterFixture(etopo.id, path, -1500, etopo);
    const TerrainTileId child{etopo.id.zoom + 1, etopo.id.x * 2, etopo.id.y * 2};
    const auto fine = rasterFixture(child, cache / "crm.tif", -3400, crm);
    RegionalTerrainInventory writer(cache, selection);
    const std::array acquired{coarse, fine};
    expect(!writer.registerSources(acquired).empty() && writer.refresh().empty(), "Cannot persist raw source metadata");
    RegionalTerrainInventory reader(cache, selection);
    const auto restored = reader.refresh();
    expect(!restored.empty() && reader.sources(child).rasters.size() == 2,
           "A reopened inventory lost an overlapping source generation");

    // A worldwide edge beside a regional crop can depend on its normal
    // halo even when neither the camera nor the child center is inside it.
    const TerrainTileId neighbor{etopo.id.zoom, etopo.id.x - 1, etopo.id.y};
    const TerrainTileId remote{etopo.id.zoom, etopo.id.x - 2, etopo.id.y};
    expect(reader.mayContribute(neighbor) && !reader.sources(neighbor).rasters.empty() &&
           std::ranges::find(restored, neighbor) != restored.end(),
           "A newly installed halo donor was invisible to certificate invalidation");
    expect(!reader.mayContribute(remote) && reader.sources(remote).rasters.empty(),
           "A distant crop disabled unrelated worldwide certificates");

    RegionalTerrainInventory disabled(cache, parseReliefProviders("noaa-crm"));
    expect(!disabled.refresh().empty() && disabled.sources(child).rasters.size() == 1,
           "A disabled provider remained eligible through the persistent inventory");
    expect(reader.refresh().empty(), "An unchanged source catalog reported a new generation");
    // Leave the unrelated preview field at its default while advancing the
    // persisted revision through multiple independent database connections.
    coarse = rasterFixture(etopo.id, path, -1650, etopo);
    expect(!writer.registerSources(std::span(&coarse, 1)).empty() && writer.refresh().empty() &&
           !reader.refresh().empty(), "The first replacement was skipped");
    coarse = rasterFixture(etopo.id, path, -1800, etopo);
    expect(!writer.registerSources(std::span(&coarse, 1)).empty() && writer.refresh().empty() &&
           !reader.refresh().empty(), "A separately opened source inventory did not refresh a replacement");
    const auto revised = reader.sources(child);
    expect(std::ranges::any_of(revised.rasters, [&](const auto& source) {
        return source.raster().identity == coarse.rasters.front().raster().identity;
    }) && reader.refresh().empty(), "A refreshed source inventory published an obsolete generation");

    // A viewer tries again later. An export has to wait, or its pack would
    // silently lack the source.
    sqlite3* connection{};
    const auto catalog = cache / "relief-v1" / "source-catalog.sqlite3";
    expect(sqlite3_open(catalog.string().c_str(), &connection) == SQLITE_OK, "Cannot open the source catalog");
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> other(connection, sqlite3_close);
    expect(sqlite3_exec(other.get(), "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK, "Cannot hold the catalog");
    coarse = rasterFixture(etopo.id, path, -1900, etopo);
    expect(!writer.registerSources(std::span(&coarse, 1)).empty() && writer.refresh().empty() &&
           reader.refresh().empty(), "A held source catalog accepted a registration");
    auto release = std::async(std::launch::async, [&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        return sqlite3_exec(other.get(), "COMMIT", nullptr, nullptr, nullptr);
    });
    writer.save();
    expect(release.get() == SQLITE_OK && !reader.refresh().empty(), "An export did not wait for the source catalog");
}

void parallelRegionalExports(const FixtureDirectory& fixture) {
    const SourceFixture etopo;
    const auto selection = parseReliefProviders("etopo");
    const auto cache = fixture.path / "exports";
    fs::create_directories(cache);
    std::vector<RegionalReliefInputs> sources;
    for (int i = 0; i < 8; ++i) {
        const TerrainTileId tile{etopo.id.zoom, etopo.id.x + 3 * i, etopo.id.y};
        sources.push_back(rasterFixture(tile, cache / (std::to_string(i) + ".tif"), -1500, etopo));
    }
    for (int round = 0; round < 20; ++round) {
        // Creating the catalog together is the case that SQLite can refuse.
        fs::remove_all(cache / "relief-v1");
        std::latch start(std::ssize(sources));
        std::vector<std::future<void>> tasks;
        for (const auto& source : sources) {
            tasks.push_back(std::async(std::launch::async, [&] {
                RegionalTerrainInventory inventory(cache, selection);
                (void)inventory.registerSources(std::span(&source, 1));
                start.arrive_and_wait();
                inventory.save();
            }));
        }
        for (auto& task : tasks) task.get();
        RegionalTerrainInventory reader(cache, selection);
        (void)reader.refresh();
        for (const auto& source : sources) {
            const auto& tile = source.tile;
            expect(reader.sources({tile.zoom, tile.x, tile.y}).rasters.size() == 1, "Parallel exports lost a registered source");
        }
    }
    const auto blocked = fixture.path / "blocked";
    fs::create_directories(blocked);
    std::ofstream(blocked / "relief-v1") << "not a directory";
    const auto source = rasterFixture(etopo.id, blocked / "0.tif", -1500, etopo);
    RegionalTerrainInventory inventory(blocked, selection);
    (void)inventory.registerSources(std::span(&source, 1));
    bool failed{};
    try { inventory.save(); }
    catch (const std::runtime_error&) { failed = true; }
    expect(failed, "An export ignored an unusable source catalog");
}

void copernicusRefinesLandIndependently(const FixtureDirectory& fixture) {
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
    expect(regionalTerrainRaster(fine) && regionalTerrainGeneration(world, fine) &&
           !composeRegionalTerrain(world, fine), "A land-only source changed confirmed marine elevation");

    const auto base = composeRegionalTerrain(world, primary);
    expect(base && base->landRefinement == TerrainLandRefinement::none, "GEBCO-only fixture did not compose");
    auto ordered = primary;
    ordered.rasters.push_back(coarse.rasters.front());
    ordered.rasters.push_back(fine.rasters.front());
    expect(regionalTerrainGeneration(world, primary) != regionalTerrainGeneration(world, ordered),
           "A refinement did not invalidate the regional tile");
    const auto refined = composeRegionalTerrain(world, ordered);
    expect(refined && refined->landRefinement == TerrainLandRefinement::copernicus30 &&
           refined->classification == base->classification && refined->provenance != base->provenance,
           "GLO-30 priority, classification, or provenance is incorrect");

    constexpr auto interior = HeightTile::sampleIndex(24, 16);
    const auto owner = refined->sampleSource(interior);
    expect(refined->elevations[interior] == 800 && owner < refined->contributions.size() &&
           refined->contributions[owner].source == reliefProviderInfo(ReliefProvider::copernicus30).name,
           "GLO-30 did not refine and attribute the observed land");
    for (std::size_t i = 0; i < base->classification.size(); ++i) {
        if (base->classification[i] != TerrainSurface::land) {
            expect(refined->elevations[i] == base->elevations[i], "Copernicus changed a bathymetric sample");
        }
    }

    RegionalTerrainStore store(fixture.path / "copernicus-cache", {});
    const auto cold = store.load(world, ordered, {});
    const auto warm = store.load(world, ordered, {});
    expect(cold.tile && cold.persisted && !cold.cached && warm.tile && warm.cached && *warm.tile == *refined,
           "The cached GLO-30 refinement changed on reload");
    for (const auto* unavailable : {&noLand, &unreadable}) {
        ordered.rasters.back() = unavailable->rasters.front();
        const auto fallback = store.load(world, ordered, {});
        expect(fallback.tile && !fallback.cached && fallback.tile->landRefinement == TerrainLandRefinement::copernicus90 &&
               fallback.tile->elevations[interior] == 600, "An unusable GLO-30 source blocked GLO-90");
    }
    ordered = fine;
    ordered.charted = true;
    world.elevations.fill(200);
    world.classification.fill(TerrainSurface::land);
    const auto independent = composeRegionalTerrain(world, ordered);
    expect(independent && independent->elevations[interior] == 800 &&
           independent->landRefinement == TerrainLandRefinement::copernicus30,
           "Land refinement depended on a GEBCO crop or absence of chart coverage");
}

void testInlandWater() {
    auto base = std::make_shared<HeightTile>();
    base->id = fixtureTile(-73.756, 42.64);
    base->elevations.fill(14);
    base->classification.fill(TerrainSurface::land);
    base->classification[HeightTile::sampleIndex(15, 10)] = TerrainSurface::drying;
    base->elevations[HeightTile::sampleIndex(16, 10)] = HeightTile::noData;
    const auto original = *base;
    auto atlas = std::make_shared<SymbolAtlas>();
    atlas->surfaces[8] = SymbolAtlas::Surface::water;
    atlas->surfaces[9] = SymbolAtlas::Surface::land;
    atlas->surfaces[10] = SymbolAtlas::Surface::drying;
    const auto bounds = terrainTileBounds(base->id);
    const auto step = static_cast<float>((bounds.east - bounds.west) / HeightTile::intervals);
    const auto rectangle = [&](int token, int left, int top, int right, int bottom) {
        auto cell = std::make_shared<Chart>();
        cell->atlas = atlas;
        auto& batch = cell->tiles.emplace_back();
        batch.origin = {bounds.west, bounds.north};
        for (const auto [x, y] : std::array{Point{0, 0}, Point{1, 0}, Point{0, 1},
                                            Point{1, 1}, Point{1, 0}, Point{0, 1}}) {
            const auto dx = static_cast<float>(left + x * (right - left)) * step;
            const auto dy = -static_cast<float>(top + y * (bottom - top)) * step;
            batch.vertices.push_back({dx, dy, 0, 0, paletteToken(token)});
            batch.bounds.include({batch.origin.x + dx, batch.origin.y + dy});
        }
        batch.markRelief(ReliefKind::area, 0);
        cell->bounds = batch.bounds;
        return ChartSurface::Owner(cell);
    };
    const std::array cells{rectangle(8, 10, -3, 22, 36), rectangle(9, 13, 13, 18, 19),
                           rectangle(10, 11, 22, 19, 26)};
    const ChartSurface surface(cells);
    const auto result = surface.apply(base);
    const auto material = [&](int x, int y) { return result->classification[HeightTile::sampleIndex(x, y)]; };
    expect(result != base && *base == original && base->elevations == result->elevations &&
               result->provenance == base->provenance,
           "The water mask must leave source elevations, datum and cached tiles intact");
    expect(material(14, 8) == TerrainSurface::water && material(20, 30) == TerrainSurface::water &&
               material(12, 0) == TerrainSurface::water && material(18, 33) == TerrainSurface::water,
           "Above-sea-level chart water must cover both triangle windings and the sample halo");
    expect(material(4, 8) == TerrainSurface::land && material(16, 16) == TerrainSurface::land &&
               material(14, 24) == TerrainSurface::land && material(15, 10) == TerrainSurface::drying &&
               material(16, 10) == TerrainSurface::land,
           "Water evidence crossed land, island, drying or missing observations");
    auto neighbour = std::make_shared<HeightTile>(*base);
    ++neighbour->id.y;
    const auto adjacent = surface.apply(neighbour);
    for (int x = 0; x <= HeightTile::intervals; ++x) {
        expect(material(x, 32) == adjacent->classification[HeightTile::sampleIndex(x, 0)],
               "The river classification differs at a shared CDLOD edge");
    }
    const ChartSurface empty;
    auto far = base->id;
    far.x += 3;
    expect(empty.apply(base) == base && surface.differs(empty, base->id) &&
               !surface.differs(empty, far) && !surface.differs(ChartSurface(cells), base->id),
           "Chart replacement must only invalidate affected terrain");
    std::stop_source cancelled;
    cancelled.request_stop();
    expect(!surface.apply(base, cancelled.get_token()), "Cancelled water classification continued");
}

} // namespace

int main() {
    try {
        testInlandWater();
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
        exportMatchesViewer(fixture);
        sharedNativeGebcoBorders(fixture);
        mixedProviderSharedEdge(fixture);
        mixedResolutionSparseCorner(fixture);
        persistentRegionalInventory(fixture);
        parallelRegionalExports(fixture);
        sparseRegionalSources(fixture);
        copernicusRefinesLandIndependently(fixture);
        testBackgroundRelief(fixture);
        testVisibleAcquisitionMemoryRetry(fixture);
        testOfflineAcquisitionAndPreparation(fixture);
        std::cout << "Regional source composition, attribution, and shared terrain sampling passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
