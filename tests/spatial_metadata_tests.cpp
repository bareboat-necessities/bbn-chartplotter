/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/spatial_metadata.hpp"
#include "scheduler/resource_manager.hpp"

#include <ogr_geometry.h>
#include <sys/resource.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace {

using namespace chart;
using enum MetadataCategory;

constexpr FeatureQueryExtent window{-180, -10, 180, 15};

void require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

std::string value(const SpatialMetadata& result, MetadataCategory category) {
    const auto* resolved = result.value(category);
    return resolved ? attributeText(*resolved) : std::string{};
}

const MetadataField& field(const SpatialMetadata& result, MetadataCategory category) {
    const auto* resolved = result.find(category);
    require(resolved != nullptr, "expected a metadata field");
    return *resolved;
}

OGRLinearRing box(double west, double south, double east, double north) {
    OGRLinearRing ring;
    ring.addPoint(west, south);
    ring.addPoint(east, south);
    ring.addPoint(east, north);
    ring.addPoint(west, north);
    ring.closeRings();
    return ring;
}

ChartFeature area(std::string id, std::string type, FeatureQueryExtent extent,
                  std::vector<FeatureAttribute> attributes, std::optional<FeatureQueryExtent> hole = {}) {
    ChartFeature record;
    record.sourceId = std::move(id);
    record.sourceType = type;
    record.type = std::move(type);
    record.attributes = std::move(attributes);
    OGRPolygon polygon;
    auto exterior = box(extent.west, extent.south, extent.east, extent.north);
    polygon.addRing(&exterior);
    if (hole) {
        auto interior = box(hole->west, hole->south, hole->east, hole->north);
        polygon.addRing(&interior);
    }
    OGREnvelope envelope;
    polygon.getEnvelope(&envelope);
    record.bounds = FeatureBounds{envelope.MinX, envelope.MinY, envelope.MaxX, envelope.MaxY};
    record.geometry.resize(polygon.WkbSize());
    require(static_cast<const OGRGeometry&>(polygon).exportToWkb(wkbNDR, record.geometry.data(), wkbVariantIso) == OGRERR_NONE,
            "cannot encode metadata test polygon");
    return record;
}

StoredDatasetMetadata storeVersion(FeatureStore& store, const DatasetVersionRef& version,
                                   const ChartDataset& dataset) {
    store.replace(version.source, version.member, version.fingerprint, dataset);
    auto stored = store.metadata(version);
    require(stored.has_value(), "metadata fixture was not stored");
    return std::move(*stored);
}

ChartDataset s57Dataset() {
    ChartDataset fixture;
    fixture.metadata.cell = "S57TEST";
    fixture.metadata.depthDatum = "12";
    fixture.metadata.elevationDatum = "3";
    fixture.metadata.horizontalCrs = "EPSG:4326";
    fixture.metadata.depthUnits = fixture.metadata.elevationUnits = "m";
    fixture.metadata.sourceAttributes = {{"DSPM_HDAT", std::int64_t{2}}, {"DSPM_DUNI", std::int64_t{1}},
        {"DSPM_HUNI", std::int64_t{1}}, {"DSPM_PUNI", std::int64_t{1}},
        {"DSPM_SDAT", std::int64_t{12}}, {"DSPM_VDAT", std::int64_t{3}}};
    fixture.features = {
        area("depth", "M_SDAT", {0, 0, 8, 8}, {{"VERDAT", std::int64_t{23}}}, FeatureQueryExtent{3, 3, 5, 5}),
        area("conflicting", "M_SDAT", {6, 6, 10, 10}, {{"VERDAT", std::int64_t{5}}}),
        area("height", "M_VDAT", {1, 1, 3, 3}, {{"VERDAT", std::int64_t{16}}}),
        area("zone", "M_QUAL", {1, 1, 3, 3}, {{"CATZOC", std::int64_t{2}}, {"DRVAL2", 30.0},
            {"POSACC", 4.0}, {"SOUACC", 0.5}}),
        area("survey", "M_SREL", {1, 1, 3, 3}, {{"SURTYP", std::int64_t{2}}, {"QUASOU", std::int64_t{4}},
            {"SUREND", std::string{"20250314"}}, {"SURATH", std::string{"Test survey office"}}}),
        area("narrow", "M_SDAT", {4.01, -4, 4.02, -2}, {{"VERDAT", std::int64_t{23}}}),
        area("antimeridian", "M_SDAT", {179, -2, -179, 2}, {{"VERDAT", std::int64_t{23}}}),
        area("wide-antimeridian", "M_SDAT", {160, -6, -160, -5}, {{"VERDAT", std::int64_t{23}}}),
        area("decimal-vertices", "M_SDAT", {0.1, -2, 0.2, -1}, {{"VERDAT", std::int64_t{23}}}),
        area("coverage", "M_COVR", {-4, -3, -1, 2}, {{"CATCOV", std::int64_t{1}}}),
        area("excluded", "M_COVR", {-3, -1, -2, 1}, {{"CATCOV", std::int64_t{2}}}),
    };
    return fixture;
}

void testS57(FeatureStore& store) {
    auto fixture = s57Dataset();
    const DatasetVersionRef first{"offline", "s57", std::string(64, 'a')};
    const SpatialMetadataResolver resolver(store, storeVersion(store, first, fixture), window);
    require(resolver.complete(), "synthetic regions should fit in a complete working set");

    const auto defaultResult = resolver.at({-2, 0});
    require(value(defaultResult, soundingDatum) == "12" && field(defaultResult, soundingDatum).usesDatasetDefault(),
            "uncovered soundings must use the encoded dataset default");
    require(value(defaultResult, elevationDatum) == "3" && value(defaultResult, depthUnits) == "m" &&
            value(defaultResult, clearanceUnits) == "m" && value(defaultResult, horizontalCrs) == "EPSG:4326",
            "dataset datum, unit and CRS defaults must remain distinct");
    require(value(resolver.at({-3.5, 0}), chartCoverage) == "1" &&
            value(resolver.at({-2.5, 0}), chartCoverage) == "2" &&
            field(resolver.at({-2.5, 0}), chartCoverage).observations.size() == 2,
            "No-data exclusions must win over the footprint and retain both source records");
    const auto tightBudget = std::make_shared<ResourceManager>(ResourceBudgets{.temporaryBytes = 1024});
    const SpatialMetadataResolver deferred(store, *store.metadata(first), window, tightBudget);
    const auto incomplete = deferred.at({2, 2});
    require(!deferred.complete() && incomplete.incomplete && incomplete.resourcePressure &&
            !incomplete.value(soundingDatum), "resource pressure must not substitute a default for unread regions");
    const OGRPoint deniedPoint(2, 2);
    require(!deferred.visitGeometry(deniedPoint, [](const OGRGeometry&, const SpatialMetadata&) {}) &&
            deferred.resourcePressure(), "failed initial admission must be visible without a region callback");
    require(value(resolver.at({4, 4}), soundingDatum) == "12", "a polygon hole must exclude its sounding override");
    require(value(resolver.at({0, 0}), soundingDatum) == "23", "a point on a metadata edge must be covered");
    const SpatialMetadataResolver decimalEdge(store, *store.metadata(first), {0, -2, 2, -1});
    require(decimalEdge.complete() && value(decimalEdge.at({0.15, -1.5}), soundingDatum) == "23",
            "longitude normalization must preserve the closure of ordinary decimal-coordinate polygons");
    const SpatialMetadataResolver easternSeam(store, *store.metadata(first), {178.9, -5.6, 179.1, -5.4});
    const SpatialMetadataResolver westernSeam(store, *store.metadata(first), {-179.1, -5.6, -178.9, -5.4});
    const SpatialMetadataResolver greenwich(store, *store.metadata(first), {-0.1, -5.6, 0.1, -5.4});
    require(easternSeam.complete() && westernSeam.complete() && greenwich.complete() &&
            value(easternSeam.at({179, -5.5}), soundingDatum) == "23" &&
            value(westernSeam.at({-179, -5.5}), soundingDatum) == "23" &&
            value(greenwich.at({0, -5.5}), soundingDatum) == "12" && greenwich.regions().empty(),
            "a wide dateline polygon must be admitted in either local seam window, outside Greenwich");

    const auto conflict = resolver.at({7, 7});
    const auto& datums = field(conflict, soundingDatum);
    require(!datums.value() && datums.ambiguous && datums.observations.size() == 2 &&
            datums.observations.front().record && datums.observations.front().ordinal,
            "overlap must expose both exact source records without selecting a datum");

    ChartFeature bridge;
    bridge.sourceId = "bridge";
    bridge.sourceType = "BRIDGE";
    bridge.sourceAttributes = {{"VERCLR", 14.0}, {"VERDAT", std::int64_t{30}}};
    const auto clearances = resolver.at({2, 2}, &bridge);
    require(value(clearances, soundingDatum) == "23" && value(clearances, elevationDatum) == "16" &&
            value(clearances, clearanceDatum) == "30" &&
            field(clearances, clearanceDatum).observations.front().method == MetadataMethod::explicitFeature,
            "an encoded clearance datum must stay independent of regional depth and height datums");

    ChartFeature sounding;
    sounding.sourceId = "observation";
    sounding.sourceType = "SOUNDG";
    sounding.sourceAttributes = {{"VERDAT", std::int64_t{30}}, {"QUASOU", std::int64_t{1}}};
    const auto sample = resolver.at({2, 2}, {.feature = &sounding, .depth = 8.0, .soundingCoordinate = true});
    require(value(sample, soundingDatum) == "23" && value(sample, bathymetricQuality) == "2" &&
            value(sample, surveyQuality) == "2" && value(sample, verticalMeasurementQuality) == "1" &&
            value(sample, surveyEnd) == "20250314" && value(sample, verticalAccuracy) == "0.5",
            "individual sounding resolution must separate survey, quality, and applicable datum sources");
    require(value(resolver.at({2, 2}, {.feature = &sounding, .depth = 35.0}), bathymetricQuality).empty(),
            "S-57 CATZOC maximum depth must be honored");

    const std::array points{GeoPoint{2, 2}, GeoPoint{4, 4}, GeoPoint{179.5, 0}, GeoPoint{-179.5, 0}, GeoPoint{0, 0}};
    const std::array<std::string_view, 5> expected{"23", "12", "23", "23", "23"};
    std::size_t visited{};
    resolver.batch(points, [&](std::size_t index, const SpatialMetadata& result) {
        require(index == visited && value(result, soundingDatum) == expected[index] && result.generation == first,
                "batched resolution lost point order, precise region, or generation identity");
        ++visited;
    });
    require(visited == points.size(), "batched resolution omitted a point");

    OGRLineString contour;
    contour.addPoint(4, -3);
    contour.addPoint(4.1, -3);
    unsigned portions{}, overridden{};
    require(resolver.visitGeometry(contour, [&](const OGRGeometry& piece, const SpatialMetadata& result) {
        ++portions;
        if (value(result, soundingDatum) != "23") return;
        ++overridden;
        OGREnvelope bounds;
        piece.getEnvelope(&bounds);
        require(bounds.MinX > 4.009 && bounds.MaxX < 4.021,
                "exact narrow datum intersection must stay within the metadata strip");
    }), "contour metadata segmentation did not complete");
    require(portions == 3 && overridden == 1, "two unsampled crossings of a narrow region must both split the contour");

    auto& field = fixture.features.front().attributes.front();
    field = {field.code, std::int64_t{5}};
    const DatasetVersionRef second{first.source, first.member, std::string(64, 'b')};
    const SpatialMetadataResolver updated(store, storeVersion(store, second, fixture), window);
    require(value(updated.at({2, 2}), soundingDatum) == "5" && value(resolver.at({2, 2}), soundingDatum) == "23" &&
            updated.at({2, 2}).generation == second && resolver.at({2, 2}).generation == first,
            "working metadata sets must retain their immutable generation after the catalogue changes");
}

void testS101(FeatureStore& store) {
    ChartDataset fixture;
    fixture.metadata.standard = EncStandard::s101;
    fixture.metadata.cell = "S101TEST";
    fixture.metadata.depthDatum = "23";
    fixture.features = {
        area("depth", "SoundingDatum", {0, 0, 3, 3}, {{"verticalDatum", std::int64_t{23}}}),
        area("height", "VerticalDatumOfData", {0, 0, 3, 3}, {{"verticalDatum", std::int64_t{16}}}),
        area("zone", "QualityOfBathymetricData", {0, 0, 3, 3},
            {{"zoneOfConfidence.categoryOfZoneOfConfidenceInData", std::int64_t{2}},
             {"depthRangeMinimumValue", 4.0}, {"depthRangeMaximumValue", 10.0}, {"fullSeafloorCoverageAchieved", true}}),
    };
    const DatasetVersionRef version{"offline", "s101", std::string(64, 'c')};
    const SpatialMetadataResolver resolver(store, storeVersion(store, version, fixture), window);
    ChartFeature sounding;
    sounding.sourceId = "native-sounding";
    sounding.type = "Sounding";
    sounding.attributes = {{"sourceVerticalCrs", std::string{"Mean lower low water"}}};
    ChartFeature quality;
    quality.kind = RecordKind::information;
    quality.type = "SpatialQuality";
    quality.sourceId = "individual-quality";
    quality.attributes = {{"spatialAccuracy.horizontalPositionUncertainty.uncertaintyFixed", 2.0}};
    const std::array associated{quality};
    const auto native = resolver.at({2, 2}, {.feature = &sounding, .associated = associated, .depth = 8.0,
                                             .soundingCoordinate = true});
    require(value(native, soundingDatum) == "Mean lower low water" && value(native, elevationDatum) == "16" &&
            value(native, bathymetricQuality) == "2" && value(native, depthUnits) == "m" &&
            field(native, horizontalAccuracy).observations.front().method == MetadataMethod::associatedRecord,
            "native sounding Z, linked quality and normalized geographic quality must resolve separately");
    sounding.attributes.clear();
    const auto missing = resolver.at({2, 2}, {.feature = &sounding, .soundingCoordinate = true});
    require(!missing.value(soundingDatum) && field(missing, soundingDatum).incomplete,
            "a missing native Z reference must remain unknown despite underlying encoded geographic depth datum");
    ChartFeature contour;
    contour.type = "DepthContour";
    require(value(resolver.at({2, 2}, &contour), soundingDatum) == "23" &&
            value(resolver.at({4, 4}, &contour), soundingDatum).empty(),
            "native contour depths inherit covering metadata and may not extend it to uncovered areas");
}

void testIncompleteWorkingSet(FeatureStore& store) {
    auto fixture = s57Dataset();
    fixture.features.resize(1);
    const DatasetVersionRef disjoint{"offline", "disjoint", std::string(64, 'e')};
    const SpatialMetadataResolver hole(store, storeVersion(store, disjoint, fixture), {3.5, 3.5, 4.5, 4.5});
    require(hole.complete() && value(hole.at({4, 4}), soundingDatum) == "12",
            "successful non-intersection through a hole should preserve the dataset default");

    fixture.features.front().geometry = {1, 3, 0, 0, 0, 1, 0, 0};
    const DatasetVersionRef invalid{"offline", "unreadable", std::string(64, 'f')};
    const SpatialMetadataResolver unreadable(store, storeVersion(store, invalid, fixture), {3.5, 3.5, 4.5, 4.5});
    require(!unreadable.complete() && unreadable.at({4, 4}).incomplete && !unreadable.resourcePressure() &&
            value(unreadable.at({4, 4}), soundingDatum).empty(),
            "unreadable indexed WKB cannot establish that a spatial override is absent");

    auto withPayload = s57Dataset();
    withPayload.features.resize(1);
    auto& rich = withPayload.features.front();
    rich.attributes.push_back({"encodedText", std::vector<std::string>{std::string(96U << 10, 'A'),
                                                                       std::string(96U << 10, 'B')}});
    rich.sourceAttributes.push_back({"numbers", std::vector<std::int64_t>(4096, 7)});
    rich.links.push_back({RecordKind::information, "NauticalInformation", std::string(96U << 10, 'L'), {}, {}});
    withPayload.features.push_back(rich);
    withPayload.features.back().sourceId = "second-payload";
    const DatasetVersionRef payload{"offline", "payload", std::string(64, '1')};
    auto resources = std::make_shared<ResourceManager>(ResourceBudgets{.temporaryBytes = 512U << 10});
    const SpatialMetadataResolver bounded(store, storeVersion(store, payload, withPayload), {0, 0, 8, 8}, resources);
    require(!bounded.complete() && bounded.resourcePressure() && bounded.regions().size() == 1,
            "retained vectors, strings and links must be charged against the resident working set");
}

void testLinearSurveyWorkingSet(FeatureStore& store) {
    auto fixture = s57Dataset();
    fixture.features.resize(1);
    OGRLineString survey;
    for (int i = 0; i < 1100; ++i) survey.addPoint(i / 200.0, 2.0);
    ChartFeature passage;
    passage.sourceType = "M_SREL";
    passage.bounds = FeatureBounds{0, 2, 5.495, 2};
    passage.geometry.resize(survey.WkbSize());
    require(static_cast<const OGRGeometry&>(survey).exportToWkb(wkbNDR, passage.geometry.data(), wkbVariantIso) == OGRERR_NONE,
            "cannot encode a passage survey line");
    for (unsigned i = 0; i < 4; ++i) {
        passage.sourceId = "survey-" + std::to_string(i);
        fixture.features.insert(fixture.features.begin(), passage);
    }
    const DatasetVersionRef version{"offline", "passage-survey", std::string(64, '2')};
    auto resources = std::make_shared<ResourceManager>(ResourceBudgets{.temporaryBytes = 1024U << 10});
    const SpatialMetadataResolver resolver(store, storeVersion(store, version, fixture), {0, 0, 8, 8}, resources);
    require(resolver.complete() && !resolver.resourcePressure() && resolver.regions().size() == 1 &&
            value(resolver.at({2, 2}), soundingDatum) == "23",
            "skipped passage surveys must release working memory before the following polygon");

    const auto budget = resources->snapshot();
    auto held = resources->tryReserve(ResourceKind::query, budget.budget.temporaryBytes - budget.temporaryBytes);
    require(held.has_value(), "could not exhaust the geometry working budget for the fixture");
    require(!resolver.visitGeometry(survey, [](const OGRGeometry&, const SpatialMetadata&) {}) &&
            resolver.resourcePressure(), "partition admission failure must be visible without a region callback");
}

void benchmark(FeatureStore& store, const std::shared_ptr<ResourceManager>& resources) {
    using Clock = std::chrono::steady_clock;
    constexpr int side = 20;
    constexpr int repetitions = 100;
    auto fixture = s57Dataset();
    fixture.features.clear();
    std::vector<GeoPoint> points;
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            const auto west = x * 0.1;
            const auto south = y * 0.1;
            fixture.features.push_back(area(std::to_string(points.size()), "M_SDAT",
                {west, south, (x + 1) * 0.1, (y + 1) * 0.1}, {{"VERDAT", std::int64_t{23}}}));
            points.push_back({west + 0.05, south + 0.05});
        }
    }
    const DatasetVersionRef version{"offline", "benchmark", std::string(64, 'd')};
    auto dataset = storeVersion(store, version, fixture);
    fixture.features.clear();
    const auto start = Clock::now();
    const SpatialMetadataResolver resolver(store, std::move(dataset), {0, 0, 2, 2}, resources);
    require(resolver.complete() && resolver.regions().size() == points.size(),
            "benchmark opened " + std::to_string(resolver.regions().size()) + " of " + std::to_string(points.size()) +
            " regions (complete " + std::to_string(resolver.complete()) + ')');
    const auto loaded = Clock::now();
    std::size_t resolved{};
    for (int pass = 0; pass < repetitions; ++pass) {
        resolver.batch(points, [&](std::size_t, const SpatialMetadata& result) {
            resolved += value(result, soundingDatum) == "23";
        });
    }
    const auto sampled = Clock::now();
    std::size_t pieces{};
    for (int pass = 0; pass < repetitions; ++pass) {
        OGRLineString line;
        const auto latitude = (pass % side) * 0.1 + 0.05;
        line.addPoint(0, latitude);
        line.addPoint(2, latitude);
        require(resolver.visitGeometry(line, [&](const OGRGeometry&, const SpatialMetadata&) { ++pieces; }),
                "benchmark contour partition failed");
    }
    const auto partitioned = Clock::now();
    require(resolved == repetitions * points.size() && pieces == repetitions * side,
            "benchmark produced the wrong datum membership or geometry partition");
    const auto seconds = [](auto elapsed) { return std::chrono::duration<double>(elapsed).count(); };
    const auto usage = resources->snapshot();
    rusage process{};
    getrusage(RUSAGE_SELF, &process);
    std::cout << "Indexed regions " << points.size() << ", working-set load " << seconds(loaded - start) * 1000 << " ms\n"
              << "Batched point lookups " << resolved << ", " << resolved / seconds(sampled - loaded) << " points/s\n"
              << "Contour partitions " << repetitions << ", " << repetitions / seconds(partitioned - sampled)
              << " contours/s, " << pieces << " total pieces\n"
              << "Peak managed CPU " << usage.peakCpuBytes / 1024 << " KiB, process RSS "
              << process.ru_maxrss << " KiB\n";
}

} // namespace

int main(int argc, char** argv) {
    auto path = (std::filesystem::temp_directory_path() / "spatial-metadata-XXXXXX").string();
    if (!mkdtemp(path.data())) return 1;
    int result{};
    try {
        const auto resources = std::make_shared<ResourceManager>();
        FeatureStore store(std::filesystem::path(path) / "features.sqlite", FeatureStore::Mode::readWrite,
                           {.resources = resources});
        if (argc == 2 && std::string_view(argv[1]) == "--benchmark") {
            benchmark(store, resources);
        } else {
            require(argc == 1, "usage: spatial-metadata-tests [--benchmark]");
            testS57(store);
            testS101(store);
            testIncompleteWorkingSet(store);
            testLinearSurveyWorkingSet(store);
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    std::filesystem::remove_all(path);
    return result;
}
