/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/dataset_generation.hpp"
#include "charts/feature_store.hpp"
#include "charts/inventory_store.hpp"
#include "relief/enc_relief.hpp"
#include "relief/relief_loader.hpp"
#include "relief/relief_profile.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"

#include <ogrsf_frmts.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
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
        InventoryStore inventory(cache / "chart-inventory.sqlite");
        FeatureStore writer(database);
        writer.bindInventory(cache / "chart-inventory.sqlite");
        writer.stage(reference, fixture(standard, leastDepth));
        InventoryRevision revision;
        revision.identity = revision.cell.cell = "TEST";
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
    loader.requestViewport(View{mercator(.0003, .0001), 2, 0, 80}, {100, 100}, Activity::idle, true, inputs);
    loader.wait();
    const auto update = loader.take();
    require(update && update->ready && !update->meshes.empty(), "viewport did not use the persistent source");
    require(std::ranges::any_of(update->meshes, [](const auto& tile) {
        return tile.second->frame == "S57:12" && !tile.second->indices.empty();
    }), "normalized ENC relief did not reach the mesh");
}

} // namespace

int main(int argc, char** argv) {
    try {
        const bool benchmark = argc == 2 && std::string_view(argv[1]) == "--benchmark";
        Workspace root;
        testCacheAndVersions(root.path / "s57", EncStandard::s57, benchmark);
        testCacheAndVersions(root.path / "s101", EncStandard::s101, benchmark);
        testLoader(root.path / "loader");
        std::cout << "Normalized relief tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
