/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/chart_plan.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/inventory_store.hpp"
#include "noaa/freshness.hpp"
#include "noaa/noaa_catalog.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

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
    const InventoryStore reader(path);
    const auto supersededToken = reader.active("installed", a.identity)->publication;
    const auto indexed = reader.candidates("installed", {-180, -1, -179, 1});
    expect(indexed.size() == 1 && indexed.front().cell.edition == "2" && indexed.front().polygons.size() == 1,
           "A second connection should recover the active revision with dateline coverage");
    expect(store.rollback("installed", a.identity, "new") &&
               reader.active("installed", a.identity)->cell.fingerprint == "old",
           "Rollback should restore the previous generation for existing readers");
    auto c = a;
    c.cell.fingerprint = std::string(64, 'a');
    c.generationManifest = "new.manifest";
    expect(store.activateGeneration(c, reader.active("installed", a.identity)->publication),
           "Activate a new generation after rolling back its predecessor");
    const auto current = reader.active("installed", a.identity);
    b.cell.fingerprint = std::string(64, 'b');
    b.generationManifest = "stale.manifest";
    expect(current && current->publication > supersededToken && !store.activateGeneration(b, supersededToken),
           "Rollback reused a publication token and accepted an older background job");

    store.replaceCatalogue("remote", "first", std::array{a});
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
}

} // namespace

int main() {
    auto directory = (std::filesystem::temp_directory_path() / "chart-inventory-test-XXXXXX").string();
    if (!mkdtemp(directory.data())) return 1;
    int status = 0;
    try {
        testCoverage();
        testGeneration(directory);
        testMixedViewport(std::filesystem::path(directory) / "mixed");
        testOfflineManifest(std::filesystem::path(directory) / "offline");
        testArtifactPath(directory);
        testFreshness(directory);
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        status = 1;
    }
    std::filesystem::remove_all(directory);
    return status;
}
