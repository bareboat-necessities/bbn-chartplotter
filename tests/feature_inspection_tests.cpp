/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/dataset_generation.hpp"
#include "charts/feature_inspection.hpp"
#include "charts/inventory_store.hpp"
#include "scheduler/worker_pool.hpp"

#include <ogr_geometry.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <semaphore>
#include <stdexcept>
#include <thread>

namespace {

using namespace chart;
using namespace std::chrono;
namespace fs = std::filesystem;

void require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

struct Fixture {
    fs::path directory;
    fs::path database;
    InventoryStore inventory;
    FeatureStore writer;
    DatasetVersionRef oldVersion{"original.zip", "TEST.000", std::string(64, 'a')};
    DatasetVersionRef newVersion{"original.zip", "TEST.000", std::string(64, 'b')};

    explicit Fixture(fs::path path) : directory(std::move(path)), database(directory / "features.sqlite"),
        inventory(directory / "inventory.sqlite"), writer(database) {
        writer.bindInventory(directory / "inventory.sqlite");
        install(oldVersion, "1");
    }

    void install(const DatasetVersionRef& version, std::string edition) {
        ChartDataset dataset;
        dataset.metadata = {EncStandard::s101, "TEST", std::move(edition), "2", "Test Authority",
                            "EPSG:4326", "m", "m", "18", "3", 20'000, 5, {}};
        ChartFeature sounding;
        sounding.sourceType = "Sounding";
        sounding.sourceId = "root";
        sounding.type = "Sounding";
        sounding.conversion = "normalized test record";
        sounding.attributes = {{"sourceVerticalCrs", std::string("MLLW")},
                               {"featureName.name[1]", std::string("Fixture sounding")}};
        sounding.sourceAttributes = {{"qualityOfVerticalMeasurement", std::int64_t{1}}};
        OGRMultiPoint points;
        const OGRPoint first(-179.9991, 10.1234, 4.125678901);
        const OGRPoint second(-179.9984, 10.1241, 7.125678901);
        require(points.addGeometry(&first) == OGRERR_NONE && points.addGeometry(&second) == OGRERR_NONE,
            "Failed to construct multipoint fixture");
        setGeometry(sounding, points);
        for (int i = 0; i < 20; ++i) {
            sounding.links.push_back({RecordKind::information, "SpatialQuality", std::to_string(i),
                                      "SpatialAssociation", "quality"});
        }
        sounding.links.push_back({RecordKind::information, "SpatialQuality", "missing", "Description", "information"});
        dataset.features.push_back(std::move(sounding));
        for (int i = 0; i < 20; ++i) {
            ChartFeature info;
            info.kind = RecordKind::information;
            info.sourceType = "SpatialQuality";
            info.sourceId = std::to_string(i);
            info.type = "SpatialQuality";
            info.attributes = {{"horizontalPositionUncertainty", 12.5}};
            if (i == 0) info.links.push_back({RecordKind::feature, "Sounding", "root", "Source", "source"});
            dataset.features.push_back(std::move(info));
        }
        ChartFeature large;
        large.sourceType = "LandArea";
        large.sourceId = "large";
        large.attributes = {{"information", std::string(256 * 1024, 'a')}};
        OGRLineString line;
        for (int i = 0; i < 450; ++i) line.addPoint(20 + i * 0.00001, 10 + i * 0.0001);
        setGeometry(large, line);
        dataset.features.push_back(std::move(large));
        ChartFeature quality;
        quality.sourceType = "QualityOfBathymetricData";
        quality.type = quality.sourceType;
        quality.sourceId = "quality-area";
        quality.attributes = {{"categoryOfZoneOfConfidenceInData", std::int64_t{3}},
                              {"depthRangeMinimumValue", 6.0}};
        OGRLinearRing ring;
        ring.addPoint(-179.9988, 10.1238);
        ring.addPoint(-179.9980, 10.1238);
        ring.addPoint(-179.9980, 10.1245);
        ring.addPoint(-179.9988, 10.1245);
        ring.closeRings();
        OGRPolygon area;
        require(area.addRing(&ring) == OGRERR_NONE, "Failed to construct geographic quality fixture");
        setGeometry(quality, area);
        dataset.features.push_back(std::move(quality));
        ChartFeature twoDimensional;
        twoDimensional.sourceId = "depth-attribute";
        twoDimensional.sourceType = "SOUNDG";
        twoDimensional.type = "Sounding";
        twoDimensional.sourceAttributes = {{"DEPTH", 12.3456789}};
        const OGRPoint planar(12.5, 14.5);
        setGeometry(twoDimensional, planar);
        dataset.features.push_back(std::move(twoDimensional));
        writer.stage(version, dataset);

        InventoryRevision revision;
        revision.identity = "fixture";
        revision.cell.source = version.source;
        revision.cell.member = version.member;
        revision.cell.cell = "TEST";
        revision.cell.fingerprint = version.fingerprint;
        revision.status = InventoryStatus::prepared;
        revision.generationManifest = "dataset-generations/test.manifest";
        const auto previous = inventory.active("installed", "fixture");
        require(inventory.activateGeneration(revision, previous ? previous->publication : 0), "Failed to publish fixture");
    }

    static void setGeometry(ChartFeature& feature, const OGRGeometry& geometry) {
        OGREnvelope box;
        geometry.getEnvelope(&box);
        feature.bounds = FeatureBounds{box.MinX, box.MinY, box.MaxX, box.MaxY};
        feature.geometry.resize(geometry.WkbSize());
        require(geometry.exportToWkb(wkbNDR, feature.geometry.data(), wkbVariantIso) == OGRERR_NONE,
            "Failed to encode fixture geometry");
    }

    std::shared_ptr<const DatasetGeneration> generation(const DatasetVersionRef& version) const {
        return std::make_shared<DatasetGeneration>(directory, version, database);
    }
};

struct Harness {
    WorkerPool workers{1};
    std::shared_ptr<ResourceManager> resources;
    std::counting_semaphore<> ready{0};
    const std::thread::id host{std::this_thread::get_id()};
    bool onWorker{};
    FeatureInspector inspector;

    explicit Harness(std::shared_ptr<ResourceManager> memory = std::make_shared<ResourceManager>())
        : resources(std::move(memory)), inspector(workers, resources, [this] {
            onWorker = std::this_thread::get_id() != host;
            ready.release();
        }) {}

    std::shared_ptr<const InspectionResult> take() {
        ready.acquire();
        auto result = inspector.take();
        require(result && onWorker, "Inspection result was not published by the scheduler worker");
        return result;
    }
};

void testProgressive(Fixture& fixture) {
    Harness harness;
    auto pinned = fixture.generation(fixture.oldVersion);
    const auto seen = std::weak_ptr<const DatasetGeneration>(pinned);
    fixture.install(fixture.newVersion, "2");
    const GeoPoint cursor{180.0016001, 10.1241001};
    const auto request = harness.inspector.select({pinned, 0, cursor,
        InspectionSounding{cursor, static_cast<float>(7.125678901), {}}, {}});
    pinned.reset();

    auto primary = harness.take();
    require(primary->request == request && primary->record && primary->dataset && primary->dataset->version == fixture.oldVersion &&
        primary->dataset->metadata.edition == "1" && primary->record->feature.sourceId == "root" &&
        primary->record->name == "Fixture sounding" &&
        primary->record->feature.links.empty() && primary->associations.empty(),
        "Initial inspection did not use the displayed generation or was delayed by association reads");
    require(primary->sounding && primary->sounding->index == 1 &&
        primary->sounding->position == GeoPoint{-179.9984, 10.1241} &&
        primary->sounding->encodedDepth == 7.125678901 && !primary->soundingUnresolved,
        "Individual sounding lost its exact stored Z, identity or WGS84 position");
    require(primary->metadata && primary->metadata->generation == fixture.oldVersion,
        "Inspection metadata escaped the displayed generation");
    const auto* datum = primary->metadata->find(MetadataCategory::soundingDatum);
    const auto* bathymetry = primary->metadata->find(MetadataCategory::bathymetricQuality);
    const auto* accuracy = primary->metadata->find(MetadataCategory::horizontalAccuracy);
    require(datum && datum->value() && attributeText(*datum->value()) == "MLLW" &&
        datum->observations.front().method == MetadataMethod::explicitFeature &&
        bathymetry && bathymetry->value() && attributeText(*bathymetry->value()) == "3" &&
        bathymetry->observations.front().method == MetadataMethod::geographicArea &&
        accuracy && accuracy->value() && attributeText(*accuracy->value()) == "12.5" &&
        accuracy->observations.front().method == MetadataMethod::associatedRecord,
        "Inspection did not combine sounding-specific datum, geographic quality and associated accuracy");
    require(primary->information.size() == 16 && primary->information.front().record.type == "SpatialQuality" &&
        !primary->information.front().record.attributes.empty(),
        "The first page of an S-101 feature omitted the information that it refers to");

    require(primary->next && harness.inspector.page(*primary, *primary->next), "Failed to request the first association page");
    auto first = harness.take();
    require(first->associations.size() == 16 && first->next && first->next->firstLink == 16 &&
        first->associations[0].record.target && first->associations[0].record.target->feature.kind == RecordKind::information &&
        first->associations[0].record.target->feature.attributes.size() == 1,
        "Association pagination or bounded information-record retrieval failed");
    require(first->associations[0].children && harness.inspector.page(*first, *first->associations[0].children),
        "Failed to follow a bounded association path");
    auto cycle = harness.take();
    require(cycle->associations.size() == 1 && cycle->associations[0].cycle && !cycle->associations[0].children,
        "Association cycle was not detected");

    require(harness.inspector.page(*first, *first->next), "Failed to request the next association page");
    auto last = harness.take();
    require(last->associations.size() == 5 && !last->next && last->status == InspectionStatus::partial &&
        last->associations.back().record.resolution == LinkResolution::missing,
        "Final association page did not report missing results");

    harness.inspector.cancel();
    require(!harness.inspector.page(*last, {{0}, 0}), "Cancelled selection still accepted association work");
    require(!seen.expired(), "Taking the result dropped the generation lease");
    primary.reset();
    first.reset();
    cycle.reset();
    last.reset();
    harness.workers.submit(Priority::visibleChart, [] {}).get();
    require(seen.expired(), "Cancelled inspection leaked the dataset generation lease");
}

void testCoalescing(Fixture& fixture) {
    Harness harness;
    std::binary_semaphore entered{0}, release{0};
    auto blocking = harness.workers.submit(Priority::criticalOverlay, [&] {
        entered.release();
        release.acquire();
    });
    entered.acquire();

    const auto generation = fixture.generation(fixture.newVersion);
    for (std::size_t i = 0; i < 100; ++i) {
        static_cast<void>(harness.inspector.select({generation, i, {}, {}, {}}));
    }
    const auto latest = harness.inspector.select({generation, 21, {}, {}, {}});
    const auto scheduled = harness.workers.snapshot().queued[static_cast<unsigned>(Priority::visibleChart)];
    release.release();
    blocking.get();
    require(scheduled == 1, "Rapid inspection changes queued multiple jobs");
    const auto result = harness.take();
    require(result->request == latest && result->record && result->record->feature.sourceId == "large" &&
        result->record->attributesOmitted && result->highlightLimited && result->highlightPaths.empty(),
        "A stale or oversized selection replaced the bounded latest result");
    require(result->status == InspectionStatus::partial && result->reservation.bytes() < 2 * 1024 * 1024 &&
        harness.resources->snapshot().peakBytes[static_cast<std::size_t>(ResourceKind::query)] <= 2 * 1024 * 1024,
        "Oversized inspection failed to respect its managed memory budget");

    std::stop_source cancelled;
    cancelled.request_stop();
    const auto request = harness.inspector.select({generation, 0, {}, {}, cancelled.get_token()});
    const auto stopped = harness.take();
    require(stopped->request == request && stopped->status == InspectionStatus::cancelled && !stopped->record,
        "External cancellation returned a feature");
}

void testSupersededResult(Fixture& fixture) {
    WorkerPool workers{1};
    std::counting_semaphore<> notified{0};
    std::binary_semaphore reporting{0}, resume{0};
    bool firstReport = true;
    FeatureInspector inspector(workers, {}, [&] { notified.release(); }, [&](const InspectionResult&) {
        if (!std::exchange(firstReport, false)) return;
        reporting.release();
        resume.acquire();
    });
    static_cast<void>(inspector.select({fixture.generation(fixture.oldVersion), 0, {}, {}, {}}));
    reporting.acquire();
    notified.acquire();
    const auto latest = inspector.select({fixture.generation(fixture.newVersion), 21, {}, {}, {}});
    const auto stale = inspector.take();
    resume.release();
    notified.acquire();
    const auto selected = inspector.take();
    require(!stale && selected && selected->request == latest && selected->record &&
        selected->record->feature.sourceId == "large", "A completed earlier inspection overwrote a new selection");
    workers.submit(Priority::visibleChart, [] {}).get();
}

void testSupersededNotification(Fixture& fixture) {
    WorkerPool workers{1};
    std::binary_semaphore firstWake{0}, resume{0}, nextWake{0};
    std::vector<std::uint64_t> reports;
    bool first = true;
    FeatureInspector inspector(workers, {}, [&] {
        if (std::exchange(first, false)) {
            firstWake.release();
            resume.acquire();
        } else {
            nextWake.release();
        }
    }, [&](const InspectionResult& result) { reports.push_back(result.request); });
    const auto original = inspector.select({fixture.generation(fixture.oldVersion), 0, {}, {}, {}});
    firstWake.acquire();
    const auto published = inspector.take();
    inspector.cancel();
    const auto latest = inspector.select({fixture.generation(fixture.newVersion), 21, {}, {}, {}});
    resume.release();
    nextWake.acquire();
    const auto selected = inspector.take();
    workers.submit(Priority::visibleChart, [] {}).get();
    require(published && published->request == original && selected && selected->request == latest &&
        reports == std::vector{latest}, "A superseded inspection reported after notifying the host");
}

void testSoundingDisplayEvidence(Fixture& fixture) {
    Harness harness;
    const auto generation = fixture.generation(fixture.newVersion);
    const GeoPoint suppressedPosition{-179.9984, 10.1241};
    static_cast<void>(harness.inspector.select({generation, 0, suppressedPosition,
        InspectionSounding{suppressedPosition, {}, {}}, {}}));
    const auto suppressed = harness.take();
    require(suppressed->sounding && suppressed->sounding->index == 1 &&
        suppressed->sounding->encodedDepth == 7.125678901 && !suppressed->soundingUnresolved &&
        !suppressed->selection.sounding->encodedDepth,
        "Suppressed portrayal depth prevented inspection of a unique original sounding coordinate");
    const auto* quality = suppressed->metadata ? suppressed->metadata->find(MetadataCategory::bathymetricQuality) : nullptr;
    require(quality && quality->incomplete && !quality->value(),
        "Suppressed depth was used as measurement evidence for depth-restricted quality");

    const GeoPoint planarPosition{12.5, 14.5};
    static_cast<void>(harness.inspector.select({generation, 23, planarPosition,
        InspectionSounding{planarPosition, static_cast<float>(12.3456789), {}}, {}}));
    const auto planar = harness.take();
    require(planar->sounding && planar->sounding->index == 0 &&
        planar->sounding->encodedDepth == 12.3456789 && !planar->soundingUnresolved,
        "Sounding plotted from a depth attribute lost its normalized record identity");
}

void testSupportingText(Fixture& fixture) {
    const DatasetVersionRef version{"TEXT.000", {}, std::string(64, 'e')};
    auto generation = fixture.generation(version);
    const auto source = generation->bundle() / "source";
    fs::create_directories(source);
    std::ofstream(source / "TEXT.000") << "Pinned ENC source";
    std::ofstream(source / "PRIMARY.TXT") << "Pinned primary chart note";
    std::ofstream(source / "LINKED.TXT") << "Pinned linked chart note";
    ChartDataset dataset;
    dataset.metadata.cell = "TEXT";
    ChartFeature selected;
    selected.sourceId = "with-notes";
    selected.sourceType = "LNDARE";
    selected.type = "LandArea";
    selected.sourceAttributes = {{"TXTDSC", std::string("PRIMARY.TXT")}};
    selected.links = {{RecordKind::information, "Information", "note", "AdditionalInformation", {}}};
    Fixture::setGeometry(selected, OGRPoint(12.5, 14.5));
    dataset.features.push_back(std::move(selected));
    ChartFeature information;
    information.kind = RecordKind::information;
    information.sourceType = "Information";
    information.type = "Information";
    information.sourceId = "note";
    information.attributes = {{"information.fileReference", std::string("LINKED.TXT")}};
    dataset.features.push_back(std::move(information));
    fixture.writer.stage(version, dataset);

    Harness harness;
    static_cast<void>(harness.inspector.select({generation, 0, {12.5, 14.5}, {}, {}, true}));
    const auto preview = harness.take();
    require(preview->record && preview->record->feature.geometry.empty() && !preview->supportingText &&
        preview->highlightPaths.empty() && !preview->next, "Crosshair tracking loaded full inspection data");

    static_cast<void>(harness.inspector.select({generation, 0, {12.5, 14.5}, {}, {}}));
    const auto primary = harness.take();
    require(primary->supportingText && primary->supportingText->documents.size() == 1 &&
        primary->supportingText->documents.front().text == "Pinned primary chart note" && primary->next,
        "The worker did not read primary chart notes from the selected immutable generation");
    require(harness.inspector.page(*primary, *primary->next), "Could not load linked chart notes");
    const auto page = harness.take();
    require(page->associations.size() == 1 && page->associations.front().supportingText &&
        page->associations.front().supportingText->documents.size() == 1 &&
        page->associations.front().supportingText->documents.front().text == "Pinned linked chart note",
        "The association page did not preserve its linked supporting document");
}

void testResourcePressure(Fixture& fixture) {
    Harness harness(std::make_shared<ResourceManager>(
        ResourceBudgets{.cpuBytes = 8 * 1024 * 1024, .temporaryBytes = 256 * 1024}));
    const auto request = harness.inspector.select({fixture.generation(fixture.newVersion), 0, {}, {}, {}});
    const auto deferred = harness.take();
    require(deferred->request == request && deferred->status == InspectionStatus::deferred &&
        deferred->resourcePressure && !deferred->record,
        "Inspection did not report resource pressure");
}

void benchmark(Fixture& fixture) {
    Harness harness;
    const auto generation = fixture.generation(fixture.newVersion);
    const GeoPoint point{-179.9984, 10.1241};
    const auto started = steady_clock::now();
    constexpr std::size_t repetitions = 500;
    std::vector<double> latency, handoff, worker;
    for (std::size_t i = 0; i < repetitions; ++i) {
        const auto start = steady_clock::now();
        static_cast<void>(harness.inspector.select({generation, 0, point,
            InspectionSounding{point, static_cast<float>(7.125678901), {}}, {}}));
        handoff.push_back(duration<double, std::micro>(steady_clock::now() - start).count());
        const auto result = harness.take();
        worker.push_back(duration<double, std::micro>(result->workTime).count());
        latency.push_back(duration<double, std::micro>(steady_clock::now() - start).count());
    }
    const auto percentile = [](std::vector<double> values, std::size_t percent) {
        std::ranges::sort(values);
        return values[values.size() * percent / 100];
    };
    rusage memory{};
    getrusage(RUSAGE_SELF, &memory);
    std::cout << "inspection samples=" << repetitions << " p50_us=" << percentile(latency, 50)
              << " p95_us=" << percentile(latency, 95) << " worker_p95_us=" << percentile(worker, 95)
              << " submit_p95_us=" << percentile(handoff, 95)
              << " wall_ms=" << duration<double, std::milli>(steady_clock::now() - started).count()
              << " managed_peak_bytes=" << harness.resources->snapshot().peakCpuBytes
              << " process_peak_rss_kib=" << memory.ru_maxrss << '\n';
}

} // namespace

int main(int argc, char** argv) {
    try {
        auto directory = (fs::temp_directory_path() / "chart_api-inspection-XXXXXX").string();
        require(mkdtemp(directory.data()) != nullptr, "Failed to allocate a fixture directory");
        struct Cleanup {
            fs::path directory;
            ~Cleanup() { std::error_code ignored; fs::remove_all(directory, ignored); }
        } cleanup{directory};
        Fixture fixture(directory);
        testProgressive(fixture);
        testCoalescing(fixture);
        testSupersededResult(fixture);
        testSupersededNotification(fixture);
        testSoundingDisplayEvidence(fixture);
        testSupportingText(fixture);
        testResourcePressure(fixture);
        if (argc == 2 && std::string_view(argv[1]) == "--benchmark") benchmark(fixture);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
