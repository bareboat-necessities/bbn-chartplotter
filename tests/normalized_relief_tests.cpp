/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/dataset_generation.hpp"
#include "charts/feature_store.hpp"
#include "charts/inventory_store.hpp"
#include "relief/enc_relief.hpp"
#include "relief/relief_loader.hpp"
#include "relief/relief_profile.hpp"
#include "relief_fixtures.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "terrain/terrain.hpp"
#include "util/cache_file.hpp"

#include <gdal_priv.h>
#include <ogrsf_frmts.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <sys/resource.h>

namespace {

using namespace chart;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class Workspace {
public:
    Workspace() {
        auto name = (fs::temp_directory_path() / "normalized-relief-XXXXXX").string();
        if (!mkdtemp(name.data())) throw std::runtime_error("Cannot create normalized relief test workspace");
        path = name;
    }
    ~Workspace() { std::error_code ignored; fs::remove_all(path, ignored); }
    fs::path path;
};

ChartFeature feature(std::string type, std::string id, const char* wkt, std::vector<FeatureAttribute> attributes = {}) {
    OGRGeometry* raw{};
    require(OGRGeometryFactory::createFromWkt(wkt, nullptr, &raw) == OGRERR_NONE, "bad fixture WKT");
    const OGRGeometryUniquePtr shape(raw);
    ChartFeature feature;
    feature.type = type;
    feature.sourceType = std::move(type);
    feature.sourceId = std::move(id);
    feature.attributes = attributes;
    feature.sourceAttributes = std::move(attributes);
    OGREnvelope bounds;
    shape->getEnvelope(&bounds);
    feature.bounds = FeatureBounds{bounds.MinX, bounds.MinY, bounds.MaxX, bounds.MaxY};
    feature.geometry.resize(shape->WkbSize());
    require(shape->exportToWkb(wkbNDR, feature.geometry.data(), wkbVariantIso) == OGRERR_NONE, "bad fixture WKB");
    return feature;
}

void testOccludedSoundings(const fs::path& path) {
    const auto coverage = feature("DEPARE", "water", "POLYGON ((0 0,200 0,200 200,0 200,0 0))").geometry;
    const auto island = feature("LNDARE", "barrier", "POLYGON ((103 60,106 60,106 140,103 140,103 60))").geometry;
    const std::array areas{harbor::ChartedWaterArea{coverage, 0, 10, false}};
    std::vector<harbor::ChartedWaterSample> samples;
    // The nearest eight soundings to (100,100) are behind a narrow island.
    // The ninth is visible. At (104,100) the island itself must stay empty.
    for (int i = 0; i < 8; ++i) samples.push_back({110.0 + i, 100, 9, true});
    samples.push_back({70, 100, 7, true});
    require(harbor::writeChartedWaterRaster(path, 2.0, coverage, island, {}, areas, samples),
            "could not prepare the depth visibility fixture");
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> raster(
        static_cast<GDALDataset*>(GDALOpen(path.c_str(), GA_ReadOnly)), &GDALClose);
    float depths[3]{};
    require(raster && raster->GetRasterBand(1)->RasterIO(GF_Read, 50, 50, 3, 1, depths, 3, 1,
            GDT_Float32, 0, 0, nullptr) == CE_None, "could not read the depth visibility fixture");
    require(depths[0] == -7.0F, "an occluded sounding hid the nearest eligible depth");
    require(depths[2] == raster->GetRasterBand(1)->GetNoDataValue(), "an island acquired a charted water depth");
}

void testRasterScanlines(const fs::path& directory) {
    const auto coverage = feature("DEPARE", "water", "POLYGON ((0 0,200 0,200 200,0 200,0 0))").geometry;
    const std::array areas{harbor::ChartedWaterArea{coverage, 2, 8, false}};
    const auto chart = [&](const fs::path& path, bool dense) {
        OGRLinearRing ring;
        // With 2 m spacing the center scanlines bracket this subpixel shoreline.
        // Its top edge sits exactly on a scanline. Both versions must burn identically.
        ring.addPoint(10, 57);
        if (dense) {
            for (int i = 1; i < 800; ++i) ring.addPoint(10.0 + 0.2 * i, 57.0 + 0.45 * std::sin(i));
        }
        ring.addPoint(170, 57);
        ring.addPoint(170, 100);
        ring.addPoint(10, 100);
        ring.closeRings();
        OGRPolygon island;
        island.addRing(&ring);
        std::vector<std::uint8_t> geometry(island.WkbSize());
        require(static_cast<const OGRGeometry&>(island).exportToWkb(wkbNDR, geometry.data(), wkbVariantIso) == OGRERR_NONE, "bad test island");
        require(harbor::writeChartedWaterRaster(path, 2, coverage, geometry, {}, areas, {}), "scanline raster failed");
        return readWholeFile(path, 1U << 20);
    };
    require(chart(directory / "dense.tif", true) == chart(directory / "sparse.tif", false),
            "subpixel shoreline vertices changed the depth grid");
}

ChartDataset fixture(EncStandard standard, double leastDepth = 2.0) {
    ChartDataset dataset;
    dataset.metadata.standard = standard;
    dataset.metadata.cell = "TEST";
    dataset.metadata.edition = "1";
    dataset.metadata.update = "0";
    dataset.metadata.horizontalCrs = "EPSG:4326";
    dataset.metadata.depthDatum = "12";
    dataset.metadata.elevationDatum = "16";
    dataset.metadata.depthUnits = dataset.metadata.elevationUnits = "m";
    dataset.metadata.compilationScale = 20000;

    const bool normalized = standard == EncStandard::s101;
    const auto add = [&](const char* s57, const char* s101, const char* id, const char* wkt,
                         std::vector<FeatureAttribute> attributes = {}) {
        dataset.features.push_back(feature(normalized ? s101 : s57, id, wkt, std::move(attributes)));
    };
    constexpr auto coverage = "POLYGON ((-.003 -.003, .003 -.003, .003 .003, -.003 .003, -.003 -.003))";
    if (normalized) {
        add("M_COVR", "DataCoverage", "cover", "POLYGON ((-.003 -.003,.003 -.003,.003 .003,-.003 .003,-.003 -.003),"
            "(.0011 .0011,.0011 .0017,.0017 .0017,.0017 .0011,.0011 .0011))");
        add("M_SDAT", "SoundingDatum", "depth-datum", coverage, {{"verticalDatum", std::int64_t{12}}});
        add("M_VDAT", "VerticalDatumOfData", "height-datum", coverage, {{"verticalDatum", std::int64_t{16}}});
    } else {
        add("M_COVR", "DataCoverage", "cover", coverage, {{"CATCOV", std::int64_t{1}}});
        add("M_COVR", "NoDataArea", "hole", "POLYGON ((.0011 .0011,.0017 .0011,.0017 .0017,.0011 .0017,.0011 .0011))",
            {{"CATCOV", std::int64_t{2}}});
    }
    add("LNDARE", "LandArea", "land", "POLYGON ((-.003 -.003,0 -.003,0 .003,-.003 .003,-.003 -.003))");
    add("COALNE", "Coastline", "coast", "LINESTRING (0 -.003,0 .003)");
    add("DEPARE", "DepthArea", "depth-area", "POLYGON ((0 -.003,.003 -.003,.003 .003,0 .003,0 -.003))",
        {{normalized ? "depthRangeMinimumValue" : "DRVAL1", -1.0},
         {normalized ? "depthRangeMaximumValue" : "DRVAL2", 10.0}});
    add("DEPCNT", "DepthContour", "contour", "LINESTRING (.0008 -.003,.0008 .003)",
        {{normalized ? "valueOfDepthContour" : "VALDCO", 4.0}});
    add("LNDELV", "ElevationContour", "height-contour", "LINESTRING (-.0016 -.003,-.0016 .003)",
        {{normalized ? "elevation" : "ELEVAT", 7.0}});
    add("SOUNDG", "Sounding", "spots", "MULTIPOINT Z ((.002 -.001 8),(.0003 .001 -.5),(.0013 .0013 99),(.0035 .001 101))",
        normalized ? std::vector<FeatureAttribute>{{"sourceVerticalCrs", std::string("MLLW")}} :
                     std::vector<FeatureAttribute>{});
    add("UWTROC", "UnderwaterAwashRock", "least", "POINT (.002 -.0005)",
        {{normalized ? "valueOfSounding" : "VALSOU", leastDepth},
         {normalized ? "qualityOfVerticalMeasurement" : "QUASOU", std::int64_t{6}}});
    add("WRECKS", "Wreck", "swept", "POINT (.002 .001)",
        {{normalized ? "valueOfSounding" : "VALSOU", 1.0},
         {normalized ? "qualityOfVerticalMeasurement" : "QUASOU", std::int64_t{7}}});
    add("OBSTRN", "Obstruction", "unknown", "POINT (.002 .002)");
    add("LNDELV", "LandElevation", "natural", "POINT (-.001 0)", {{normalized ? "elevation" : "ELEVAT", 6.0}});
    add("BUISGL", "Building", "building", "POINT (-.002 0)", {{normalized ? "elevation" : "ELEVAT", 81.0}});
    for (unsigned i = 0; i < 48; ++i) {
        add("SOUNDG", "Sounding", ("far-" + std::to_string(i)).data(), "POINT Z (50 20 5000)");
    }
    return dataset;
}

Bounds partition() {
    const auto sw = mercator(-.002, -.002);
    const auto ne = mercator(.0025, .002);
    return {sw.x, sw.y, ne.x, ne.y};
}

struct InstalledFixture {
    fs::path cache;
    fs::path database;
    DatasetVersionRef version;

    InstalledFixture(fs::path path, EncStandard standard)
        : cache(std::move(path)), database(cache / "features.sqlite"),
          version{(cache / "absent-original.000").string(), {}, std::string(64, 'a')} {
        fs::create_directories(cache);
        install(standard, version, 2.0);
    }

    void install(EncStandard standard, const DatasetVersionRef& reference, double leastDepth) const {
        install(reference, fixture(standard, leastDepth));
    }

    void install(const DatasetVersionRef& reference, const ChartDataset& dataset) const {
        InventoryStore inventory(cache / "chart-inventory.sqlite");
        FeatureStore writer(database);
        writer.bindInventory(cache / "chart-inventory.sqlite");
        writer.stage(reference, dataset);
        InventoryRevision revision;
        revision.identity = revision.cell.cell = dataset.metadata.cell;
        revision.cell.source = reference.source;
        revision.cell.member = reference.member;
        revision.cell.fingerprint = reference.fingerprint;
        revision.status = InventoryStatus::prepared;
        revision.generationManifest = "fixture.manifest";
        const auto current = inventory.active("installed", revision.identity, false);
        require(inventory.activateGeneration(revision, current ? current->publication : 0), "could not activate fixture");
    }

    std::shared_ptr<const DatasetGeneration> pin(const DatasetVersionRef& reference) const {
        return std::make_shared<DatasetGeneration>(cache, reference, database);
    }
};

bool containsControl(const EncReliefData& data, Point position, double height, ReliefControlKind kind) {
    return std::ranges::any_of(data.observations().controls, [&](const ReliefControl& control) {
        return std::abs(control.position.x - position.x) < 1e-5 && std::abs(control.position.y - position.y) < 1e-5 &&
               std::abs(control.elevation - height) < 1e-6 && control.kind == kind;
    });
}

void testRecords(const EncReliefData& data) {
    const auto& observations = data.observations();
    require(!observations.coverageWkb.empty() && !observations.landWkb.empty() && !observations.waterWkb.empty() &&
            !observations.shorelines.empty(), "missing normalized material or coastline");
    require(data.datums.soundings.front() == VerticalDatum::mllw(), "wrong sounding reference");
    require(!data.rasters.empty() && fs::is_regular_file(data.rasters.front().path), "missing charted depth raster");
    require(containsControl(data, mercator(.002, -.001), -8, ReliefControlKind::depth), "sounding Z was lost");
    require(containsControl(data, mercator(.0003, .001), .5, ReliefControlKind::depth), "drying Z lost its sign");
    require(containsControl(data, mercator(.002, -.0005), -2, ReliefControlKind::depthLimit), "least depth was lost");
    require(containsControl(data, mercator(-.001, 0), 6, ReliefControlKind::landElevation), "natural height was lost");
    const auto depthContour = std::ranges::find_if(observations.controls, [](const auto& control) {
        return control.kind == ReliefControlKind::depth && control.elevation == -4;
    });
    const auto heightContour = std::ranges::find_if(observations.controls, [](const auto& control) {
        return control.kind == ReliefControlKind::landElevation && control.elevation == 7;
    });
    require(depthContour != observations.controls.end() && heightContour != observations.controls.end(), "missing contour samples");
    const auto firstContour = std::min(depthContour, heightContour);
    const std::span discrete(observations.controls.begin(), firstContour);
    require(std::ranges::any_of(discrete, [](const auto& control) { return control.elevation == -8; }) &&
            std::ranges::any_of(discrete, [](const auto& control) { return control.kind == ReliefControlKind::depthLimit; }) &&
            std::ranges::any_of(discrete, [](const auto& control) {
                return control.kind == ReliefControlKind::landElevation && control.elevation == 6;
            }), "source-ordered contour samples preceded discrete soundings, hazards or spot heights");
    require(std::ranges::none_of(observations.controls, [](const auto& control) {
        return control.elevation == -99 || control.elevation == -101 || control.elevation == -5000 ||
               control.elevation == -1 || control.elevation == 81;
    }), "out-of-coverage, no-data, clearance, or building elevation became terrain");
}

void testSmallSpatialQuery(const fs::path& database) {
    ChartDataset dataset;
    dataset.metadata.cell = "SPATIAL";
    dataset.features.push_back(feature("COALNE", "wrapped", "LINESTRING (178 10,-178 10)"));
    dataset.features.push_back(feature("COALNE", "nearby", "POINT (179.75 10)"));
    for (unsigned i = 0; i < 300; ++i) {
        dataset.features.push_back(feature("COALNE", std::to_string(i), "POINT (-71 42)"));
    }
    const DatasetVersionRef version{"spatial.000", {}, std::string(64, 'f')};
    const auto inventoryPath = database.parent_path() / "small-spatial-inventory.sqlite";
    InventoryStore inventory(inventoryPath);
    FeatureStore store(database);
    store.bindInventory(inventoryPath);
    store.stage(version, dataset);
    const auto hits = [&](FeatureQueryExtent extent) {
        std::vector<std::string> ids;
        const std::array types{std::string_view{"COALNE"}};
        require(store.visitVersionSpatialRecords(version, extent, types,
            [&](std::size_t, const ChartFeature& record) { ids.push_back(record.sourceId); }),
            "spatial candidate selection was incomplete");
        return ids;
    };
    // The wrapped line's stored envelope misses this tile. Keeping it as a
    // candidate must also leave an ordinary query near Greenwich empty.
    require(hits({179.5, 9, 179.9, 11}) == std::vector<std::string>{"wrapped", "nearby"},
            "R-tree selection missed a wrapped line or lost source order");
    require(hits({-.1, 9, .1, 11}).empty(), "a wrapped envelope became a Greenwich intersection");
    require(hits({-72, 41, -70, 43}).size() == 300, "dense version selection lost records");
}

void testCacheAndVersions(const fs::path& path, EncStandard standard, bool benchmark) {
    const InstalledFixture fixture(path, standard);
    auto resources = std::make_shared<ResourceManager>(ResourceBudgets{
        .cpuBytes = 48U << 20, .temporaryBytes = 16U << 20});
    const auto pin = fixture.pin(fixture.version);
    relief_profile::reset();
    const auto coldStart = Clock::now();
    const auto cold = prepareEncRelief(path, "TEST", pin, partition(), {}, resources);
    require(cold && cold->generation == pin, "terrain did not retain its generation lease");
    testRecords(*cold);
    const auto coldTime = Clock::now() - coldStart;
    require(!fs::exists(fixture.version.source), "test accidentally provided a reopenable ENC source");

    auto next = fixture.version;
    next.fingerprint.assign(64, 'b');
    fixture.install(standard, next, 3.0);
    const auto replacement = prepareEncRelief(path, "TEST", fixture.pin(next), partition(), {}, resources);
    require(replacement && replacement->cacheKey != cold->cacheKey &&
            containsControl(*replacement, mercator(.002, -.0005), -3, ReliefControlKind::depthLimit),
            "a new chart generation reused retired observations");
    auto uncached = partition();
    uncached.west += 1.0;
    const auto retired = prepareEncRelief(path, "TEST", pin, uncached, {}, resources);
    require(retired && retired->cacheKey != cold->cacheKey &&
            containsControl(*retired, mercator(.002, -.0005), -2, ReliefControlKind::depthLimit),
            "cold preparation followed the active head instead of its pinned generation");

    // The prepared partition is usable offline even before opening SQLite.
    fs::rename(fixture.database, fixture.database.string() + ".held");
    const auto warmStart = Clock::now();
    const auto warm = prepareEncRelief(path, "TEST", pin, partition(), {}, resources);
    require(warm && warm->cacheKey == cold->cacheKey, "offline reopening needed the source database");
    testRecords(*warm);
    const auto warmTime = Clock::now() - warmStart;
    fs::rename(fixture.database.string() + ".held", fixture.database);
    const auto measured = resources->snapshot();
    require(measured.peakTemporaryBytes > 0 && measured.peakTemporaryBytes < measured.budget.temporaryBytes,
            "partition preparation did not account for bounded working memory");

    std::stop_source cancel;
    FeatureStore reader(fixture.database, FeatureStore::Mode::readOnly);
    unsigned visited = 0;
    bool cancelled = false;
    try {
        reader.visitVersionSpatialRecords(fixture.version, {-.002, -.002, .0025, .002}, {},
            [&](std::size_t, const ChartFeature&) { ++visited; cancel.request_stop(); }, cancel.get_token());
    } catch (const std::runtime_error&) { cancelled = true; }
    require(cancelled && visited == 1, "spatial iteration did not cancel at its next record");
    require(!prepareEncRelief(path, "TEST", pin, partition(), cancel.get_token(), resources),
            "cancelled terrain preparation returned stale data");

    auto capped = std::make_shared<ResourceManager>(ResourceBudgets{.cpuBytes = 8U << 20, .temporaryBytes = 64U << 10});
    uncached.west += 1.0;
    bool limited = false;
    try {
        (void)prepareEncRelief(path, "TEST", pin, uncached, {}, capped);
    } catch (const ResourcePressure&) { limited = true; }
    require(limited && capped->snapshot().temporaryBytes == 0, "denied partition leaked a partial reservation");

    auto held = resources->tryReserve(ResourceKind::preparation, measured.budget.temporaryBytes - 2048);
    require(held.has_value(), "could not establish temporary metadata pressure");
    bool metadataLimited = false;
    try {
        (void)prepareEncRelief(path, "TEST", pin, uncached, {}, resources);
    } catch (const ResourcePressure&) { metadataLimited = true; }
    require(metadataLimited, "incomplete metadata under pressure did not signal a retryable denial");
    held.reset();
    const auto retried = prepareEncRelief(path, "TEST", pin, uncached, {}, resources);
    require(retried && retried->datums.soundings.front() == VerticalDatum::mllw(),
            "retry after metadata pressure lost the named chart datum");

    if (benchmark) {
        rusage usage{};
        getrusage(RUSAGE_SELF, &usage);
        using Milliseconds = std::chrono::duration<double, std::milli>;
        std::cout << (standard == EncStandard::s57 ? "S-57" : "S-101")
                  << " cold=" << Milliseconds(coldTime).count() << " ms warm=" << Milliseconds(warmTime).count()
                  << " ms peak managed CPU=" << measured.peakCpuBytes << " B peak managed temporary="
                  << measured.peakTemporaryBytes << " B process peak RSS=" << usage.ru_maxrss << " KiB\n"
                  << relief_profile::report(relief_profile::snapshot()) << '\n';
    }
}

void testLoader(const fs::path& path) {
    const InstalledFixture fixture(path, EncStandard::s57);
    WorkerPool pool(2);
    ReliefLoader loader(pool, path, true, true, 0);
    const auto area = partition();
    const std::array inputs{EncReliefCell{"TEST", area, {}, 20000, 5, fixture.pin(fixture.version)}};
    const View view{mercator(.0003, .0001), 2, 0, 80};
    constexpr Point size{100, 100};
    loader.requestViewport(view, size, Activity::idle, true, inputs);
    loader.wait();
    const auto update = loader.take();
    require(update && update->ready && !update->meshes.empty(), "viewport did not use the persistent source");
    require(std::ranges::any_of(update->meshes, [](const auto& tile) {
        return tile.second->frame == "S57:12" && !tile.second->indices.empty();
    }), "normalized ENC relief did not reach the mesh");

    // The warm ENC partitions fit the memory budget, but a tile mesh cannot be prepared within it.
    const auto resources = std::make_shared<ResourceManager>(
        ResourceBudgets{.cpuBytes = 32U << 20, .temporaryBytes = 1U << 20});
    ReliefLoader constrained(pool, path, true, true, 0, {}, {}, {}, resources);
    relief_profile::reset();
    constrained.requestViewport(view, size, Activity::idle, true, inputs);
    constrained.wait();
    const auto blocked = constrained.take();
    constexpr auto meshPrepare = static_cast<std::size_t>(relief_profile::Stage::meshPrepare);
    const auto preparations = relief_profile::snapshot().calls[meshPrepare];
    require(blocked && blocked->ready && blocked->resourceLimited > 0 && blocked->meshes.empty() && preparations > 0,
            "fixture did not hit the relief tile mesh memory limit");

    constrained.requestViewport(view, size, Activity::idle, true);
    constrained.wait();
    const auto retired = constrained.take();
    require(retired && retired->ready && retired->visible == blocked->visible && retired->resourceLimited == 0 &&
                retired->meshes.empty() && relief_profile::snapshot().calls[meshPrepare] == preparations,
            "removing ENC input did not clear the tile memory limit without scheduling another mesh");
}

void testOfflineLandRelief(const fs::path& path) {
    const InstalledFixture fixture(path, EncStandard::s57);
    const std::array cells{EncReliefCell{"TEST", partition(), {}, 20000, 5, fixture.pin(fixture.version)}};
    const View view{mercator(0, 0), 1, 0, 70};
    constexpr Point size{640, 360};
    const auto tiles = selectReliefTiles(view, size, 0).visible;
    for (auto tile : tiles) {
        relief_fixtures::writeReliefTile(path, tile, false, 400);
    }

    WorkerPool pool(2);
    // Exercise cache reuse through the constrained mesh loader used below.
    const auto prepared = prepareCachedRelief(pool, path, cells, {}, {}, {}, {}, false);
    require(!tiles.empty() && prepared.ready == tiles.size(), "could not prepare cached relief offline");

    relief_profile::reset();
    ReliefLoader loader(pool, path, true, false, 0);
    loader.requestViewport(view, size, Activity::idle, true, cells);
    loader.wait();
    const auto update = loader.take();
    require(update && update->ready, "could not reopen prepared relief offline");
    require(relief_profile::snapshot().counters[static_cast<std::size_t>(relief_profile::Counter::meshCacheHits)] ==
                tiles.size(), "the offline viewer did not reuse the prepared relief tiles");

    bool landDrawn = false;
    bool soundingPreserved = false;
    const auto sounding = mercator(.002, -.001);
    for (const auto& [id, mesh] : update->meshes) {
        if (mesh->frame != VerticalDatum::mllw().id) continue;
        for (auto index : mesh->indices) {
            const auto& vertex = mesh->vertices[index];
            if (vertex.material == ReliefMaterial::land && vertex.elevation > 100) {
                require(std::isnan(mesh->physical[index]), "native DEM land was published as a physical ENC height");
                landDrawn = true;
            }
            if (vertex.material == ReliefMaterial::water) {
                require(vertex.elevation < 2, "native DEM land raised charted water");
            }
        }
        if (const auto index = relief_fixtures::vertexAt(*mesh, sounding)) {
            soundingPreserved |= mesh->physical[*index] == -8 && mesh->vertices[*index].elevation == -8;
        }
    }
    require(landDrawn, "cached DEM land was flat when no vertical datum model was available");
    require(soundingPreserved, "land relief changed the charted sounding or its datum");
}

void testPanWithAdditionalEnc(const fs::path& path) {
    const InstalledFixture installed(path, EncStandard::s57);
    auto addedVersion = installed.version;
    addedVersion.source = (path / "additional.000").string();
    addedVersion.fingerprint.assign(64, 'b');
    auto added = fixture(EncStandard::s57);
    added.metadata.cell = "ADDED";
    installed.install(addedVersion, added);
    const auto area = partition();
    const std::array cells{EncReliefCell{"TEST", area, {}, 20000, 5, installed.pin(installed.version)},
                           EncReliefCell{"ADDED", area, {}, 10000, 5, installed.pin(addedVersion)}};
    View view{mercator(-.001, .001), 1, 0, 70};
    constexpr Point size{100, 20};
    WorkerPool pool(1);
    ReliefLoader loader(pool, path, true, false, 0);
    loader.requestViewport(view, size, Activity::idle, true, std::span(cells).first(1));
    loader.wait();
    const auto original = loader.take();
    require(original && original->ready && original->meshes.size() == 1, "could not prepare the initial pan mesh");
    const auto oldMesh = original->meshes.front();

    // Run the new ENC partition job, then hold the only worker before it
    // can build a replacement mesh from both sources.
    std::promise<void> startEnc, resumeMesh;
    auto beforeEnc = pool.submit(Priority::shownRelief, [gate = startEnc.get_future().share()] { gate.wait(); });
    loader.requestViewport(view, size, Activity::idle, true, cells);
    const auto entered = std::make_shared<std::promise<void>>();
    const auto started = entered->get_future();
    auto afterEnc = pool.submit(Priority::shownRelief, [gate = resumeMesh.get_future().share(), entered] {
        entered->set_value();
        gate.wait();
    });
    constexpr auto encPrepared = static_cast<std::size_t>(relief_profile::Counter::encPrepared);
    const auto before = relief_profile::snapshot().counters[encPrepared];
    startEnc.set_value();
    require(started.wait_for(std::chrono::seconds(5)) == std::future_status::ready &&
                relief_profile::snapshot().counters[encPrepared] == before + 1,
            "could not pause relief after preparing the additional ENC source");

    view.center.x += 100;
    const auto panned = loader.requestViewport(view, size, Activity::idle, true, cells);
    const auto refining = loader.take();
    require(panned && refining && !refining->ready && std::ranges::find(refining->meshes, oldMesh) != refining->meshes.end(),
            "panning withdrew terrain while an additional ENC refined the same datum");

    loader.requestViewport(view, size, Activity::idle, true, std::span(cells).last(1));
    const auto retired = loader.take();
    require(retired && std::ranges::find(retired->meshes, oldMesh) == retired->meshes.end(),
            "relief kept an obsolete mesh after its ENC source was removed");
    resumeMesh.set_value();
    beforeEnc.get();
    afterEnc.get();
    loader.wait();
}

void testEmptyPartitionCache(const fs::path& path) {
    const InstalledFixture installed(path, EncStandard::s57);
    const auto generation = installed.pin(installed.version);
    const auto sw = mercator(.01, -.002);
    const auto ne = mercator(.014, .002);
    const Bounds area{sw.x, sw.y, ne.x, ne.y};
    const auto bundles = path / "relief-enc-v12";
    std::stop_source canceled;
    canceled.request_stop();
    require(!prepareEncRelief(path, "TEST", generation, area, canceled.get_token()) && !fs::exists(bundles),
            "a canceled partition left a cache entry");

    relief_profile::reset();
    require(!prepareEncRelief(path, "TEST", generation, area), "empty partition created relief input");
    const auto cold = relief_profile::snapshot();
    const auto marker = fs::directory_iterator(bundles)->path() / "empty";
    require(fs::is_regular_file(marker), "successful empty partition did not leave a cache entry");

    const auto held = installed.database.string() + ".held";
    fs::rename(installed.database, held);
    require(!prepareEncRelief(path, "TEST", generation, area), "cached empty partition created relief input");
    fs::rename(held, installed.database);
    const auto warm = relief_profile::snapshot();
    const auto prepareStage = static_cast<std::size_t>(relief_profile::Stage::encPrepare);
    const auto cacheHits = static_cast<std::size_t>(relief_profile::Counter::encCacheHits);
    require(cold.calls[prepareStage] == 1 && warm.calls[prepareStage] == cold.calls[prepareStage] &&
                warm.counters[cacheHits] == cold.counters[cacheHits] + 1,
            "warm empty partition replayed the source query");

    std::ofstream(marker, std::ios::trunc) << "damaged";
    require(!prepareEncRelief(path, "TEST", generation, area) &&
                relief_profile::snapshot().calls[prepareStage] == warm.calls[prepareStage] + 1,
            "a damaged empty partition was accepted without repair");

    auto next = installed.version;
    next.fingerprint.assign(64, 'b');
    const auto nextGeneration = installed.pin(next);
    require(!prepareEncRelief(path, "TEST", nextGeneration, area) &&
                std::ranges::distance(fs::directory_iterator(bundles), fs::directory_iterator{}) == 1,
            "a missing source generation left an empty cache entry");
    auto expanded = fixture(EncStandard::s57);
    constexpr auto local = "POLYGON ((.009 -.003,.015 -.003,.015 .003,.009 .003,.009 -.003))";
    expanded.features.push_back(feature("M_COVR", "new-cover", local, {{"CATCOV", std::int64_t{1}}}));
    expanded.features.push_back(feature("LNDARE", "new-land", local));
    installed.install(next, expanded);
    const auto added = prepareEncRelief(path, "TEST", nextGeneration, area);
    require(added && added->generation == nextGeneration && !added->observations().landWkb.empty(),
            "an empty partition from the older generation hid new chart coverage");
}

const ReliefDatumRegionStorage& maskAt(const EncReliefObservations& observations, Point position) {
    const OGRPoint point(position.x, position.y);
    for (const auto& region : observations.datumRegions) {
        OGRGeometry* raw{};
        require(OGRGeometryFactory::createFromWkb(region.wkb.data(), nullptr, &raw, region.wkb.size()) == OGRERR_NONE,
                "invalid cached datum polygon");
        const OGRGeometryUniquePtr shape(raw);
        if (shape->Contains(&point)) return region;
    }
    throw std::runtime_error("no datum polygon covered the test observation");
}

void testExactDatumRegions(const fs::path& path, EncStandard standard, bool benchmark) {
    const InstalledFixture installed(path, standard);
    auto dataset = fixture(standard);
    std::erase_if(dataset.features, [](const ChartFeature& record) { return record.sourceId == "depth-datum"; });
    const auto contourOrdinal = static_cast<std::size_t>(
        std::ranges::find_if(dataset.features, [](const ChartFeature& record) { return record.sourceId == "contour"; }) -
        dataset.features.begin());
    const auto datumOrdinal = dataset.features.size();
    const auto& datumType = standard == EncStandard::s57 ? "M_SDAT" : "SoundingDatum";
    const auto& attribute = standard == EncStandard::s57 ? "VERDAT" : "verticalDatum";
    dataset.features.push_back(feature(datumType, "narrow-lat",
        "POLYGON ((0 .000011,.003 .000011,.003 .000012,0 .000012,0 .000011))",
        {{attribute, std::int64_t{23}}}));
    dataset.features.push_back(feature(datumType, "overlap-mlw",
        "POLYGON ((.001 .000011,.0015 .000011,.0015 .000012,.001 .000012,.001 .000011))",
        {{attribute, std::int64_t{5}}}));
    dataset.features.push_back(feature(datumType, "local-lat",
        "POLYGON ((.002 .0004,.003 .0004,.003 .001,.002 .001,.002 .0004))",
        {{attribute, std::int64_t{23}}}));
    if (standard == EncStandard::s101) {
        dataset.features.push_back(feature(datumType, "mllw-complement",
            "MULTIPOLYGON (((-.003 -.003,.003 -.003,.003 .000011,-.003 .000011,-.003 -.003)),"
            "((-.003 .000012,.003 .000012,.003 .0004,.002 .0004,.002 .001,.003 .001,.003 .003,"
            "-.003 .003,-.003 .000012)))", {{attribute, std::int64_t{12}}}));
    }
    const auto soundingOrdinal = dataset.features.size();
    if (standard == EncStandard::s57) {
        dataset.features.push_back(feature("SOUNDG", "narrow-spot", "MULTIPOINT Z ((.0003 .0000115 -.5),(.002 -.001 8))"));
    } else {
        dataset.features.push_back(feature("Sounding", "narrow-spot", "POINT Z (.0003 .0000115 -.5)",
                                           {{"sourceVerticalCrs", std::string("MLLW")}}));
    }
    dataset.features.push_back(feature(standard == EncStandard::s57 ? "M_QUAL" : "QualityOfBathymetricData",
        "narrow-quality", "POLYGON ((0 -.000338,.003 -.000338,.003 -.000337,0 -.000337,0 -.000338))",
        {{standard == EncStandard::s57 ? "CATZOC" : "categoryOfZoneOfConfidenceInData", std::int64_t{3}}}));
    auto version = installed.version;
    version.fingerprint.assign(64, 'e');
    installed.install(version, dataset);
    const auto pin = installed.pin(version);
    const auto resources = std::make_shared<ResourceManager>();
    const auto coldStart = Clock::now();
    const auto cold = prepareEncRelief(path, "TEST", pin, partition(), {}, resources);
    require(cold && cold->generation == pin, "mixed terrain failed to open the pinned version");
    const auto assertPartition = [&](const EncReliefData& data) {
        require(data.rasters.size() == 2 && !data.datums.depthRaster.known() &&
                std::ranges::any_of(data.rasters, [](const auto& raster) { return raster.datum == VerticalDatum::lat(); }) &&
                std::ranges::any_of(data.rasters, [](const auto& raster) { return raster.datum == VerticalDatum::mllw(); }) &&
                std::ranges::all_of(data.rasters, [](const auto& raster) { return fs::is_regular_file(raster.footprint); }),
                "mixed datums were not prepared as separate physical inputs");
        const auto& observations = data.observations();
        const auto narrow = mercator(.0008, .0000115);
        const auto& region = maskAt(observations, narrow);
        require(region.datum == VerticalDatum::lat() && region.sourceOrdinal == datumOrdinal,
                "cached narrow mask lost datum or source identity");
        require(maskAt(observations, mercator(.0012, .0000115)).datum.id.empty(),
                "incompatible overlapping metadata became a numeric datum");
        require(maskAt(observations, mercator(.0012, -.001)).datum == VerticalDatum::mllw(),
                "fallback mask was not retained around the narrow region");
        for (const auto& raster : data.rasters) {
            const auto bytes = readWholeFile(raster.footprint, 1U << 20);
            OGRGeometry* raw{};
            require(OGRGeometryFactory::createFromWkb(bytes.data(), nullptr, &raw, bytes.size(), wkbVariantIso) ==
                        OGRERR_NONE, "Cannot read persisted raster datum footprint");
            const OGRGeometryUniquePtr support(raw);
            const auto accepts = [&](Point position) {
                const OGRPoint point(position.x, position.y);
                return support->Intersects(&point);
            };
            require(accepts(narrow) == (raster.datum == VerticalDatum::lat()) &&
                    !accepts(mercator(.0012, .0000115)) &&
                    accepts(mercator(.0012, -.001)) == (raster.datum == VerticalDatum::mllw()),
                    "Cached raster footprint lost its exact datum bounds or conflict exclusion");
        }
        const auto contour = std::ranges::find_if(observations.controls, [&](const ReliefControl& control) {
            return control.sourceOrdinal == contourOrdinal && std::abs(control.position.x - narrow.x) < 1e-6 &&
                   std::abs(control.position.y - narrow.y) < 1e-6;
        });
        require(contour != observations.controls.end() && contour->elevation == -4 &&
                data.datums.soundings.at(contour->datum) == VerticalDatum::lat(),
                "datum region between contour samples lost its source-preserving constraint");
        const auto quality = mercator(.0008, -.0003375);
        require(std::ranges::any_of(observations.controls, [&](const ReliefControl& control) {
            return control.sourceOrdinal == contourOrdinal && control.kind == ReliefControlKind::depth &&
                   std::abs(control.position.x - quality.x) < 1e-6 && std::abs(control.position.y - quality.y) < 1e-6 &&
                   control.elevation == -4 && data.datums.soundings.at(control.datum) == VerticalDatum::mllw();
        }), "quality boundary lost its charted contour constraint or changed its datum");
        const auto drying = std::ranges::find_if(observations.controls, [&](const ReliefControl& control) {
            return control.sourceOrdinal == soundingOrdinal && control.elevation == .5F;
        });
        require(drying != observations.controls.end() && data.datums.soundings.at(drying->datum) ==
            (standard == EncStandard::s57 ? VerticalDatum::lat() : VerticalDatum::mllw()),
                "drying observation lost the sign or its actual sounding datum");
    };
    assertPartition(*cold);
    const auto coldElapsed = Clock::now() - coldStart;
    fs::rename(installed.database, installed.database.string() + ".held");
    const auto warmStart = Clock::now();
    const auto warm = prepareEncRelief(path, "TEST", pin, partition(), {}, resources);
    require(warm && warm->cacheKey == cold->cacheKey, "datum polygons could not reopen without a database");
    assertPartition(*warm);
    const auto warmElapsed = Clock::now() - warmStart;
    if (benchmark) {
        rusage usage{};
        getrusage(RUSAGE_SELF, &usage);
        using Milliseconds = std::chrono::duration<double, std::milli>;
        const auto measured = resources->snapshot();
        std::cout << "Mixed " << (standard == EncStandard::s57 ? "S-57" : "S-101")
                  << " cold=" << Milliseconds(coldElapsed).count() << " ms warm="
                  << Milliseconds(warmElapsed).count() << " ms peak managed CPU=" << measured.peakCpuBytes
                  << " B process peak RSS=" << usage.ru_maxrss << " KiB\n";
    }
}

} // namespace

int main(int argc, char** argv) {
    try {
        const bool benchmark = argc == 2 && std::string_view(argv[1]) == "--benchmark";
        Workspace root;
        testOccludedSoundings(root.path / "occluded.tif");
        testRasterScanlines(root.path);
        testSmallSpatialQuery(root.path / "small-spatial.sqlite");
        testCacheAndVersions(root.path / "s57", EncStandard::s57, benchmark);
        testCacheAndVersions(root.path / "s101", EncStandard::s101, benchmark);
        testLoader(root.path / "loader");
        testOfflineLandRelief(root.path / "offline-land");
        testPanWithAdditionalEnc(root.path / "pan-additional-enc");
        testEmptyPartitionCache(root.path / "empty");
        testExactDatumRegions(root.path / "mixed-s57", EncStandard::s57, benchmark);
        testExactDatumRegions(root.path / "mixed-s101", EncStandard::s101, benchmark);
        std::cout << "Normalized relief tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
