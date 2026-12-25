/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/cache_pruning.hpp"
#include "charts/cached_coverage.hpp"
#include "charts/chart_plan.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/pack_inventory.hpp"
#include "downloader/chart_provider.hpp"
#include "cache/cache_paths.hpp"
#include "cache/freshness.hpp"
#include "noaa/noaa_catalog.hpp"
#include "sqlite/sqlite.hpp"

#include <algorithm>
#include <array>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {

using namespace chart;

void expect(bool value, const char* failure) {
    if (!value) throw std::runtime_error(failure);
}

std::vector<Point> ring(Bounds bounds) {
    return {{bounds.west, bounds.south}, {bounds.east, bounds.south},
            {bounds.east, bounds.north}, {bounds.west, bounds.north}};
}

void testCoverage() {
    const Bounds extent{0, 0, 6, 6};
    const Bounds hole{2, 2, 4, 4};
    const std::array holes{ring(hole)};
    const auto base = geographicPolygon(ring(extent), holes);
    const auto exclusion = geographicPolygon(ring(hole), {}, true);
    auto candidates = std::array{
        CoverageCandidate{"base", 2, {extent}, 0, true, {base}},
        CoverageCandidate{"gap", 4, {hole}, 1, true, {geographicPolygon(ring(hole))}},
        CoverageCandidate{"hidden", 4, {{0.2, 0.2, 1.2, 1.2}}, 0, true,
                           {geographicPolygon(ring({0.2, 0.2, 1.2, 1.2}))}},
    };
    const CoverageRequest view{extent, 2, 0.1};
    const std::vector<std::string> expected{"base", "gap"};
    expect(selectCoverage(view, candidates).charts == expected,
           "A finer cell must fill the hole while redundant cells stay out");
    candidates[0].polygons = {geographicPolygon(ring(extent)), exclusion};
    std::ranges::reverse(candidates);
    expect(selectCoverage(view, candidates).charts == expected,
           "No-data exclusion polygons and load order must preserve the same selection");

    const std::array crossing{Point{179, -1}, Point{-179, -1}, Point{-179, 1}, Point{179, 1}};
    const auto antimeridian = geographicPolygon(crossing);
    expect(antimeridian.envelope.east - antimeridian.envelope.west == 2,
           "The dateline polygon should span two degrees");
    const std::array adjacent{CoverageCandidate{"dateline", 2, {antimeridian.envelope}, 0, true, {antimeridian}}};
    expect(selectCoverage({{-180, -1, -178, 1}, 2, 0.1}, adjacent).charts ==
               std::vector<std::string>{"dateline"}, "A wrapped viewport must select the coverage polygon");
}

void testCachedCoverage(const std::filesystem::path& cache) {
    namespace fs = std::filesystem;
    const auto noaa = cache / "noaa";
    fs::create_directories(noaa);
    std::ofstream(noaa / "catalog-v1.txt") << "NOAA-ENC-COVERAGE-1 1\nUS4GAPAA 2 2 4 4\n";
    expect(cachedChartCoverage(cache, {}).empty(), "A catalogue entry alone must not create a cached outline");
    const auto zip = noaa / "US4GAPAA.zip";
    std::ofstream(zip).put('\n');
    const auto advertised = cachedChartCoverage(cache, {});
    expect(advertised.size() == 1 && advertised.front().front() == GeoPoint{2, 2},
           "A cached archive uses the published coverage when no installed revision exists");

    InventoryRevision prepared;
    prepared.identity = prepared.cell.cell = "US4GAPAA";
    prepared.cell.provider = ChartProvider::noaa;
    prepared.cell.source = zip;
    prepared.cell.fingerprint = "prepared";
    prepared.status = InventoryStatus::prepared;
    const std::array triangle{Point{2, 2}, Point{3, 2}, Point{2, 3}};
    prepared.polygons = {geographicPolygon(triangle)};
    expect(InventoryStore(cache / "chart-inventory.sqlite").activate("installed", prepared, {}),
           "Publish prepared exact ENC coverage");
    const auto exact = cachedChartCoverage(cache, {});
    expect(exact.size() == 1 && exact.front().size() == 4, "Exact cached coverage replaces the advertised extent");
    ChartProviderSelection providers;
    providers.set(ChartProvider::noaa, false);
    expect(cachedChartCoverage(cache, {}, {}, nullptr, providers).empty(),
           "Hidden NOAA coverage leaked through the installed, catalogue or archive path");
    const auto edge = cachedChartCoverage(cache, Bounds{2.1, 1.9, 2.2, 2.1});
    expect(edge.size() == 1 && edge.front().size() == 2 && edge.front().front().latitude == 2 &&
               edge.front().back().latitude == 2, "A close view clips the visible edge without drawing the crop box");
    fs::remove(zip);
    expect(cachedChartCoverage(cache, {}).empty(), "An inventory entry without cached source files must not be drawn");
}

void testInventoryValues(const std::filesystem::path& root) {
    const auto roundTrip = []<typename Id>(Id) {
        const auto names = spellings(Id{});
        for (std::size_t i = 0; i < names.size(); ++i) {
            const auto code = static_cast<Id>(i);
            const InventoryValue<Id> known(code);
            expect(known.text() == names[i] && known.empty() == (i == 0), "Lost enum spelling");
            InventoryValue<Id> decoded;
            decoded = known.text();
            expect(decoded.code() == code, "Duplicate or unreachable inventory enum");
        }
    };
    roundTrip(ChartProducer{});
    roundTrip(InventoryStandard{});
    roundTrip(HorizontalCrs{});
    roundTrip(MeasurementUnit{});
    InventoryProducer producer;
    InventoryProduct product;
    producer = "© OpenStreetMap contributors";
    product = chartProvider(ChartProvider::openseamap).product;
    expect(producer == osea::Producer::OpenStreetMap && product == osea::Product::EuropeanCharts,
           "OSM cache value lost its upstream type");
    producer = "";
    product = "";
    expect(producer == ChartProducer::empty && product == InventoryStandard::empty,
           "Empty values must not become provider codes");

    InventoryRevision local;
    local.identity = local.cell.cell = "LOCAL";
    local.cell.fingerprint = "local";
    local.cell.provider = ChartProvider::local;
    local.cell.coverage = {{0, 0, 1, 1}};
    {
        NameScope scope;
        local.producer = std::string("Hydrografía / 海図 / خرائط");
        local.standard = "S-101 extension";
        local.horizontalCrs = "EPSG:3006";
        local.soundingUnits = "m";
        local.elevationUnits = "local unit";
    }
    const auto path = root / "inventory-values.sqlite";
    {
        InventoryStore store(path);
        expect(store.activate("installed", local, {}), "Local publication failed");
        auto official = local;
        official.identity = official.cell.cell = "OFFICIAL";
        official.cell.fingerprint = "other";
        official.producer = ChartProducer::bsh;
        official.standard = InventoryStandard::s57;
        official.horizontalCrs = HorizontalCrs::epsg4326;
        official.elevationUnits = "";
        expect(store.activate("installed", official, {}), "Known producer publication failed");
    }
    const auto rows = InventoryStore(path).candidates("installed", {0, 0, 1, 1});
    expect(rows.size() == 2 && !rows[0].producer.code() && rows[0].producer == local.producer &&
           rows[0].standard == "S-101 extension" && rows[0].horizontalCrs == "EPSG:3006" &&
           rows[0].soundingUnits == MeasurementUnit::metres && rows[0].elevationUnits == "local unit" &&
           rows[1].producer == ChartProducer::bsh && rows[1].standard == InventoryStandard::s57 &&
           rows[1].horizontalCrs == HorizontalCrs::epsg4326 && rows[1].elevationUnits.empty(),
           "A cached enum or local spelling changed across statement reset or close");
}

void testGeneration(const std::filesystem::path& root) {
    const auto path = root / "inventory.sqlite";
    InventoryRevision a;
    a.identity = a.cell.cell = "US5TEST";
    a.cell.source = "fixture.zip";
    a.cell.fingerprint = "old";
    a.cell.edition = "1";
    a.cell.coverage = {{179, -1, 181, 1}};
    a.polygons = {geographicPolygon(ring(a.cell.coverage.front()))};
    a.status = InventoryStatus::prepared;
    a.quality = CoverageQuality::cellPolygon;
    InventoryStore store(path);
    expect(store.activate("installed", a, {}), "Install a validated fixture generation");
    auto b = a;
    b.cell.fingerprint = "new";
    b.cell.edition = "2";
    expect(!store.activate("installed", b, "superseded"), "Reject a stale job before it can publish");
    std::stop_source stopped;
    stopped.request_stop();
    bool interrupted = false;
    try {
        (void)store.activate("installed", b, "old", stopped.get_token());
    } catch (const std::runtime_error&) {
        interrupted = true;
    }
    expect(interrupted && store.active("installed", a.identity)->cell.fingerprint == "old",
           "An interrupted revision must leave the previous generation active");
    expect(store.activate("installed", b, "old"), "Activate the fully validated replacement");
    InventoryStore reader(path);
    const auto supersededToken = reader.active("installed", a.identity)->publication;
    const auto indexed = reader.candidates("installed", {-180, -1, -179, 1});
    expect(indexed.size() == 1 && indexed.front().cell.edition == "2" && indexed.front().polygons.size() == 1,
           "A second connection should recover the active revision with dateline coverage");
    expect(store.rollback("installed", a.identity, "new") &&
               reader.active("installed", a.identity)->cell.fingerprint == "old",
           "Rollback should restore the previous generation for existing readers");
    auto replacement = a;
    replacement.cell.fingerprint = std::string(64, 'a');
    replacement.generationManifest = "new.manifest";
    replacement.polygons.clear();
    replacement.cell.coverage.clear();
    const auto shell = geographicPolygon(ring(a.polygons.front().envelope));
    const auto mask = geographicPolygon(ring({179.1, -0.2, 179.3, 0.2}), {}, true);
    const auto previous = reader.active("installed", a.identity)->publication;
    bool replayFailed = false;
    try {
        (void)store.activateGeneration(replacement, previous, {}, [&](const CoveragePartConsumer& consume) {
            consume(shell.envelope, shell.wkb, shell.exclusion);
            throw std::runtime_error("Coverage staging read failed");
        });
    } catch (const std::runtime_error&) {
        replayFailed = true;
    }
    expect(replayFailed && reader.active("installed", a.identity)->publication == previous,
           "Keep the active revision when replay fails after inserting a coverage part");
    expect(store.activateGeneration(replacement, previous, {}, [&](const CoveragePartConsumer& consume) {
        consume(shell.envelope, shell.wkb, shell.exclusion);
        consume(mask.envelope, mask.wkb, mask.exclusion);
    }), "Activate a generation with exact streamed coverage");
    const auto current = reader.active("installed", a.identity);
    expect(current && current->polygons.size() == 2 && current->polygons[0].wkb == shell.wkb &&
               current->polygons[1].wkb == mask.wkb && current->polygons[1].exclusion &&
               current->cell.coverage.size() == 1,
           "Read streamed shells and exclusions with their original WKB");
    const auto metadata = reader.active("installed", a.identity, /*includeCoverage=*/false);
    expect(metadata && metadata->publication == current->publication && metadata->polygons.empty() &&
               metadata->cell.coverage.empty(),
           "Read the active generation token without loading coverage");
    const auto spatial = reader.candidates("installed", {-180, -1, -179, 1});
    expect(spatial.size() == 1 && spatial.front().polygons.size() == 2,
           "Keep spatial selection indexed for streamed coverage");
    const auto bounds = reader.candidates("installed", {-180, -1, -179, 1}, {}, InventoryCoverage::bounds);
    const auto keys = reader.candidates("installed", {-180, -1, -179, 1}, {}, InventoryCoverage::none);
    expect(bounds.size() == 1 && bounds[0].cell.coverage.size() == 1 && bounds[0].polygons.empty() &&
               keys.size() == 1 && keys[0].publication == current->publication && keys[0].cell.coverage.empty(),
           "Bounds-only query loaded exclusions or lost the snapshot");
    auto stale = b;
    stale.cell.fingerprint = std::string(64, 'b');
    stale.generationManifest = "stale.manifest";
    expect(current && current->publication > supersededToken && !store.activateGeneration(stale, supersededToken),
           "Rollback reused a publication token and accepted an older background job");

    store.refreshCatalogue("remote", "first", [&] {
        reader.replaceCatalogue("remote", "first", std::array{a});
        return std::vector{b};
    });
    store.refreshCatalogue("remote", "first", []() -> std::vector<InventoryRevision> {
        throw std::logic_error("Unchanged provider built revision vector");
    });
    expect(reader.active("remote", a.identity)->cell.fingerprint == "old", "Skipped transactional recheck");
    try {
        store.replaceCatalogue("remote", "second", std::array{b}, stopped.get_token());
        throw std::logic_error("Cancelled catalogue should not publish");
    } catch (const std::runtime_error&) {
        expect(reader.active("remote", a.identity)->cell.fingerprint == "old",
               "Interrupted catalogue replacement must keep the previous index");
    }
}

void testMixedViewport(const std::filesystem::path& root) {
    const auto downloads = root / "noaa";
    std::filesystem::create_directories(downloads);
    {
        std::ofstream catalog(downloads / "catalog-v1.txt");
        catalog << "NOAA-ENC-COVERAGE-1 2\nUS4GAPAA 2 2 4 4\nUS4DUPAA 0 0 1 1\n";
    }
    for (const auto* archive : {"US4GAPAA.zip", "US4DUPAA.zip"}) {
        std::ofstream(downloads / archive).put('\n');
    }

    InventoryRevision local;
    local.cell.source = root / "collection.zip";
    local.cell.member = "US2LOCXX.000";
    local.cell.cell = "US2LOCXX";
    local.cell.usageBand = 2;
    local.cell.fingerprint = "prepared-local-edition";
    local.identity = local.cell.id();
    local.quality = CoverageQuality::cellPolygon;
    local.status = InventoryStatus::prepared;
    const Bounds bounds{0, 0, 6, 6};
    local.cell.coverage = {bounds};
    const std::array holes{ring({2, 2, 4, 4})};
    local.polygons = {geographicPolygon(ring(bounds), holes)};
    InventoryStore store(root / "chart-inventory.sqlite");
    expect(store.activate("installed", local, {}), "Install the prepared local cell with a coverage hole");

    const std::array sources{local.cell};
    const NoaaViewport viewport{{0, 0, 6, 6}, 2, {}, {}};
    const auto mixed = chartCellsForViewportAndNearby(viewport, sources, root, true, false, true, {}, 0);
    expect(mixed.visible.size() == 2 &&
               std::ranges::find(mixed.visible, local.cell.id()) != mixed.visible.end() &&
               std::ranges::find(mixed.visible, "US4GAPAA") != mixed.visible.end(),
           "Use a NOAA cell only for the hole in installed local coverage");

    const NoaaViewport insideHole{{2.5, 2.5, 3.5, 3.5}, 2, {}, {}};
    const auto localOnly = chartCellsForViewportAndNearby(insideHole, sources, root, false, false, true, {}, 0);
    expect(localOnly.visible.empty(), "Do not activate local coverage when the view lies in a no-data hole");

    auto updated = sources;
    updated.front().fingerprint = "unprepared-local-edition";
    const auto replaced = chartCellsForViewportAndNearby(insideHole, updated, root, false, false, true, {}, 0);
    expect(replaced.visible == std::vector{local.cell.id()},
           "An unprepared local edition must use its discovery bounds until its own coverage is available");
}

void testFreshness(const std::filesystem::path& root) {
    using namespace std::chrono_literals;
    const auto path = root / "fixture.zip";
    const auto saved = RefreshTime{3600s};
    writeRefreshStatus(path, {saved + 10s, saved, "provider unreachable"});
    const auto state = readRefreshStatus(path);
    expect(state.failure == "provider unreachable" && state.lastSuccess == saved,
           "A failed check must preserve the last successful time");
    expect(!state.due({5s, 30s, {}}, saved + 20s) && state.due({5s, 30s, {}}, saved + 41s),
           "Age and retry backoff should both govern API reads");
    expect(state.due({0s, 30s, saved + 1s}, saved + 41s),
           "Manual refresh should check a previously installed object");
}

void testOfflineManifest(const std::filesystem::path& root) {
    const auto downloads = root / "noaa";
    std::filesystem::create_directories(downloads);
    std::ofstream(downloads / "catalog-v1.txt") << "NOAA-ENC-COVERAGE-1 1\nUS4GAPAA 2 2 4 4\n";
    InventoryRevision revision;
    revision.identity = revision.cell.cell = "US4GAPAA";
    revision.cell.provider = ChartProvider::noaa;
    revision.cell.source = downloads / "US4GAPAA.zip";
    revision.cell.fingerprint = std::string(64, 'a');
    revision.cell.usageBand = 4;
    revision.cell.coverage = {{2, 2, 4, 4}};
    revision.status = InventoryStatus::prepared;
    revision.generationManifest = "installed.manifest";
    InventoryStore store(root / "chart-inventory.sqlite");
    expect(store.activateGeneration(revision, 0), "Install an offline generation without a ZIP alias");
    const NoaaViewport viewport{{2.5, 2.5, 3.5, 3.5}, 4, {}, {}};
    expect(noaaCellsForViewport(viewport, root, false, true).empty(),
           "A missing manifest must not make a chart available");
    std::ofstream(root / revision.generationManifest).put('\n');
    const std::vector<std::string> expected{"US4GAPAA"};
    expect(noaaCellsForViewport(viewport, root, false, true) == expected &&
           noaaCellsForViewportAndNearby(viewport, root, false, true, {}, 0).visible == expected,
           "Offline viewport planning must admit the published generation without a ZIP alias");
}

void testPackInventory(const std::filesystem::path& directory) {
    namespace fs = std::filesystem;
    const auto staging = directory / "build";
    for (const auto* name : {"noaa-east", "noaa-lakes-rivers"}) {
        const auto pack = staging / name / "20261221";
        fs::create_directories(pack / "noaa");
        InventoryStore inventory(pack / "chart-inventory.sqlite");
        InventoryRevision revision;
        revision.identity = revision.cell.cell = "US4GAPAA";
        revision.cell.provider = ChartProvider::noaa;
        revision.cell.source = pack / "noaa" / "US4GAPAA.zip";
        revision.cell.fingerprint = std::string(64, 'a');
        revision.cell.usageBand = 4;
        revision.cell.coverage = {{2, 2, 4, 4}};
        revision.status = InventoryStatus::prepared;
        revision.generationManifest = "installed.manifest";
        expect(inventory.activateGeneration(revision, 0), "Publish pack fixture generation");
        std::ofstream(pack / revision.generationManifest).put('\n');
    }
    {
        auto registry = sqlite::open((staging / "registry.sqlite").string().c_str(),
                                     SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        sqlite::execute(registry.get(),
            "CREATE TABLE active(id TEXT PRIMARY KEY,revision TEXT,manifest TEXT);"
            "CREATE TABLE footprints(n INTEGER PRIMARY KEY,id TEXT);"
            "CREATE VIRTUAL TABLE extent USING rtree(n,w,e,s,north);"
            "INSERT INTO footprints VALUES(1,'noaa-east'),(2,'noaa-lakes-rivers');"
            "INSERT INTO extent VALUES(1,2,4,2,4),(2,2,4,2,4);"
            "INSERT INTO active VALUES('noaa-east','20261221','{\"version\":2}'),"
            "('noaa-lakes-rivers','20261221','{\"version\":2}');");
    }
    const auto root = directory / u8"航海 charts";
    fs::rename(staging, root);
    setPackRoot(root);
    expect(chartPackRoots().size() == 2, "Both relocated packs must be active");
    auto found = packedChart("US4GAPAA");
    expect(found && found->revision.cell.source == found->root / "noaa" / "US4GAPAA.zip",
           "Pack source must resolve relative to the new installation");
    const NoaaViewport viewport{{2.5, 2.5, 3.5, 3.5}, 4, {}, {}};
    const auto writable = directory / "empty";
    expect(noaaCellsForViewport(viewport, writable, false, true) == std::vector<std::string>{"US4GAPAA"},
           "Offline pack viewport should deduplicate shared sheets without a writable catalogue");
    expect(!fs::exists(writable / "chart-inventory.sqlite"), "Pack selection created a local inventory");
    const auto saved = writable / "US4GAPAA.zip";
    const auto now = refreshNow();
    RefreshPolicy policy;
    policy.maxAge = std::chrono::hours(2);
    expect(reusePackedChart("US4GAPAA",{},saved,{},now), "Default pack reuse required an online check");
    expect(!reusePackedChart("US4GAPAA",{},saved,policy,now), "Unverified pack bypassed scheduled refresh");
    fs::create_directories(writable);
    writeRefreshStatus(saved,{now,now,{}});
    expect(reusePackedChart("US4GAPAA",{},saved,policy,now), "Fresh NOAA check was repeated");
    expect(!reusePackedChart("US4GAPAA",{},saved,policy,now+policy.maxAge), "Expired NOAA check skipped");
    writeRefreshStatus(saved,{now,{},"temporary failure"});
    expect(reusePackedChart("US4GAPAA",{},saved,policy,now), "Pack fallback ignored retry cooldown");
    expect(!reusePackedChart("US4GAPAA",{},saved,policy,now+policy.retryAfter), "Pack blocked retry");
    setPackRoot({});
    expect(!packedChart("US4GAPAA"), "Deactivated packs remained visible");
}

void testArtifactPath(const std::filesystem::path& root) {
    const auto dotted = root / "..features.sqlite";
    std::ofstream(dotted).put('\n');
    syncGenerationArtifact(dotted, root);
    bool rejected = false;
    try {
        syncGenerationArtifact(root / "../outside.sqlite", root);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    expect(rejected, "A generation artifact must not escape its cache root");
    syncGenerationDirectory(root, root);
    rejected = false;
    try {
        syncGenerationDirectory(root / "child/../..", root);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    expect(rejected, "A generation directory must not escape its cache root");
}

void testInvalidGenerationFiles(const std::filesystem::path& root) {
    using namespace std::chrono_literals;
    const DatasetVersionRef version{"fixture.zip", {}, std::string(64, 'c')};
    const auto bundle = root / generationDirectory / version.fingerprint;
    std::filesystem::create_directories(bundle);
    const InventoryStore inventory(root / "chart-inventory.sqlite");
    expect(::mkfifo(datasetGenerationLock(bundle).c_str(), 0600) == 0, "Create an invalid lease fixture");

    bool rejectedLease = false;
    try {
        const DatasetGeneration generation(root, version, {});
    } catch (const std::system_error&) {
        rejectedLease = true;
    }
    expect(rejectedLease, "Opening a generation must reject a pipe at its lease path");

    const auto artifact = bundle / "prepared.mesh";
    expect(::mkfifo(artifact.c_str(), 0600) == 0, "Create an invalid artifact fixture");
    bool rejectedArtifact = false;
    try {
        syncGenerationArtifact(artifact, root);
    } catch (const std::system_error&) {
        rejectedArtifact = true;
    }
    expect(rejectedArtifact, "Generation publication must reject a pipe at an artifact path");

    static_cast<void>(pruneCache(root, std::chrono::system_clock::now() + 48h));
    expect(std::filesystem::is_directory(bundle), "Pruning must skip a bundle without a valid lease file");
}

bool has(const InventoryLifecycle& result, const LifecycleState& state, std::string_view configuration = {}) {
    return std::ranges::any_of(result.observations, [&](const auto& item) {
        return item.state == state && item.configuration == configuration;
    });
}

void testBulkPublication(const std::filesystem::path& root) {
    InventoryStore store(root / "bulk.sqlite");
    InventoryRevision cell;
    cell.identity = cell.cell.cell = "bulk";
    cell.cell.fingerprint.assign(64, 'a');
    cell.status = InventoryStatus::prepared;
    cell.generationManifest = "bulk.manifest";
    std::ofstream(root / "bulk.mesh") << "chart";
    const std::array<InventoryObservation, 9> states{{
        {ActivationState::staged}, {SourceAvailability::local}, {IngestionState::queued},
        {IngestionState::running}, {IngestionState::indexed}, {PortrayalState::queued, "day"},
        {PortrayalState::preparing, "day"}, {PortrayalState::prepared, "day", {}, "bulk.mesh", 5},
        {ActivationState::validated, {}, {}, cell.generationManifest}}};
    bool interrupted = false;
    try {
        (void)store.activateGeneration(cell, 0, {}, [](const CoveragePartConsumer&) {
            throw std::runtime_error("interrupted coverage");
        }, states);
    } catch (const std::runtime_error&) {
        interrupted = true;
    }
    expect(interrupted && store.lifecycle("installed", cell.identity).empty(),
           "A failed publication must roll back its observations");
    expect(store.activateGeneration(cell, 0, {}, {}, states), "Retry a complete publication");
    const auto status = store.lifecycle("installed", cell.identity);
    expect(status.size() == 1 && has(status.front(), ActivationState::active) &&
           has(status.front(), IngestionState::indexed) && has(status.front(), PortrayalState::prepared, "day"),
           "Publish completed work with the head");
    for (const char version : {'b', 'c'}) {
        const auto previous = store.active("installed", cell.identity)->publication;
        cell.cell.fingerprint.assign(64, version);
        expect(!store.activateGeneration(cell, 0, {}, {}, states), "Reject a stale bulk publication");
        expect(store.activateGeneration(cell, previous, {}, {}, states), "Rotate bulk publication");
    }
    expect(!store.generationProtected(std::string(64, 'a')) && store.generationProtected(std::string(64, 'b')) &&
           store.rollback("installed", cell.identity, cell.cell.fingerprint) &&
           store.active("installed", cell.identity)->cell.fingerprint == std::string(64, 'b'),
           "Keep the immediate rollback after displacing an older generation");
}

void testUnknownPublisherCurrency(const std::filesystem::path& root) {
    const auto path = root / "raster-lifecycle.sqlite";
    const InventoryGenerationKey request{"installed", "peru:2235", {}};
    {
        InventoryStore inventory(path);
        inventory.recordState(request, {SourceFreshness::updateAvailable});
        inventory.recordState(request, {SourceFreshness::publisherCurrencyUnknown, {},
                                        "The publisher catalogue does not report chart currency"});
    }
    InventoryStore inventory(path);
    const auto records = inventory.lifecycle(request.collection, request.identity);
    expect(records.size() == 1 && has(records.front(), SourceFreshness::publisherCurrencyUnknown) &&
           lifecycleStateName(SourceFreshness::publisherCurrencyUnknown) == "publisher-currency-unknown",
           "A checked and installed raster source can still have unknown publisher currency");
}

std::map<std::string, std::string> storedSources(const std::filesystem::path& cache) {
    auto db = sqlite::open((cache / "chart-inventory.sqlite").string().c_str(), SQLITE_OPEN_READONLY);
    sqlite::Statement rows(db.get(), "SELECT identity, source FROM revision");
    std::map<std::string, std::string> sources;
    while (rows.row()) sources[rows.text(0)] = rows.text(1);
    return sources;
}

// Sources inside the cache are stored relative to it, through any spelling
// of the cache directory. Sources elsewhere stay absolute.
void testPortableSources(const std::filesystem::path& root) {
    namespace fs = std::filesystem;
    const auto cache = root / "portable";
    fs::create_directories(cache / "noaa");
    InventoryRevision inside;
    inside.identity = inside.cell.cell = "US5PORT1";
    inside.cell.provider = ChartProvider::noaa;
    inside.cell.source = cache / "noaa" / "US5PORT1.zip";
    inside.cell.fingerprint.assign(64, 'a');
    inside.status = InventoryStatus::prepared;
    inside.generationManifest = "dataset-generations/portable.manifest";
    auto outside = inside;
    outside.identity = "local";
    outside.cell.provider = ChartProvider::local;
    outside.cell.source = root / "local-charts" / "harbour.zip";
    outside.cell.fingerprint.assign(64, 'b');
    {
        InventoryStore store(cache / "chart-inventory.sqlite");
        expect(store.activateGeneration(inside, 0) && store.activateGeneration(outside, 0), "Install portable sources");
    }
    const auto link = root / "portable-link";
    fs::create_directory_symlink(cache, link);
    auto linked = inside;
    linked.identity = linked.cell.cell = "US5PORT2";
    linked.cell.source = link / "noaa" / "US5PORT2.zip";
    linked.cell.fingerprint.assign(64, 'c');
    {
        InventoryStore store(link / "chart-inventory.sqlite");
        expect(store.activateGeneration(linked, 0), "Install a source named through a link to the cache");
    }
    auto sources = storedSources(cache);
    expect(sources["US5PORT1"] == "noaa/US5PORT1.zip" && sources["US5PORT2"] == "noaa/US5PORT2.zip" &&
           sources["local"] == portablePathText(outside.cell.source),
           "Store cache sources relative to the cache and other sources absolutely");

    // "link/.." names the parent of the link's target, not of the link.
    fs::create_directories(root / "targets" / "child");
    fs::create_directory_symlink(root / "targets" / "child", root / "child-link");
    const auto parented = root / "child-link" / ".." / "parented";
    auto beside = inside;
    beside.identity = beside.cell.cell = "US5PORT3";
    beside.cell.source = parented / "noaa" / "US5PORT3.zip";
    {
        InventoryStore store(parented / "chart-inventory.sqlite");
        expect(store.activateGeneration(beside, 0) &&
               store.active("installed", "US5PORT3")->cell.source ==
                   fs::canonical(root / "targets" / "parented") / "noaa" / "US5PORT3.zip",
               "Resolve a cache named through a link's parent where the link leads");
    }

    const auto unpacked = root / "unpacked";
    fs::rename(cache, unpacked);
    {
        const InventoryStore store(unpacked / "chart-inventory.sqlite");
        expect(store.active("installed", "US5PORT1")->cell.source == fs::canonical(unpacked) / "noaa" / "US5PORT1.zip" &&
               store.active("installed", "local")->cell.source == outside.cell.source,
               "Resolve cache sources in the directory the cache moved to");
    }

    // Schema 4 stored absolute sources and is not read.
    {
        auto db = sqlite::open((unpacked / "chart-inventory.sqlite").string().c_str(), SQLITE_OPEN_READWRITE);
        sqlite::execute(db.get(), "PRAGMA user_version=4");
    }
    bool rejected = false;
    try {
        const InventoryStore store(unpacked / "chart-inventory.sqlite");
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    expect(rejected, "An inventory with absolute sources was accepted");
}

void testLifecycle(const std::filesystem::path& root) {
    const auto database = root / "lifecycle.sqlite";
    InventoryStore store(database);
    InventoryRevision initial;
    initial.identity = initial.cell.cell = "US5LIFE";
    initial.cell.provider = ChartProvider::noaa;
    initial.cell.source = root / "source.zip";
    initial.cell.fingerprint.assign(64, 'a');
    initial.cell.edition = "9";
    initial.cell.update = "3";
    initial.status = InventoryStatus::prepared;
    initial.generationManifest = "generation/manifest";
    initial.updateDate = "20260401";
    initial.qualitySummary = "ENC001=2";
    const InventoryGenerationKey first{"installed", initial.identity, initial.cell.fingerprint};
    store.recordState(first, {ActivationState::staged});
    store.recordState(first, {IngestionState::queued});
    store.recordState(first, {IngestionState::running});
    store.recordState(first, {IngestionState::indexed});
    store.recordState(first, {PortrayalState::queued, "day"});
    store.recordState(first, {PortrayalState::preparing, "day"});
    std::ofstream(root / "day.mesh").put('\n');
    constexpr std::array<timespec, 2> meshTimes{{{1'700'000'100, 0}, {1'700'000'000, 0}}};
    expect(::utimensat(AT_FDCWD, (root / "day.mesh").c_str(), meshTimes.data(), 0) == 0,
           "Set distinct modification and access timestamps for the mesh fixture");
    store.recordState(first, {PortrayalState::prepared, "day", {}, "day.mesh", 1});
    store.recordState(first, {PortrayalState::queued, "night"});
    store.recordState(first, {PortrayalState::failed, "night", "Source color table missing"});
    store.recordState(first, {AccessState::authorizationRequired});
    store.recordState(first, {AccessState::authorized});
    try {
        store.recordState(first, {IngestionState::running});
        throw std::logic_error("A completed ingestion cannot go straight back to running");
    } catch (const std::invalid_argument&) {
    }
    try {
        static_cast<void>(store.activateGeneration(initial, 0));
        throw std::runtime_error("A merely staged chart must not activate");
    } catch (const std::logic_error&) {
    }
    store.recordState(first, {ActivationState::validated});
    expect(store.activateGeneration(initial, 0), "Activate a validated lifecycle generation");
    const auto publication = store.active(first.collection, first.identity)->publication;
    const DatasetVersionRef version{initial.cell.source.string(), {}, first.fingerprint};
    store.recordRelief(version, {ReliefState::pending, "tile"});
    store.recordRelief(version, {ReliefState::partial, "tile"});
    auto status = store.lifecycle(first.collection, first.identity);
    expect(status.size() == 1 && status.front().revision->updateDate == initial.updateDate &&
        status.front().revision->qualitySummary == initial.qualitySummary && has(status.front(), ActivationState::active) &&
        has(status.front(), IngestionState::indexed) && has(status.front(), PortrayalState::prepared, "day") &&
        has(status.front(), PortrayalState::failed, "night") && has(status.front(), ReliefState::partial, "tile") &&
        has(status.front(), AccessState::authorized), "Independent states and portrayal variants survive publication");
    expect(status.front().lastAccess == meshTimes.front().tv_sec, "Report the mesh access time in the inventory");
    std::filesystem::remove(root / "day.mesh");
    expect(has(store.lifecycle(first.collection, first.identity).front(), PortrayalState::invalidated, "day"),
           "A pruned portrayal must no longer appear prepared");

    auto advertised = initial;
    advertised.status = InventoryStatus::advertised;
    const auto catalogueVersion = [&](std::string edition, std::string update) {
        advertised.cell.edition = std::move(edition);
        advertised.cell.update = std::move(update);
        advertised.cell.fingerprint = advertised.cell.edition + '-' + advertised.cell.update;
        store.replaceCatalogue("provider", advertised.cell.fingerprint, std::array{advertised});
        return store.lifecycle(first.collection, first.identity).front();
    };
    expect(has(catalogueVersion("8", "4"), SourceFreshness::unchecked), "An older catalogue edition is stale");
    expect(has(catalogueVersion("09", "03"), SourceFreshness::unchecked), "Leading zeroes preserve version equality");
    expect(has(catalogueVersion("9", "4"), SourceFreshness::updateAvailable), "Detect an update to the installed edition");
    expect(has(catalogueVersion("10", ""), SourceFreshness::updateAvailable), "Compare newer catalogue editions numerically");

    auto withdrawn = advertised;
    withdrawn.status = InventoryStatus::withdrawn;
    withdrawn.cell.fingerprint = "provider-notice";
    store.replaceCatalogue("provider", withdrawn.cell.fingerprint, std::array{withdrawn});
    expect(store.lifecycle("provider", first.identity).front().withdrawn &&
           store.lifecycle(first.collection, first.identity).front().withdrawn &&
           has(store.lifecycle(first.collection, first.identity).front(), SourceFreshness::unchecked) &&
           store.active(first.collection, first.identity)->publication == publication,
           "A provider withdrawal leaves the installed version intact");

    auto replacement = initial;
    replacement.cell.fingerprint.assign(64, 'b');
    replacement.cell.edition = "10";
    const InventoryGenerationKey second{first.collection, first.identity, replacement.cell.fingerprint};
    store.recordState(second, {ActivationState::staged});
    store.recordState(second, {ActivationState::validated});
    expect(!store.activateGeneration(replacement, 0), "Reject a stale writer");
    expect(store.activateGeneration(replacement, publication), "Publish the replacement version");
    status = store.lifecycle(first.collection, first.identity);
    expect(status.size() == 2 && has(status.front(), ActivationState::retired) &&
           has(status.back(), ActivationState::active), "Publication must retire the old version atomically");
    expect(store.rollback(first.collection, first.identity, second.fingerprint), "Restore the previous publication");
    status = store.lifecycle(first.collection, first.identity);
    expect(has(status.front(), ActivationState::active) && has(status.back(), ActivationState::failed),
           "Rollback must restore the old status and mark the failed publication");

    const auto child = ::fork();
    if (child == 0) {
        try {
            InventoryStore interrupted(database);
            interrupted.recordState(second, {ActivationState::staged});
            interrupted.recordState(second, {IngestionState::queued});
            interrupted.recordState(second, {IngestionState::running});
            interrupted.recordState(first, {PortrayalState::queued, "day"});
            interrupted.recordState(first, {PortrayalState::preparing, "day"});
            ::_exit(0);
        } catch (...) {
            ::_exit(1);
        }
    }
    int exitStatus{};
    expect(child > 0 && ::waitpid(child, &exitStatus, 0) == child && WIFEXITED(exitStatus) && WEXITSTATUS(exitStatus) == 0,
           "Simulate interruption before chart publication");
    status = store.lifecycle(first.collection, first.identity);
    expect(has(status.front(), ActivationState::active) && has(status.back(), ActivationState::failed) &&
           has(status.back(), IngestionState::cancelled), "Recover abandoned work without changing the active chart");
    expect(has(status.front(), PortrayalState::invalidated, "day"), "Recover an interrupted mesh preparation");
    std::ofstream(root / "day.mesh").put('\n');
    store.recordPreparedPortrayal(first, "day", "day.mesh");
    expect(has(store.lifecycle(first.collection, first.identity).front(), PortrayalState::prepared, "day"),
           "Successfully reopening a cached mesh restores its prepared state");
    {
        const DatasetGeneration held(root, {version.source, {}, second.fingerprint}, {});
        expect(has(store.lifecycle(second.collection, second.identity).back(), ActivationState::failed),
               "An abandoned generation may still have readers");
    }
    expect(has(store.lifecycle(second.collection, second.identity).back(), ActivationState::collectible),
           "Only an unreferenced, unleased generation is collectible");
    const auto lease = datasetGenerationLock(root / generationDirectory / second.fingerprint);
    std::filesystem::remove(lease);
    expect(::mkfifo(lease.c_str(), 0600) == 0, "Create an invalid lease for inventory inspection");
    expect(has(store.lifecycle(second.collection, second.identity).back(), ActivationState::failed),
           "An invalid lease file cannot confirm the generation is collectible");
    store.recordState(second, {IngestionState::queued});
    store.recordState(second, {IngestionState::running});
    store.recordState(second, {IngestionState::indexed});
    store.forgetGenerationObservations(first.fingerprint);
    store.forgetGenerationObservations(second.fingerprint);
    status = store.lifecycle(first.collection, first.identity);
    expect(status.size() == 1 && has(status.front(), IngestionState::indexed),
           "Collection must retain the active generation's observations");
}

} // namespace

int main() {
    auto directory = (std::filesystem::temp_directory_path() / "chart-inventory-test-XXXXXX").string();
    if (!mkdtemp(directory.data())) return 1;
    int status = 0;
    try {
        testCoverage();
        testCachedCoverage(std::filesystem::path(directory) / "coverage");
        testInventoryValues(directory);
        testGeneration(directory);
        testMixedViewport(std::filesystem::path(directory) / "mixed");
        testOfflineManifest(std::filesystem::path(directory) / "offline");
        testPackInventory(std::filesystem::path(directory) / "packs");
        testArtifactPath(directory);
        testInvalidGenerationFiles(std::filesystem::path(directory) / "invalid-generation");
        testFreshness(directory);
        testUnknownPublisherCurrency(directory);
        testPortableSources(directory);
        testLifecycle(directory);
        testBulkPublication(directory);
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        status = 1;
    }
    std::filesystem::remove_all(directory);
    return status;
}
