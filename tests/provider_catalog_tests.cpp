/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/usace_catalog.hpp"
#include "downloader/brazil_raster_catalog.hpp"
#include "downloader/peru_raster_catalog.hpp"
#include "downloader/openseamap_catalog.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/inventory_store.hpp"
#include "charts/openseamap_ingestion.hpp"
#include "charts/charts.hpp"
#include "enc/feature_model_gdal.hpp"
#include "relief/relief_loader.hpp"
#include "util/gdal_registration.hpp"

#include <cpl_conv.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <latch>
#include <sstream>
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

void testBrazil(const fs::path& path) {
    const auto row = [](std::string_view number, std::string_view href) {
        const auto link = href.empty() ? std::string("Em Elaboração") :
            "<span><a href=\"" + std::string(href) + "\">sheet.zip</a></span><span>(2.5 MB)</span>";
        return R"(<tr><td class="views-field views-field-field-numero-raster">)" + std::string(number) +
            R"(</td><td class="views-field views-field-title">Baía &amp; porto</td>
            <td class="views-field views-field-field-carta-raster">)" + link + R"(</td>
            <td class="views-field views-field-field-data-do-arquivo">29/02/2024</td>
            <td class="views-field views-field-field-aviso">2024-12-13</td>
            <td class="views-field views-field-field-geotiff-raster">
            <a href="/geotiff/academic.zip">Academic GeoTIFF</a></td></tr>)";
    };
    constexpr auto start = "<html><body><table>";
    constexpr auto finish = "</table></body></html>";
    const auto rio = row("1501", "/chm/sites/www.marinha.mil.br.chm/files/raster/1501_3.zip");
    const auto overview = row("19001 (INT.20)", "https://assets.marinha.mil.br/chm/sites/www.marinha.mil.br.chm/files/raster/19001.zip");
    const auto unavailable = row("1506", "");
    const auto unknownExtent = row("999999", "/chm/sites/www.marinha.mil.br.chm/files/raster/999999.zip");
    write(path, start + rio + overview + unavailable + unknownExtent + finish);
    const auto charts = readBrazilRasterCatalogue(path);
    expect(charts.size() == 3 && charts[1].cell == "19001" && charts[2].coverage.empty(),
           "Keep downloadable Brazil chart IDs and omit unavailable charts and unknown footprints");
    const auto& chart = charts.front();
    expect(chart.provider == ChartProvider::brasil && chart.cell == "1501" && chart.packageId == chart.cell &&
               chart.title == "Baía & porto" && chart.producer == brazilRasterProducer &&
               chart.packageUrl == "https://www.marinha.mil.br/chm/sites/www.marinha.mil.br.chm/files/raster/1501_3.zip",
           "Read only the CHM BSB/KAP link and preserve the chart identity and producer");
    expect(chart.edition.empty() && chart.issueDate == "2024-02-29" && chart.update == "2024-12-13" &&
               chart.packageVersion == "1501_3.zip|2024-02-29|2024-12-13" && chart.packageBytes == 2'621'440,
           "Preserve CHM archive dates, notices and package metadata");
    expect(chart.compilationScale == 50'000 &&
               chart.coverage == std::vector<Bounds>{{-43.3183338, -23.0917029, -43.0000652, -22.6667141}},
           "Join the chart identity to the official WMS scale and coverage");

    rejects(path, start + rio, "Truncated CHM HTML cannot replace a complete catalogue", readBrazilRasterCatalogue);
    rejects(path, start + rio + rio + finish, "Duplicate CHM chart IDs invalidate the snapshot", readBrazilRasterCatalogue);
    rejects(path, start + rio + "</table><a rel=\"next\" href=\"?page=2\">Next</a></body></html>",
            "A paginated CHM response cannot silently replace a complete catalogue", readBrazilRasterCatalogue);
    rejects(path, start + row("1501", "https://www.marinha.mil.br.example/chm/sites/www.marinha.mil.br.chm/files/raster/1501.zip") +
               finish, "Brazil packages must stay on the official CHM origin", readBrazilRasterCatalogue);
    rejects(path, start + row("1501", "/chm/sites/www.marinha.mil.br.chm/files/raster/%2e%2e%2f1501.zip") + finish,
            "Reject encoded separators in CHM archive paths", readBrazilRasterCatalogue);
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
    expect(charts.size() == 2 && charts.back().cell == "4101" && charts.back().coverage.size() == 25 &&
               charts.back().compilationScale == 75'000, "Read all verified panel footprints for a Peru package");
    const auto& chart = charts.front();
    expect(chart.provider == ChartProvider::peru && chart.cell == "2231" && chart.packageId == chart.cell &&
               chart.title == "Test & Ancón" && chart.packageVersion == chart.packageUrl &&
               chart.issueDate.empty() && chart.edition.empty() && chart.update.empty(),
           "Preserve DIHIDRONAV package identity with unknown freshness");
    expect(chart.compilationScale == 15'000 &&
               chart.coverage == std::vector<Bounds>{{-77.2933333, -11.8066667, -77.16, -11.7066666}},
           "Select Bahía Ancón from its decoded KAP footprint");
    rejects(path, std::string(start) + ancon, "Reject a truncated Peru catalogue", readPeruRasterCatalogue);
    rejects(path, std::string(start) + ancon + ancon + std::string(finish),
            "Reject duplicate DIHIDRONAV identifiers", readPeruRasterCatalogue);
    rejects(path, std::string(start) + row("2231", "https://www.dhn.mil.pe.example") + std::string(finish),
            "Peru packages must stay on the official DIHIDRONAV origin", readPeruRasterCatalogue);
}

void testRegionalDiscovery() {
    const auto discover = [](ChartArea area, unsigned band = 5) {
        return chartProvidersForView(automaticChartProviders, ChartViewport{area, band});
    };
    expect(discover({-46.37, -23.99, -46.28, -23.89}) == std::vector{ChartProvider::brasil},
           "A settled Santos view must discover Brazil without loading foreign catalogues");
    expect(discover({-77.21, -12.08, -77.12, -12.00}) == std::vector{ChartProvider::peru},
           "A settled Callao view must discover Peru without loading foreign catalogues");
    expect(discover({13.65, 53.83, 13.73, 53.88}) == std::vector{ChartProvider::elwis, ChartProvider::openseamap},
           "A settled Anklam view must discover ELWIS and cached OpenSeaMap");
    expect(discover({144.86, -37.91, 144.96, -37.82}) == std::vector{ChartProvider::openseamap} &&
               discover({138.41, -34.89, 138.52, -34.78}) == std::vector{ChartProvider::openseamap},
           "Settled Melbourne and Adelaide views must discover cached OpenSeaMap");
    expect(discover({115.69, -32.09, 115.89, -31.92}).empty(),
           "A settled Perth view is outside the OpenSeaMap service footprint");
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

void testOpenSeaMap(const fs::path& cache) {
    registerGdalDrivers();
    const auto osm = GDALGetDriverByName("OSM");
    expect(osm != nullptr, "GDAL builds for OpenSeaMap must include the OSM driver");
    const auto* extensions = GDALGetMetadataItem(osm, GDAL_DMD_EXTENSIONS, nullptr);
    expect(extensions && std::string_view(extensions).find("osm") != std::string_view::npos &&
               std::string_view(extensions).find("pbf") != std::string_view::npos,
           "The GDAL OSM driver must accept XML and PBF");
    constexpr auto parent = R"({"type":"Feature","properties":{"id":"germany","name":"Regional",
        "urls":{"pbf":"https://download.geofabrik.de/europe/germany/germany-latest.osm.pbf"}},
        "geometry":{"type":"Polygon","coordinates":[[[7,49],[9,49],[9,51],[7,51],[7,49]]]}})";
    constexpr auto child = R"({"type":"Feature","properties":{"id":"rheinland-pfalz","name":"Local",
        "urls":{"pbf":"https://download.geofabrik.de/europe/germany/rheinland-pfalz-latest.osm.pbf"}},
        "geometry":{"type":"Polygon","coordinates":[[[7.9,49.9],[8.1,49.9],[8.1,50.1],[7.9,50.1],[7.9,49.9]]]}})";
    constexpr auto azores = R"({"type":"Feature","properties":{"id":"azores","name":"Atlantic",
        "urls":{"pbf":"https://download.geofabrik.de/europe/azores/azores-latest.osm.pbf"}},
        "geometry":{"type":"Polygon","coordinates":[[[-32,37],[-31,37],[-31,39],[-32,39],[-32,37]]]}})";
    constexpr auto outside = R"({"type":"Feature","properties":{"id":"usa","name":"Outside",
        "urls":{"pbf":"https://download.geofabrik.de/north-america/us-latest.osm.pbf"}},
        "geometry":{"type":"Polygon","coordinates":[[[-75,39],[-70,39],[-70,42],[-75,42],[-75,39]]]}})";
    const auto cataloguePath = providerCataloguePath(cache, ChartProvider::openseamap);
    fs::create_directories(cataloguePath.parent_path() / "packages");
    write(cataloguePath, std::string(R"({"type":"FeatureCollection","features":[)") + parent + ',' + child + ',' +
        azores + ',' + outside + "]}");
    const auto catalogue = openProviderDownloadCatalogue(ChartProvider::openseamap, cache, {}, true, {});
    expect(catalogue->size() == 3, "Only eligible Geofabrik packages belong to the community provider");
    const std::string parentId = "openseamap:geofabrik-germany";
    const std::string childId = "openseamap:geofabrik-rheinland-pfalz";
    const auto select = [&](Point point, double radiusNm) {
        return selectOpenSeaMapRadius(point, radiusNm, *catalogue, cache, {});
    };
    const auto local = select({8.0, 50.0}, 1.0);
    expect(local.ids == std::vector{childId} && local.sourceFraction > 0.9999 && !local.marineWater,
           "A small inland radius uses its smallest complete PBF without marine data");
    const auto wider = select({8.0, 50.0}, 12.0);
    expect(wider.ids == std::vector{parentId} && wider.sourceFraction > 0.9999,
           "If a parent fills a geographic gap, do not download its redundant child");
    const auto childPath = providerPackagePath(cache, catalogue->at(childId));
    expect(childPath.extension() == ".pbf", "Regional raw PBF packages use the normal provider cache");
    write(childPath, "cached PBF fixture");
    const auto parentPath = providerPackagePath(cache, catalogue->at(parentId));
    write(parentPath, "cached parent PBF fixture");
    expect(select({8.11, 50.0}, 1.0).ids.back() == parentId, "A cached parent can serve a neighboring request");

    const auto boundary = select({-31.57, 38.0}, 10.0);
    expect(boundary.ids == std::vector{std::string("openseamap:geofabrik-azores")} && boundary.marineWater &&
               boundary.supportedFraction > 0.05 && boundary.sourceFraction < 0.9,
           "A boundary-crossing radius selects the intersecting extract and reports the uncovered share");
    expect(!openseamapRadiusOverlapsCoverage({-74.0, 40.0}, 50.0), "North American requests are outside the footprint");
    expect(!openseamapRadiusOverlapsCoverage({0.0, 30.0}, 10.0), "North African requests are outside the footprint");
    expect(openseamapRadiusOverlapsCoverage({20.0, 84.0}, 500.0),
           "A radius containing the North Pole can still intersect the Svalbard footprint");
    expect(select({-74.0, 40.0}, 50.0).ids.empty(), "Unsupported radii yield no OpenSeaMap sources");
    write(childPath.parent_path() / "local-test.osm", "<osm/>");
    const std::array providers{ChartProvider::openseamap};
    const auto cached = discoverCachedEncSources(cache, false, providers, {}, {});
    expect(cached.archives.contains(childId) && cached.archives.contains("openseamap:local-test") && cached.errors.empty(),
           "Cached regional PBF and local XML use the same discovery route");

    ChartSources sources;
    sources.cacheDirectory = cache / "outside";
    sources.enableNoaa = false;
    sources.offline = true;
    sources.providers = {ChartProvider::openseamap};
    auto automatic = sources;
    automatic.enableNoaa = true;
    automatic.offline = false;
    automatic.automaticRegionalProviders = true;
    expect(noaaCatalogueForView(automatic, providers), "An installed-only community provider must not suppress NOAA");
    std::vector<LoadProgress> updates;
    downloadChartsForRadius(sources, {-74.0, 40.0}, {-75.0, 39.0, -73.0, 41.0}, 50.0,
        [&](LoadProgress update) { updates.push_back(std::move(update)); });
    expect(!fs::exists(sources.cacheDirectory) && updates.size() == 2,
           "An unsupported offline radius needs no catalogue or local provider files");

    const auto& azoresCell = catalogue->at("openseamap:geofabrik-azores");
    const auto alias = providerPackagePath(cache, azoresCell);
    const auto packages = alias.parent_path();
    const auto immutable = packages / ".downloads";
    const auto source = immutable / azoresCell.packageId / "version" / alias.filename();
    fs::create_directories(source.parent_path());
    write(source, "mock regional PBF");
    writeOpenSeaMapPackageMetadata(source, azoresCell);
    fs::create_symlink(source.lexically_relative(packages), alias);

    const auto marineAlias = openseamapMarineWaterPath(cache);
    write(marineAlias, "mock legacy marine archive");
    write(marineAlias.string() + ".source-url", openSeaMapMarineWaterUrl);
    auto inputs = openSeaMapInputs(alias);
    expect(inputs.front() == source && std::ranges::find(inputs, marineAlias) != inputs.end(),
           "A versioned PBF can reuse the legacy shared marine source");

    const auto marine = immutable / openSeaMapMarineWaterPackage / "version" / marineAlias.filename();
    fs::create_directories(marine.parent_path());
    write(marine, "mock immutable marine archive");
    write(marine.string() + ".source-url", openSeaMapMarineWaterUrl);
    fs::remove(marineAlias);
    fs::create_symlink(marine.lexically_relative(packages), marineAlias);
    inputs = openSeaMapInputs(alias);
    expect(std::ranges::find(inputs, fs::path(source.string() + ".coverage.wkb")) != inputs.end() &&
               std::ranges::find(inputs, marine) != inputs.end() &&
               std::ranges::find(inputs, marineAlias) == inputs.end(),
           "Preparation resolves regional and marine aliases to their matching sidecars");
}

void testOpenSeaMapAustralia(const fs::path& cache) {
    const auto feature = [](std::string_view id, std::string_view directory, Bounds bounds) {
        const auto [west, south, east, north] = bounds;
        std::ostringstream row;
        row << R"({"type":"Feature","properties":{"id":")" << id << R"(","name":")" << id
            << R"(","urls":{"pbf":"https://download.geofabrik.de/)" << directory << id << R"(-latest.osm.pbf"}})"
            << R"(,"geometry":{"type":"Polygon","coordinates":[[[)" << west << ',' << south << "],["
            << east << ',' << south << "],[" << east << ',' << north << "],[" << west << ',' << north
            << "],[" << west << ',' << south << "]]]}}";
        return row.str();
    };
    const auto state = [&](std::string_view id, Bounds bounds) {
        return feature(id, "australia-oceania/australia/" + std::string(id) + '/', bounds);
    };
    const auto cataloguePath = providerCataloguePath(cache, ChartProvider::openseamap);
    fs::create_directories(cataloguePath.parent_path() / "packages");
    write(cataloguePath, R"({"type":"FeatureCollection","features":[)" +
        state("victoria", {141, -39.2, 150.4, -34}) + ',' +
        state("south-australia", {129, -39.8, 141, -26}) + ',' +
        state("new-south-wales", {141, -37.7, 154.1, -28.17}) + ',' +
        state("queensland", {138, -28.17, 154.2, -8.9}) + ',' +
        state("tasmania", {143.5, -45, 150, -39.2}) + ',' +
        state("act", {148.8, -35.9, 149.4, -35.12}) + ',' +
        state("western-australia", {109.9, -41.2, 130.3, -12.8}) + ',' +
        feature("australia", "australia-oceania/australia/", {109, -45, 155, -8}) + ',' +
        feature("australia-oceania", "", {108, -47, 157, -7}) + "]}");

    const auto catalogue = openProviderDownloadCatalogue(ChartProvider::openseamap, cache, {}, true, {});
    constexpr std::string_view prefix = "openseamap:geofabrik-";
    expect(catalogue->size() == 6 && !catalogue->contains("openseamap:geofabrik-australia") &&
               !catalogue->contains("openseamap:geofabrik-australia-oceania") &&
               !catalogue->contains("openseamap:geofabrik-western-australia"),
           "OpenSeaMap must admit eastern and southern Australian extracts without admitting whole-continent or western extracts");
    const auto select = [&](Point center) {
        return selectOpenSeaMapRadius(center, 3.0, *catalogue, cache, {});
    };
    struct Port {
        std::string_view state;
        Point center;
    };
    constexpr std::array ports{
        Port{"victoria", {144.91, -37.87}},
        Port{"south-australia", {138.47, -34.83}},
        Port{"new-south-wales", {151.25, -33.86}},
        Port{"queensland", {153.18, -27.35}},
        Port{"tasmania", {147.34, -42.89}}
    };
    for (const auto& port : ports) {
        const auto selection = select(port.center);
        expect(selection.ids == std::vector{std::string(prefix) + std::string(port.state)} &&
                   selection.sourceFraction > 0.9999 && selection.marineWater,
               "An Australian port radius must use its state extract and shared marine geometry");
    }
    const auto canberra = select({149.13, -35.28});
    expect(canberra.ids == std::vector{std::string(prefix) + "act"} && !canberra.marineWater,
           "Canberra selects the smaller ACT extract without marine geometry");
    const auto tweed = select({153.54, -28.17});
    expect(tweed.ids.size() == 2 && tweed.sourceFraction > 0.9999 && tweed.marineWater &&
               std::ranges::find(tweed.ids, "openseamap:geofabrik-new-south-wales") != tweed.ids.end() &&
               std::ranges::find(tweed.ids, "openseamap:geofabrik-queensland") != tweed.ids.end(),
           "A radius crossing the eastern state border selects both required extracts");
    constexpr Point perth{115.8, -32.0};
    expect(!openseamapRadiusOverlapsCoverage(perth, 50.0) && select(perth).ids.empty(),
           "Western Australian radii must not select Australian OpenSeaMap downloads");

    const auto& victoria = catalogue->at("openseamap:geofabrik-victoria");
    write(providerPackagePath(cache, victoria), "cached regional PBF fixture");
    write(openseamapMarineWaterPath(cache), "cached marine polygon archive fixture");
    ChartSources sources;
    sources.cacheDirectory = cache;
    sources.enableNoaa = false;
    sources.offline = true;
    sources.providers = {ChartProvider::openseamap};
    sources.automaticRegionalProviders = true;
    std::vector<LoadProgress> updates;
    downloadChartsForRadius(sources, ports.front().center, {144.84, -37.93, 144.98, -37.81}, 3.0,
        [&](LoadProgress update) { updates.push_back(std::move(update)); });
    expect(std::ranges::any_of(updates, [](const auto& update) {
               return update.label == "openseamap:geofabrik-victoria: cached";
           }) && std::ranges::any_of(updates, [](const auto& update) {
               return update.label == "openseamap:osm-marine-water: cached";
           }), "Automatic radius download uses the same cache for the Melbourne extract and coastal geometry as Europe");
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
    const auto install = [&](ChartProvider provider, std::string identity, std::string file) {
        InventoryRevision revision;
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
    ChartSources reliefSources;
    reliefSources.cacheDirectory = cache;
    reliefSources.enableNoaa = false;
    reliefSources.providers = {ChartProvider::usace};
    reliefSources.offline = true;
    const auto relief = cachedEncReliefCells(reliefSources);
    expect(relief.size() == 1 && relief.front().name == "U37ZZ001" && relief.front().generation &&
               relief.front().source.path == fs::canonical(cache) / generationDirectory / std::string(64, 'a') /
                   "source/U37ZZ001.zip" && relief.front().source.expectedUpdate == 1 &&
               !fs::exists(cache / "features.sqlite"),
           "Relief-only discovery must lease the installed ENC source without a download alias or feature database");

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
    const auto duplicate = providerPackagePath(cache, combined->at(usace));
    fs::create_directories(duplicate.parent_path());
    write(duplicate, "downloaded archive");
    const auto merged = cachedEncReliefCells(reliefSources);
    expect(merged.size() == 2 && std::ranges::count_if(merged, [](const auto& source) {
               return source.name == "U37ZZ001";
           }) == 1 &&
               std::ranges::none_of(merged, [&](const auto& source) { return source.source.path == duplicate; }),
           "Relief-only discovery must prefer the installed generation to a duplicate raw archive");
}

void testRawEncReliefSources(const fs::path& cache) {
    const auto catalogue = providerCataloguePath(cache, ChartProvider::usace);
    fs::create_directories(catalogue.parent_path());
    constexpr auto coverage = "<west>-81</west><south>39</south><east>-80</east><north>40</north>";
    write(catalogue, std::string(header) + cell("U37ZZ001", "7.7 MB", coverage, "02/29/2024") + std::string(footer));
    const auto advertised = readUsaceCatalogue(catalogue, {});
    expect(advertised.size() == 1 && !advertised.front().compilationScale,
           "The cached USACE catalogue does not report the ENC compilation scale");
    const auto archive = providerPackagePath(cache, advertised.front());
    fs::create_directories(archive.parent_path());
    const auto base = cache / "U37ZZ001.000";
    registerGdalDrivers();
    {
        auto* driver = GetGDALDriverManager()->GetDriverByName("S57");
        expect(driver, "Find the S-57 fixture writer");
        const char* const options[]{"S57_CSCL=12000", "S57_INTU=7", nullptr};
        const GdalChart dataset(driver->Create(base.c_str(), 0, 0, 0, GDT_Unknown, options), GDALClose);
        expect(static_cast<bool>(dataset), "Create the relief-only S-57 cell");
        auto* layer = dataset->GetLayerByName("ConnectedNode");
        expect(layer, "Find the S-57 fixture's connected node layer");
        const PortrayalRecord node(OGRFeature::CreateFeature(layer->GetLayerDefn()), OGRFeature::DestroyFeature);
        node->SetField("RCNM", 120);
        node->SetField("RCID", 1);
        node->SetField("RVER", 1);
        node->SetField("RUIN", 1);
        const OGRPoint position(-80.5, 39.5);
        expect(node->SetGeometry(&position) == OGRERR_NONE && layer->CreateFeature(node.get()) == OGRERR_NONE,
               "Write a point for the relief-only S-57 footprint");
    }
    std::ifstream input(base, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(input), {}};
    auto* zip = CPLCreateZip(archive.c_str(), nullptr);
    expect(zip, "Create the raw relief ENC archive");
    const bool written = !bytes.empty() && CPLCreateFileInZip(zip, "ENC_ROOT/U37ZZ001.000", nullptr) == CE_None &&
        CPLWriteFileInZip(zip, bytes.data(), static_cast<int>(bytes.size())) == CE_None && CPLCloseFileInZip(zip) == CE_None;
    expect(CPLCloseZip(zip) == CE_None && written, "Write the raw relief ENC archive");
    write(archive.string() + ".version", advertised.front().packageVersion);

    ChartSources sources;
    sources.cacheDirectory = cache;
    sources.enableNoaa = false;
    sources.providers = {ChartProvider::usace};
    sources.offline = true;
    const auto found = cachedEncReliefCells(sources);
    expect(found.size() == 1 && found.front().name == "U37ZZ001" && !found.front().generation &&
               found.front().source.path == fs::canonical(archive) && !found.front().source.fingerprint.empty() &&
               found.front().source.expectedUpdate == 12 && found.front().compilationScale == 12'000 &&
               found.front().usageBand == chartBandForScale(12'000),
           "Relief-only discovery must read a missing compilation scale from the raw ENC and preserve its publisher update");
    const auto position = mercator(-80.5, 39.5);
    const auto& bounds = found.front().bounds;
    expect(bounds.contains({position.x, position.y, position.x, position.y}) && bounds.east - bounds.west < 1,
           "Relief-only discovery with a missing catalogue scale must use the raw ENC footprint");
    expect(!fs::exists(cache / "chart-inventory.sqlite") && !fs::exists(cache / "features.sqlite") &&
               !fs::exists(cache / generationDirectory),
           "Discovering raw relief inputs must create no 2D chart state");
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
    const auto pattern = (fs::temp_directory_path() / "bbn-provider-catalog-XXXXXX").string();
    auto temp = pattern;
    if (!::mkdtemp(temp.data())) {
        std::cerr << "Cannot create a temporary catalog fixture\n";
        return 1;
    }
    try {
        testUsace(fs::path(temp) / "usace.xml");
        testBrazil(fs::path(temp) / "brazil.html");
        testPeru(fs::path(temp) / "peru.html");
        testRegionalDiscovery();
        testOpenSeaMap(fs::path(temp) / "openseamap");
        testOpenSeaMapAustralia(fs::path(temp) / "openseamap-australia");
        testDownloadRadiusCachedPackages(fs::path(temp) / "download-radius");
        testDownloadRadiusCatalogue(fs::path(temp) / "download-radius-catalogue");
        testCachedEncDiscovery(fs::path(temp) / "cached-encs");
        testInstalledEncCatalogues(fs::path(temp) / "installed-encs");
        testRawEncReliefSources(fs::path(temp) / "raw-relief-encs");
        testViewportTransferCancellation();
        fs::remove_all(temp);
    } catch (const std::exception& error) {
        std::error_code ignored;
        fs::remove_all(temp, ignored);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
