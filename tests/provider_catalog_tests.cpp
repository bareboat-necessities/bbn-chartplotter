/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/usace_catalog.hpp"
#include "downloader/brazil_raster_catalog.hpp"
#include "raster/brazil_chart_inputs.hpp"
#include "core/navigation.hpp"
#include "downloader/peru_raster_catalog.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/inventory_store.hpp"
#include "charts/charts.hpp"

#include <cpl_conv.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <latch>
#include <stdexcept>
#include <thread>

namespace {

namespace fs = std::filesystem;
using namespace chart;

constexpr std::string_view header = R"(<IENCU37ProductCatalog>
    <Header><ref_spec_vers>1</ref_spec_vers></Header>
)";
constexpr std::string_view footer = "</IENCU37ProductCatalog>";

std::string cell(std::string_view id, std::string_view size, std::string_view coverage, std::string_view date,
                 std::string_view packageOrigin = "https://ienccloud.us") {
    return "<Cell><name>" + std::string(id) + R"(</name>
        <location><from>Former Lock</from><to>Engineers' Landing</to></location>
        <river_name>Test &amp; Branch</river_name>
        <area>)" + std::string(coverage) + R"(</area>
        <edition>10.12</edition>
        <shp_file><location>https://example.test/shapes.zip</location></shp_file>
        <s57_file><location>)" + std::string(packageOrigin) + "/ienc_s57/" + std::string(id) +
        ".zip</location><date_posted>" + std::string(date) +
        "</date_posted><time_posted>06:15</time_posted><file_size>" + std::string(size) +
        "</file_size></s57_file></Cell>";
}

void write(const fs::path& path, std::string_view contents) {
    std::ofstream output(path);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output << contents;
    output.close();
}

void expect(bool condition, std::string_view detail) {
    if (!condition) throw std::runtime_error(std::string(detail));
}

void rejects(const fs::path& path, std::string_view contents, std::string_view detail,
             std::vector<ProviderCell> (*parse)(const fs::path&, std::stop_token) = readUsaceCatalogue) {
    write(path, contents);
    bool rejected{};
    try {
        (void)parse(path, {});
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    expect(rejected, detail);
}

void testUsace(const fs::path& path) {
    constexpr auto coverage = "<west>-81</west><south>39</south><east>-80</east><north>40</north>";
    constexpr auto wrapped = "<west>178</west><south>37</south><east>-179</east><north>39</north>";
    const auto first = cell("U37ZZ001", "7.7 MB", coverage, "02/29/2024");
    const auto second = cell("U37ZZ010", "7. 7 MB", wrapped, "01/03/2025");
    const auto complete = std::string(header) + first + second + std::string(footer);
    write(path, complete);
    const auto result = readUsaceCatalogue(path);
    expect(result.size() == 2, "Both inland catalog cells must be read");
    const auto& chart = result.front();
    expect(chart.cell == "U37ZZ001" && chart.edition == "10" && chart.update == "12" &&
               chart.packageVersion == "10.12@2024-02-29T06:15", "Extract catalog identity and edition/update");
    expect(chart.issueDate == "2024-02-29" && chart.packageBytes == 7'700'000 &&
               chart.packageId == chart.cell && chart.packageUrl == "https://ienccloud.us/ienc_s57/U37ZZ001.zip",
           "Preserve posted date and acquisition metadata");
    expect(chart.title == "Test & Branch — Former Lock to Engineers' Landing" &&
               chart.coverage == std::vector<Bounds>{{-81, 39, -80, 40}} &&
               chart.compilationScale == 0 && chart.usage == 0,
           "Keep discovery bounds without fabricating scale or usage");
    expect(result.back().coverage == std::vector<Bounds>{{178, 37, 181, 39}} &&
               result.back().packageBytes == 0, "Unwrap dateline bounds and ignore unparseable size hints");

    auto secondDelivery = chart;
    secondDelivery.provider = ChartProvider::elwis;
    expect(chart.id() != secondDelivery.id(), "Cell names are provider qualified");
    expect(providerPackagePath(path, chart) != providerPackagePath(path, secondDelivery),
           "Unrelated providers must retain separate package artifacts");
    auto samePackage = chart;
    samePackage.cell = "U37ZZ002";
    expect(chart.id() != samePackage.id() &&
           providerPackagePath(path, chart) == providerPackagePath(path, samePackage),
           "Cells in one package share an artifact while keeping distinct identities");
    const auto cache = path.parent_path() / "cache";
    const auto catalogue = providerCataloguePath(cache, ChartProvider::usace);
    fs::create_directories(catalogue.parent_path());
    write(catalogue, complete);
    const auto cached = openProviderCatalogue(ChartProvider::usace, cache, {}, true, {});
    expect(cached->size() == 2 && cached->contains(chart.id()), "Offline startup uses the saved provider catalogue");
    InventoryStore store(cache / "test.sqlite");
    InventoryRevision advertised;
    advertised.identity = chart.id();
    advertised.cell = chart.inventoryCell(cache);
    advertised.cell.fingerprint = "test-fingerprint";
    store.replaceCatalogue("provider", "complete-1", std::span{&advertised, 1}, {}, true);
    store.replaceCatalogue("provider", "complete-2", {}, {}, true);
    const auto removed = store.active("provider", chart.id());
    expect(removed && removed->status == InventoryStatus::withdrawn,
           "A confirmed catalogue removal preserves the withdrawn identity");

    std::stop_source stopped;
    stopped.request_stop();
    bool canceled{};
    try {
        (void)readUsaceCatalogue(path, stopped.get_token());
    } catch (const std::runtime_error&) {
        canceled = true;
    }
    expect(canceled, "Catalog reads respond to cancellation");

    rejects(path, std::string(header) + first, "A truncated response must not yield a partial snapshot");
    rejects(path, std::string(header) + first + "<next>other-page</next>" + std::string(footer),
            "An unknown pagination element must not yield a partial snapshot");
    rejects(path, std::string(header) + first + first + std::string(footer), "Duplicate cells invalidate a snapshot");
    rejects(path, std::string(header) + first + cell("U37ZZ010", "", coverage, "02/29/2025") + std::string(footer),
            "A damaged cell must not silently disappear from a snapshot");
    rejects(path, std::string(header) + cell("U37ZZ001", "", coverage, "02/28/2025", "https://ienccloud.us.test") +
                  std::string(footer), "Packages must stay on the USACE distribution origin");
    rejects(path, "<html><body>Unavailable</body></html>", "A server error page must not look like an empty catalog");
    rejects(path, "<!DOCTYPE IENCU37ProductCatalog []>" + complete, "Catalogs must reject document type declarations");
    rejects(path, std::string(header) + first + "<Cell>" + std::string(1100, 'x') + "</Cell>" + std::string(footer),
            "An incomplete record must invalidate the snapshot");
    rejects(path, std::string(maxUsaceCatalogueBytes + 1, ' '), "Catalog size limits must apply before parsing");
}

void testBrazil(const fs::path& cache) {
    constexpr auto provider = ChartProvider::brasil;
    const auto stale = cache / "providers/brasil/catalog-v1.html";
    fs::create_directories(stale.parent_path());
    write(stale, "stale publisher catalogue");
    noteRefresh(stale, "obsolete publisher error");
    const RefreshPolicy refresh{.manualSince = refreshNow()};
    const auto catalogue = openProviderCatalogue(provider, cache, refresh, false, {});
    const auto download = openProviderDownloadCatalogue(provider, cache, refresh, false, {});
    const auto bundle = brazilRasterSnapshotPath(cache);
    expect(chartProvider(provider).catalogUrl.empty() && !chartProvider(provider).readCatalogue &&
               providerCataloguePath(cache, provider) == bundle && !fs::exists(bundle) &&
               !fs::exists(stale.string() + ".lock") && readRefreshStatus(bundle).failure.empty(),
           "Manual refresh must not fetch a publisher catalogue or download the bundle during discovery");
    expect(download->size() == catalogue->size() && std::ranges::all_of(*download, [&](const auto& row) {
               const auto& cell = row.second;
               return cell.snapshotOnly() && !cell.installedOnly() && cell.downloadUrl().empty() &&
                   cell.sourcePath(cache) == bundle && brazilRasterSnapshotSheetBytes(cell.cell) != 0 &&
                   catalogue->at(row.first).snapshotOnly();
           }), "Both discovery paths must use only sheets in the indexed OpenCPN archive");
    CellCancellation transfer({"brasil:1711", "brasil:1712"}, catalogue);
    transfer.setPackageTransferring("brasil:1711", true);
    transfer.setPackageTransferring("brasil:1712", true);
    transfer.keepOnly({"brasil:1501"});
    transfer.setPackageTransferring("brasil:1711", false);
    expect(transfer.cancelled("brasil:1711") && transfer.packageTransferring("brasil:1501"),
           "Panning between Brazil sheets should keep an active archive transfer");
    transfer.keepOnly({});
    expect(transfer.transferToken("brasil:1712").stop_requested(), "Cancel the archive after leaving Brazil coverage");
    const auto& rio = catalogue->at("brasil:1501");
    expect(rio.compilationScale == 50'000 && rio.producer == brazilRasterProducer &&
               rio.coverage.size() == 1 && providerCoverageIntersects(rio.coverage.front(), {-43.2, -22.9, -43.1, -22.8}),
           "Read Brazil scale and coverage directly from the KAP index");
    const Bounds montevideo{-56.28, -34.97, -56.18, -34.85};
    expect(std::ranges::any_of(catalogue->at("brasil:30").coverage, [&](Bounds box) {
               return providerCoverageIntersects(box, montevideo);
           }), "Select snapshot sheets by footprint across national borders");
    expect(openProviderCatalogue(provider, cache, {}, true, {})->empty(),
           "The built-in index and stale HTML alone do not supply offline chart pixels");

    ChartSources sources;
    sources.cacheDirectory = cache;
    sources.providers = {provider};
    sources.enableNoaa = false;
    sources.offline = true;
    std::vector<LoadProgress> updates;
    bool missing = false;
    try {
        downloadChartsForRadius(sources, {-46.33, -23.92}, {-46.43, -24, -46.23, -23.82}, 5,
            [&](LoadProgress update) { updates.push_back(std::move(update)); });
    } catch (const std::runtime_error&) {
        missing = true;
    }
    expect(missing && updates.size() == 1 && updates.front().label.ends_with(": archive not cached") &&
               !fs::exists(cache / "chart-inventory.sqlite"),
           "An offline radius spanning multiple Brazil sheets must report one missing bundle without ingest");
    fs::create_directories(bundle.parent_path());
    write(bundle, "truncated archive");
    updates.clear();
    bool corrupt = false;
    try {
        downloadChartsForRadius(sources, {-46.33, -23.92}, {-46.43, -24, -46.23, -23.82}, 5,
            [&](LoadProgress update) { updates.push_back(std::move(update)); });
    } catch (const std::runtime_error&) {
        corrupt = true;
    }
    expect(corrupt && updates.size() == 1 && updates.front().label.ends_with("SHA-256"),
           "A damaged archive cannot satisfy an offline radius check");
    const auto archive = providerPackagePath(cache, rio);
    fs::create_directories(archive.parent_path());
    write(archive, "retained individual package");
    write(archive.parent_path() / "1011.zip", "cached sheet outside pinned archive");
    const auto offline = openProviderCatalogue(provider, cache, {}, true, {});
    const auto online = openProviderCatalogue(provider, cache, refresh, false, {});
    const auto radius = openProviderDownloadCatalogue(provider, cache, refresh, false, {});
    expect(offline->size() == 2 && offline->at(rio.id()).sourcePath(cache) == archive,
           "Discover cached individual archives without a remote catalogue");
    for (const auto& index : {offline, online, radius}) {
        const auto& retained = index->at("brasil:1011");
        expect(!index->contains("brasil:202") && retained.packageSource == PackageSource::cachedArchive &&
                   retained.downloadUrl().empty() && retained.compilationScale == 25'000 &&
                   retained.coverage.size() == 1 && retained.sourcePath(cache) == archive.parent_path() / "1011.zip",
               "Keep coverage for cached sheets outside the snapshot without offering missing publisher archives");
    }
    const ChartViewport view{{-36.95, -10.88, -36.88, -10.83}, 5};
    std::vector<ChartInventoryCell> cells;
    appendViewportCells(cells, *offline, cache, view);
    const auto selected = chartCellsForViewportAndNearby(view, cells, cache, false, false, true, {}, 0);
    expect(selected.visible == std::vector<std::string>{"brasil:1011"},
           "Select a local publisher-only ZIP by geographic coverage before its first installation");
}

void testRasterScales(const fs::path& cache) {
    ProviderCatalogue catalogue;
    addBrazilRasterSnapshotCoverage(catalogue);
    const auto select = [&](double lon, double lat, double denominator) {
        const auto center = mercator(lon, lat);
        const auto view = noaaViewport({center, denominator * metresPerDisplayPixel / projectedToGroundScale(center.y)},
                                       {1280, 800});
        std::vector<ChartInventoryCell> cells;
        appendViewportCells(cells, catalogue, cache, view);
        return chartCellsForViewportAndNearby(view, cells, cache, false, false, false, {}, 0).visible;
    };
    const auto contains = [](const auto& ids, std::string_view id) {
        return std::ranges::find(ids, id) != ids.end();
    };
    const auto overview = select(-43.16, -22.88, 15'000'000);
    expect(contains(overview, "brasil:1") && !contains(overview, "brasil:1501") &&
               select(-43.16, -22.88, 80'000'000).empty(),
           "An open Brazil catalogue must supply national coverage and stay quiet at world scale");
    const auto coastal = select(-46.337, -23.92, 2'500'000);
    expect(contains(coastal, "brasil:21070") && !contains(coastal, "brasil:1712"),
           "Show continental coverage before the ENC general band without pulling in port plans");
    expect(contains(select(-43.16, -22.88, 220'000), "brasil:1501"),
           "The entire Guanabara sheet must be viewable at regional scale");
    const auto santos = select(-46.337, -23.92, 50'000);
    expect(!santos.empty() && catalogue.at(santos.front()).compilationScale >
               catalogue.at("brasil:1712").compilationScale,
           "Schedule the visible coastal sheet before the harbour plan");
    expect(contains(santos, "brasil:1712") && contains(santos, "brasil:1711") && !contains(santos, "brasil:1"),
           "Show the whole Santos harbour plan over its coastal neighbour without redundant ocean sheets");
    expect(select(-46.337, -23.92, 25'000) == std::vector<std::string>{"brasil:1712"},
           "A single harbour sheet covers the close viewport");
}

void testPeru(const fs::path& path) {
    constexpr std::string_view start = R"(<html><body><table>
        <thead><tr><th>NRO. DE CARTA</th><th>NOMBRE DE LA CARTA</th><th></th></tr></thead><tbody>)";
    constexpr std::string_view finish = "</tbody></table></body></html>";
    constexpr std::string_view origin = "https://www.dhn.mil.pe";
    const auto row = [](std::string_view id, std::string_view host) {
        return "<tr><td>" + std::string(id) + "</td><td>Test &amp; Ancón</td><td><a href=\"" +
            std::string(host) + "/Archivos/cartografia/cartas_raster/cartas/BSB_" + std::string(id) +
            ".rar\">Descargar</a></td></tr>";
    };
    const auto ancon = row("2231", origin);
    const auto complete = std::string(start) + ancon + row("4101", origin) + row("5371", origin) + std::string(finish);
    write(path, complete);
    const auto charts = readPeruRasterCatalogue(path);
    expect(charts.size() == 1, "The national table must not offer a duplicate 4101 bundle or unverified 5371");
    const auto& chart = charts.front();
    expect(chart.provider == ChartProvider::peru && chart.cell == "2231" && chart.packageId == chart.cell &&
               chart.title == "Test & Ancón" && chart.packageVersion == chart.packageUrl &&
               chart.issueDate.empty() && chart.edition.empty() && chart.update.empty(),
           "Preserve DIHIDRONAV package identity with unknown freshness");
    expect(chart.compilationScale == 15'000 &&
               chart.coverage == std::vector<Bounds>{{-77.29333330, -11.80666670, -77.16, -11.70666669}},
           "Select Bahía Ancón from its decoded KAP footprint");
    rejects(path, std::string(start) + ancon, "Reject a truncated Peru catalogue", readPeruRasterCatalogue);
    rejects(path, std::string(start) + ancon + ancon + std::string(finish),
            "Reject duplicate DIHIDRONAV identifiers", readPeruRasterCatalogue);
    rejects(path, std::string(start) + row("2231", "https://www.dhn.mil.pe.example") + std::string(finish),
            "Peru packages must stay on the official DIHIDRONAV origin", readPeruRasterCatalogue);

    const auto cache = path.parent_path() / "peru-packages";
    const auto package = providerPackagePath(cache, chart);
    fs::create_directories(package.parent_path() / "1124.rar");
    write(package, "cached package");
    write(package.parent_path() / "4101.rar", "retained national bundle");
    write(package.parent_path() / "4101-08.rar", "a standalone panel already present too");
    write(package.parent_path() / "5371.rar", "package without verified coverage");
    const auto cached = cachedPeruRasterPackages(cache);
    expect(cached.size() == 2 && cached.front().id() == chart.id() && cached.back().id() == "peru:4101" &&
           cached.back().coverage.size() == 25 && cached.back().downloadUrl().empty(),
           "Keep the local bundle once and skip unknown packages and directories");
    for (const bool offline : {false, true}) {
        for (const auto open : {openProviderCatalogue, openProviderDownloadCatalogue}) {
            const auto combined = open(ChartProvider::peru, cache, {}, offline, {}, nullptr);
            expect(combined->contains("peru:4101") && !combined->contains("peru:5371") &&
                   !combined->contains("peru:4101-08") && !combined->contains("peru:4101-01") &&
                   combined->at("peru:4101").packageSource == PackageSource::cachedArchive,
                   "Do not transfer, select or draw a second Amazon copy when the bundle exists");
        }
    }

    const auto national = providerCataloguePath(cache, ChartProvider::peru);
    const auto rivers = national.parent_path() / sehinavCatalogueFile;
    fs::remove(package.parent_path() / "4101.rar");
    write(national, complete);
    const auto link = [](std::string_view relative) {
        return "<a href=\"archivos/raster/" + std::string(relative) + ".rar\">Descargar</a>";
    };
    const std::string riverList = "<html><body>" + link("amazonas/lamina_1") + link("amazonas/lamina_9") +
        link("amazonas/lamina_10") + link("amazonas/lamina_25") + link("ucayali/lamina_1") +
        link("ucayali/lamina_9") + link("ucayali/lamina_10") + link("ucayali/lamina_67") + "</body></html>";
    write(path, riverList);
    const auto listed = readSehinavCatalogue(path);
    constexpr std::array ids{"4101-01", "4101-09", "4101-10", "4101-25", "5301-01", "5301-09", "5301-10", "5301-67"};
    constexpr std::array suffix{"amazonas/lamina_1", "amazonas/lamina_9", "amazonas/lamina_10", "amazonas/lamina_25",
                                "ucayali/lamina_01", "ucayali/lamina_09", "ucayali/lamina_10", "ucayali/lamina_67"};
    expect(listed.size() == ids.size(), "Both river series must parse");
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const auto& panel = listed[i];
        expect(panel.id() == std::string("peru:") + ids[i] && panel.inventoryCell(cache).id() == panel.id() &&
               providerPackagePath(cache, panel).filename() == std::string(ids[i]) + ".rar" &&
               panel.downloadUrl() == std::string(origin) + "/sehinav/archivos/raster/" + suffix[i] + ".rar" &&
               panel.compilationScale == (i < 4 ? 75'000 : 50'000) && panel.issueDate.empty(),
               "Use the series and two-digit sheet ID, and only pad the Ucayali URL");
    }
    for (const auto bad : {"amazonas/lamina_01", "ucayali/lamina_00", "ucayali/lamina_68", "ucayali/../lamina_1"}) {
        rejects(path, "<html>" + link(bad) + "</html>", "Invalid SEHINAV path accepted", readSehinavCatalogue);
    }
    rejects(path, R"(<html><a href="https://example.org/sehinav/archivos/raster/ucayali/lamina_1.rar"></a></html>)",
            "Reject off-origin river links", readSehinavCatalogue);
    rejects(path, "<html>" + link("ucayali/lamina_1") + link("ucayali/lamina_01") + "</html>",
            "Reject duplicate river IDs after normalization", readSehinavCatalogue);
    rejects(path, riverList.substr(0, riverList.size() - 7), "Reject truncated river pages", readSehinavCatalogue);

    // Both paths share a per-source refresh cache. No live publisher access.
    for (const auto open : {openProviderCatalogue, openProviderDownloadCatalogue}) {
        fs::remove(rivers);
        write(national, complete);
        const auto old = open(ChartProvider::peru, cache, {}, false, {}, nullptr);
        expect(old->size() == 93 && old->contains("peru:5301-67") && !old->contains("peru:111"),
               "A saved national page must not withdraw the other publisher's sheets");
        write(rivers, riverList);
        const auto refreshed = open(ChartProvider::peru, cache, {}, false, {}, nullptr);
        expect(peruRasterHints(*refreshed).size() == 10 && refreshed->size() == 10 &&
               refreshed->contains("peru:5301-01") &&
               !refreshed->contains("peru:5301-02") && refreshed->at("peru:4101-08").downloadUrl().empty(),
               "A valid new list controls downloads, keeping withdrawn archives local only");
        // A failed conditional refresh retains the last valid withdrawal.
        const auto now = refreshNow();
        writeRefreshStatus(national, {now, now, {}});
        writeRefreshStatus(rivers, {now, now, "simulated publisher outage"});
        const auto stale = open(ChartProvider::peru, cache, {.manualSince = now}, false, {}, nullptr);
        expect(stale->size() == 10 && !stale->contains("peru:5301-02"),
               "An outage cannot resurrect a sheet removed from the last good listing");
        write(national, "unavailable");
        const auto riverOnly = open(ChartProvider::peru, cache, {}, false, {}, nullptr);
        expect(riverOnly->contains("peru:111") && !riverOnly->contains("peru:5301-02") &&
               riverOnly->contains("peru:5301-67"), "National read failure must preserve the validated river list");
        write(national, complete);
        write(rivers, "unavailable");
        const auto coastOnly = open(ChartProvider::peru, cache, {}, false, {}, nullptr);
        expect(coastOnly->size() == 93 && !coastOnly->contains("peru:111") && coastOnly->contains("peru:5301-02"),
               "River read failure must preserve the validated national list");
    }
    fs::remove(national);
    fs::remove(rivers);
    const auto offline = openProviderCatalogue(ChartProvider::peru, cache, {}, true, {});
    expect(offline->size() == 2 && offline->contains("peru:4101-08") && offline->contains("peru:2231"),
           "A cold offline restart discovers just the cached packages without either HTML page");
}

void testColdPeru(const fs::path& cache) {
    const auto catalogue = openProviderCatalogue(ChartProvider::peru, cache, {}, false, {});
    expect(catalogue->size() == 104 && !catalogue->contains("peru:5371") && !catalogue->contains("peru:4101") &&
           catalogue->at("peru:4101-01").coverage.size() == 1 && catalogue->at("peru:5301-67").coverage.size() == 1 &&
           !fs::exists(providerCataloguePath(cache, ChartProvider::peru)),
           "Use only verified KAP packages on first view without waiting for a web table");
    const auto select = [&](double scale, bool offline) {
        const auto center = mercator(-77.14, -12.04);
        const auto view = noaaViewport({center, scale * metresPerDisplayPixel / projectedToGroundScale(center.y)},
                                       {1000, 640});
        std::vector<ChartInventoryCell> cells;
        appendViewportCells(cells, *catalogue, cache, view);
        return chartCellsForViewportAndNearby(view, cells, cache, false, false, offline, {}, 0).visible;
    };
    const auto lima = select(3'100'000, false);
    expect(!lima.empty() && lima.front() == "peru:2235" && std::ranges::find(lima, "peru:2231") != lima.end(),
           "Lima regional view must lead with Callao and also show Ancón");
    expect(select(50'000, false) == std::vector<std::string>{"peru:2235"} &&
           select(3'100'000, true).empty() && select(90'000'000, false).empty(),
           "Close coverage, offline availability and the world cutoff must remain independent");
}

void testRegionalDiscovery() {
    const auto discover = [](ChartArea area, unsigned band = 5) {
        return chartProvidersForView(automaticChartProviders, ChartViewport{area, band});
    };
    expect(discover({-60, -38, -24, 9}, 1) == std::vector{ChartProvider::brasil},
           "Brazilian overview sheets must be discoverable in a national view");
    expect(discover({-46.37, -23.99, -46.28, -23.89}) == std::vector{ChartProvider::brasil},
           "A settled Santos view must discover Brazil without loading foreign catalogues");
    expect(discover({-56.28, -34.97, -56.18, -34.85}) == std::vector{ChartProvider::brasil} &&
               discover({-71.7, -33.1, -71.5, -32.9}) == std::vector{ChartProvider::brasil},
           "A coastal viewport can discover Brazil in Uruguay or Chile");
    expect(discover({-80, -14, -74, -10}, 1) == std::vector{ChartProvider::peru},
           "Peru must be discoverable before zooming into an individual harbour");
    expect(discover({-77.21, -12.08, -77.12, -12.00}) == std::vector{ChartProvider::peru},
           "A settled Callao view must discover Peru without loading foreign catalogues");
    expect(discover({13.65, 53.83, 13.73, 53.88}) == std::vector{ChartProvider::elwis, ChartProvider::openseamap},
           "A settled Anklam view must discover ELWIS and European community tiles");
    const auto germany = discover({0, 47, 21, 55.5}, 1);
    const auto usa = discover({-125, 23, -66, 51}, 1);
    expect(germany == std::vector{ChartProvider::elwis, ChartProvider::openseamap} &&
           usa == std::vector{ChartProvider::usace} && discover({-80.1, 40.3, -79.8, 40.6}) == usa,
           "Country views must discover inland downloads before zooming to a river");
    ChartSources automatic;
    automatic.automaticRegionalProviders = true;
    expect(noaaCatalogueForView(automatic, usa) && !noaaCatalogueForView(automatic, germany),
           "USACE must keep a cold NOAA catalogue eligible without fetching NOAA in Germany");
    const ChartProvider imported[]{ChartProvider::cm93};
    expect(noaaCatalogueForView(automatic, chartProvidersForView(imported, {{-74.1, 40.5, -73.9, 40.7}, 5})),
           "Imported CM93 cells must not hold back a cold NOAA catalogue");
    automatic.enableNoaa = false;
    expect(!noaaCatalogueForView(automatic, usa), "Inland discovery must respect the NOAA switch");
    expect(discover({-32, 27, 74, 83}, 1) == std::vector{ChartProvider::openseamap} &&
               discover({-8, 43, 5, 55}, 2) == std::vector{ChartProvider::openseamap},
           "Overview and General must discover the European scale catalog");
    expect(discover({-180, -80, 180, 80}, 1).empty() &&
               discover({-175, -8, 150, 8}).empty(),
           "World and very wide views must not start regional downloads");
    expect(discover({-74.1, 40.5, -73.9, 40.7}).empty(),
           "NOAA's default view needs no additional catalogues");
    const ChartProvider onlyNoaa[]{ChartProvider::noaa};
    expect(chartProvidersForView(onlyNoaa, {{-77.21, -12.08, -77.12, -12.00}, 5}).empty(),
           "An explicit NOAA-only selection must skip regional discovery");
    expect(providerCoverageIntersects({179.5, -1, -179.5, 1}, {-180, -.5, -179.75, .5}),
           "Discovery hints must recognize overlapping coverage across the longitude seam");
}

void testDownloadRadiusCachedPackages(const fs::path& cache) {
    using namespace std::string_view_literals;
    fs::create_directories(cache / "noaa");
    write(cache / "noaa" / "catalog-v1.txt", "NOAA-ENC-COVERAGE-1 1\nUS3TST01 13.65 53.82 13.74 53.90\n");
    write(cache / "noaa" / "US3TST01.zip", "cached NOAA archive");

    auto catalogue = std::make_shared<ProviderCatalogue>();
    ProviderCell cell;
    cell.provider = ChartProvider::elwis;
    cell.cell = "1W7TEST1";
    cell.packageId = "WW155";
    cell.packageUrl = "https://example.invalid/WW155.zip";
    cell.packageVersion = "test-version";
    cell.coverage = {{13.68, 53.83, 13.72, 53.85}};
    const auto archive = providerPackagePath(cache, cell);
    fs::create_directories(archive.parent_path());
    write(archive, "cached regional archive");
    catalogue->emplace(cell.id(), cell);
    cell.cell = "1W7TEST2";
    cell.coverage = {{13.65, 53.85, 13.74, 53.87}};
    catalogue->emplace(cell.id(), cell);

    ChartSources sources;
    sources.cacheDirectory = cache;
    sources.providers = {ChartProvider::elwis};
    sources.automaticRegionalProviders = true;
    sources.providerCatalogue = catalogue;
    std::vector<LoadProgress> updates;
    const auto download = [&] {
        downloadChartsForRadius(sources, {13.7, 53.85}, {13.5, 53.7, 13.9, 54.0}, 7.5,
            [&](LoadProgress update) { updates.push_back(std::move(update)); });
    };
    download();
    expect(updates.size() == 2 && updates.back().completed == 2 && updates.back().total == 2 &&
               std::ranges::any_of(updates, [](const auto& update) { return update.label == "US3TST01: cached"sv; }) &&
               std::ranges::any_of(updates, [](const auto& update) {
                   return update.label.starts_with("elwis:"sv) && update.label.ends_with(": cached"sv);
               }), "Radius downloads must reuse NOAA and one shared regional archive without refetching either");
    expect(!fs::exists(cache / "chart-inventory.sqlite") && !fs::exists(cache / generationDirectory),
           "Download-only archive reuse must not prepare datasets or create an inventory");

    fs::remove(archive);
    updates.clear();
    sources.offline = true;
    bool rejected = false;
    try {
        download();
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    expect(rejected && updates.size() == 2 && std::ranges::any_of(updates, [](const auto& update) {
               return update.label.starts_with("elwis:"sv) && update.label.ends_with(": archive not cached"sv);
           }), "An offline check must report a missing shared regional archive once");
}

void testDownloadRadiusCatalogue(const fs::path& cache) {
    ChartSources sources;
    sources.cacheDirectory = cache;
    sources.providers = {ChartProvider::usace};
    sources.automaticRegionalProviders = true;
    sources.offline = true;
    std::vector<LoadProgress> updates;
    const auto progress = [&](LoadProgress update) { updates.push_back(std::move(update)); };

    bool rejected = false;
    try {
        downloadChartsForRadius(sources, {-80.5, 39.5}, {-80.55, 39.45, -80.45, 39.55}, 1, progress);
    } catch (const std::runtime_error& error) {
        rejected = std::string_view(error.what()).find("cached chart catalogue") != std::string_view::npos;
    }
    expect(rejected, "An offline radius check must report when no cached catalogue can establish coverage");

    const auto catalogue = providerCataloguePath(cache, ChartProvider::usace);
    fs::create_directories(catalogue.parent_path() / "packages");
    constexpr auto coverage = "<west>-81</west><south>39</south><east>-80</east><north>40</north>";
    write(catalogue, std::string(header) + cell("U37ZZ001", "7.7 MB", coverage, "02/29/2024") + std::string(footer));
    write(catalogue.parent_path() / "packages/U37ZZ001.zip", "cached regional archive");

    {
        auto previous = std::make_shared<ProviderCatalogue>();
        for (auto provider : {ChartProvider::usace, ChartProvider::elwis, ChartProvider::openseamap}) {
            ProviderCell old;
            old.provider = provider;
            old.cell = "previous";
            previous->emplace(old.id(), old);
        }
        const auto bad = providerCataloguePath(cache, ChartProvider::elwis);
        fs::create_directories(bad.parent_path());
        write(bad, "invalid catalogue");
        auto refresh = sources;
        refresh.providerCatalogue = previous;
        const std::array requested{ChartProvider::elwis, ChartProvider::usace};
        const auto next = loadProviderCatalogues(refresh, requested, {});
        expect(next->size() == 3 && next->contains("usace:U37ZZ001") &&
               next->contains("elwis:previous") && next->contains("openseamap:previous") &&
               previous->contains("usace:previous") && !previous->contains("usace:U37ZZ001"),
               "Refresh must retain failed and untouched providers without mutating an active view");
    }

    downloadChartsForRadius(sources, {-79.5, 39.5}, {-79.55, 39.45, -79.45, 39.55}, 1, progress);
    expect(updates.size() == 1 && updates.front().label == "No chart packages selected within the radius",
           "A cached catalogue can establish that no chart packages meet the radius");

    updates.clear();
    sources.offline = false;
    sources.enableNoaa = false;
    downloadChartsForRadius(sources, {-80.5, 39.5}, {-80.55, 39.45, -80.45, 39.55}, 1, progress);
    expect(updates.size() == 1 && updates.front().label == "usace:U37ZZ001: cached" &&
               !fs::exists(cache / "chart-inventory.sqlite") && !fs::exists(cache / generationDirectory),
           "An online radius check must read the on-disk publisher catalogue without publishing chart inventory");
}

void testCachedEncDiscovery(const fs::path& cache) {
    fs::create_directories(cache / "noaa");
    const auto noaa = cache / "noaa" / "US5BOSCD.zip";
    write(noaa, "cached cell");
    write(cache / "noaa" / "US5BOSCE.incoming.zip", "unpublished transfer");
    write(cache / "noaa" / "catalog.zip", "catalogue");

    const auto catalogue = providerCataloguePath(cache, ChartProvider::usace);
    const auto packages = catalogue.parent_path() / "packages";
    fs::create_directories(packages);
    constexpr auto coverage = "<west>-81</west><south>39</south><east>-80</east><north>40</north>";
    write(catalogue, std::string(header) + cell("U37ZZ001", "7.7 MB", coverage, "02/29/2024") +
          cell("U37ZZ002", "7.7 MB", coverage, "02/29/2024") + std::string(footer));
    write(packages / "U37ZZ001.zip", "catalogued archive");

    const auto unlisted = packages / "U37ZZ003.zip";
    auto* archive = CPLCreateZip(unlisted.c_str(), nullptr);
    expect(archive, "Create an uncatalogued ENC archive fixture");
    const bool written = CPLCreateFileInZip(archive, "ENC_ROOT/U37ZZ003.000", nullptr) == CE_None &&
        CPLWriteFileInZip(archive, "ENC", 3) == CE_None && CPLCloseFileInZip(archive) == CE_None;
    expect(CPLCloseZip(archive) == CE_None && written, "Write the uncatalogued ENC archive fixture");

    InventoryStore inventory(cache / "chart-inventory.sqlite");
    const auto install = [&](ChartProvider provider, std::string identity, std::string file,
                             std::string_view product = {}) {
        InventoryRevision revision;
        revision.standard = product;
        revision.cell.cell = identity.substr(identity.find(':') + 1);
        revision.identity = std::move(identity);
        revision.cell.provider = provider;
        revision.cell.fingerprint = file;
        revision.status = InventoryStatus::prepared;
        revision.generationManifest = file + ".manifest";
        write(cache / revision.generationManifest, "immutable source manifest");
        expect(inventory.activateGeneration(revision, 0), "Install a generation for cache discovery");
    };
    install(ChartProvider::usace, "usace:U37ZZ004", "retained-usace");
    install(ChartProvider::brasil, "brasil:1712", "retained-raster");

    const auto found = discoverCachedEncSources(cache, true, activeChartProviders, {}, {});
    expect(found.archives.size() == 4 && found.archives.at("US5BOSCD") == noaa &&
               found.archives.at("usace:U37ZZ001") == packages / "U37ZZ001.zip" &&
               found.archives.at("usace:U37ZZ003") == unlisted &&
               found.archives.at("usace:U37ZZ004") == cache / "retained-usace.manifest",
           "Enumerate downloaded NOAA and regional ENCs and retained generations outside the view");
    expect(found.providerCatalogue->at("usace:U37ZZ001").packageVersion == "10.12@2024-02-29T06:15" &&
               found.providerCatalogue->at("usace:U37ZZ003").installedOnly(),
           "Reuse publisher metadata where available and keep inferred cache-only entries offline");

    constexpr std::array community{ChartProvider::openseamap};
    const auto discoverCommunity = [&] { return discoverCachedEncSources(cache, false, community, {}, {}); };
    expect(discoverCommunity().errors.empty(), "An empty cache needs no download warning");
    const auto orphan = providerCataloguePath(cache, community.front()).parent_path() / "packages" /
                        (std::string(64, 'a') + ".pack");
    fs::create_directories(orphan.parent_path());
    write(orphan, "unusable without a current catalog");
    const auto unmatched = discoverCommunity();
    expect(unmatched.archives.empty() && unmatched.errors.size() == 1 &&
           unmatched.errors.front().find("--download-radius") != std::string::npos,
           "Report undeliverable offline coverage instead of preparing zero charts silently");
    fs::remove(orphan);
    install(community.front(), "openseamap:b6_0_0", "obsolete-osea", "osea-v6-shared");
    const auto obsolete = discoverCachedEncSources(cache, true, activeChartProviders, {}, {});
    expect(obsolete.archives == found.archives && obsolete.errors.size() == 1,
           "Report obsolete installations without dropping other providers");
    constexpr std::array inland{ChartProvider::usace};
    expect(discoverCachedEncSources(cache, true, inland, {}, {}).errors.empty(),
           "A disabled community provider must not fail preparation");
    install(community.front(), "openseamap:b5_2500000_0", "current-osea", "osea-v7");
    const auto current = discoverCommunity();
    expect(current.errors.empty() && current.archives.size() == 1 &&
           current.archives.contains("openseamap:b5_2500000_0"),
           "Unrelated old installations must not block fresh offline coverage");

    install(ChartProvider::local, "US5LOCAL", "opened-local");
    const auto inlandArchives = [&](bool includeLocal) {
        return discoverCachedEncSources(cache, false, inland, {}, {}, nullptr, includeLocal).archives;
    };
    auto inlandOnly = inlandArchives(true);
    expect(inlandOnly.erase("US5LOCAL") == 1 && inlandOnly == inlandArchives(false),
           "Preparation of one provider must be able to leave out charts opened from local files");

    std::stop_source stopped;
    stopped.request_stop();
    bool canceled{};
    try {
        (void)discoverCachedEncSources(cache, true, activeChartProviders, {}, stopped.get_token());
    } catch (const std::runtime_error&) {
        canceled = true;
    }
    expect(canceled, "Cancel the disk sweep when interactive work takes priority");
}

void testInstalledEncCatalogues(const fs::path& cache) {
    fs::create_directories(cache);
    InventoryStore inventory(cache / "chart-inventory.sqlite");
    const std::vector<Bounds> usaceCoverage{{-81, 39, -80.75, 39.25}, {-80.5, 39.5, -80, 40}};
    const std::vector<Bounds> elwisCoverage{{13.65, 53.83, 13.7, 53.85}, {13.71, 53.86, 13.73, 53.88}};
    const auto install = [&](ChartProvider provider, std::string name, std::string package, char digest,
                             const std::vector<Bounds>& coverage, bool manifestExists = true) {
        ProviderCell cell;
        cell.provider = provider;
        cell.cell = std::move(name);
        cell.packageId = std::move(package);
        cell.edition = "2";
        cell.update = "1";
        cell.coverage = coverage;
        cell.compilationScale = 12'000;

        InventoryRevision revision;
        revision.identity = cell.id();
        revision.cell = cell.inventoryCell(cache);
        revision.cell.fingerprint = std::string(64, digest);
        revision.cell.member = "ENC_ROOT/" + cell.cell + ".000";
        revision.cell.archiveIndex = 0;
        revision.status = InventoryStatus::prepared;
        revision.providerFingerprint = "installed-version";
        const auto bundle = fs::path(generationDirectory) / revision.cell.fingerprint;
        revision.generationManifest = bundle / "prepared" / "cell.manifest";
        if (manifestExists) {
            fs::create_directories(cache / bundle / "source");
            fs::create_directories(cache / bundle / "prepared");
            const auto source = "source/" + cell.packageId + ".zip";
            write(cache / bundle / source, "retained archive");
            write(cache / bundle / "prepared/cell.mesh", "retained mesh");
            write(cache / revision.generationManifest, "BBN-GENERATION-1\n" + revision.cell.fingerprint +
                "\n\"" + source + "\"\n\"prepared/cell.mesh\"\n\"" + revision.cell.member + "\"\n");
        }
        expect(inventory.activateGeneration(revision, 0), "Install a regional generation for offline discovery");
        expect(!fs::exists(revision.cell.source), "Offline discovery fixture must have no archive alias");
        return revision.identity;
    };
    const auto usace = install(ChartProvider::usace, "U37ZZ001", "U37ZZ001", 'a', usaceCoverage);
    const auto elwis = install(ChartProvider::elwis, "1W7PE080", "WW155", 'b', elwisCoverage);
    install(ChartProvider::usace, "U37ZZ099", "U37ZZ099", 'c', usaceCoverage, false);

    const auto verify = [&](ChartProvider provider, const std::string& id, std::string_view package,
                            const std::vector<Bounds>& coverage) {
        expect(!fs::exists(providerCataloguePath(cache, provider)), "Fixture must have no publisher catalogue");
        const auto found = openProviderCatalogue(provider, cache, {}, true, {});
        expect(found->size() == 1 && found->contains(id),
               "Offline provider discovery must return only usable installed ENCs for that provider");
        const auto& cell = found->at(id);
        expect(cell.provider == provider && cell.packageId == package && cell.installedOnly() &&
                   cell.coverage == coverage && cell.compilationScale == 12'000 &&
                   cell.edition == "2" && cell.update == "1" && cell.packageVersion == "installed-version",
               "Offline discovery must preserve installed identity and footprint without offering a download");
    };
    verify(ChartProvider::usace, usace, "U37ZZ001", usaceCoverage);
    verify(ChartProvider::elwis, elwis, "WW155", elwisCoverage);
    const auto retained = install(ChartProvider::usace, "U37ZZ004", "U37ZZ004", 'd', usaceCoverage);
    const auto catalogue = providerCataloguePath(cache, ChartProvider::usace);
    fs::create_directories(catalogue.parent_path());
    constexpr auto advertisedCoverage = "<west>-81</west><south>39</south><east>-80</east><north>40</north>";
    write(catalogue, std::string(header) + cell("U37ZZ001", "7.7 MB", advertisedCoverage, "02/29/2024") +
        cell("U37ZZ002", "7.7 MB", advertisedCoverage, "02/29/2024") + std::string(footer));
    const auto combined = openProviderCatalogue(ChartProvider::usace, cache, {}, true, {});
    expect(combined->size() == 3 && combined->contains(retained) && combined->at(retained).installedOnly() &&
               combined->contains(usace) && combined->at(usace).edition == "10" && !combined->at(usace).installedOnly() &&
               combined->contains("usace:U37ZZ002"),
           "A publisher catalogue must keep its advertised entries and append usable installed ENCs it omits");
}


void testViewportTransferCancellation() {
    auto catalogue = std::make_shared<ProviderCatalogue>();
    const auto add = [&](ChartProvider provider, std::string cell, std::string package) {
        ProviderCell source;
        source.provider = provider;
        source.cell = std::move(cell);
        source.packageId = std::move(package);
        auto id = source.id();
        catalogue->emplace(id, std::move(source));
        return id;
    };
    const auto original = add(ChartProvider::brasil, "1111", "shared");
    const auto adjacent = add(ChartProvider::brasil, "2222", "shared");
    const auto unrelated = add(ChartProvider::peru, "3333", "shared");
    const std::string noaa = "US3NY1BE";

    CellCancellation batch({original, noaa, unrelated}, catalogue);
    const auto shared = batch.transferToken(original);
    const auto other = batch.transferToken(unrelated);
    const auto noaaTransfer = batch.transferToken(noaa);
    expect(batch.rank(original) < batch.rank(noaa), "Regional and NOAA cells use the same viewport order");
    expect(!batch.packageTransferring(adjacent), "A queued chart has not started a package transfer");
    batch.setPackageTransferring(original, true);
    expect(batch.packageTransferring(adjacent) && !batch.packageTransferring(unrelated),
           "A newly visible member sees its provider's in-progress package transfer");
    std::latch callbackEntered(1), readState(1);
    bool callbackSawCancellation = false;
    bool callbackSawTransfer = false;
    const std::stop_callback inspect(batch.token(original), [&] {
        callbackEntered.count_down();
        readState.wait();
        callbackSawCancellation = batch.cancelled(original) && batch.packageTransferring(adjacent);
    });
    const std::stop_callback inspectTransfer(other, [&] {
        callbackSawTransfer = batch.transferToken(unrelated).stop_requested() && batch.packageTransferring(adjacent);
    });
    std::jthread pan([&] { batch.keepOnly({adjacent}); });
    callbackEntered.wait();
    readState.count_down();
    pan.join();
    expect(callbackSawCancellation, "Stop callbacks can read the cancelled cell and the retained transfer");
    expect(callbackSawTransfer, "Transfer stop callbacks can also inspect package state");
    expect(batch.cancelled(original), "A pan stops preparation for the previous chart");
    expect(!shared.stop_requested(), "A newly visible cell can use an in-flight package");
    expect(other.stop_requested() && noaaTransfer.stop_requested(),
           "A pan cancels unrelated regional and NOAA transfers");
    batch.setPackageTransferring(original, false);
    expect(!batch.packageTransferring(adjacent), "A finished transfer releases the viewport wait");
    batch.keepOnly({unrelated});
    expect(shared.stop_requested(), "A package stops once no visible cell needs it");
    expect(other.stop_requested(), "A stopped transfer is retried in a new batch");
}

} // namespace

int main() {
    const auto pattern = (fs::temp_directory_path() / "chart_api-provider-catalog-XXXXXX").string();
    auto temp = pattern;
    if (!::mkdtemp(temp.data())) {
        std::cerr << "Cannot create a temporary catalog fixture\n";
        return 1;
    }
    try {
        testUsace(fs::path(temp) / "usace.xml");
        testBrazil(fs::path(temp) / "brazil");
        testRasterScales(fs::path(temp) / "scales");
        testPeru(fs::path(temp) / "peru.html");
        testColdPeru(fs::path(temp) / "cold-peru");
        testRegionalDiscovery();
        testDownloadRadiusCachedPackages(fs::path(temp) / "download-radius");
        testDownloadRadiusCatalogue(fs::path(temp) / "download-radius-catalogue");
        testCachedEncDiscovery(fs::path(temp) / "cached-encs");
        testInstalledEncCatalogues(fs::path(temp) / "installed-encs");
        testViewportTransferCancellation();
        fs::remove_all(temp);
    } catch (const std::exception& error) {
        std::error_code ignored;
        fs::remove_all(temp, ignored);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
