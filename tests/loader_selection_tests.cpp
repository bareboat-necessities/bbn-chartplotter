/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "facade/runtime/loader_selection.hpp"
#include "charts/chart_plan.hpp"
#include "charts/inland_overview.hpp"
#include "core/navigation.hpp"
#include "downloader/osea_catalog.hpp"
#include "downloader/peru_raster_catalog.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

using namespace chart;
using namespace chart::loader_detail;

void expect(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

void vectorTransitions() {
    using namespace std::chrono_literals;
    expect(idleMeshJobs(8, 999ms) == 0 && idleMeshJobs(8, 1s) == 1 &&
           idleMeshJobs(8, 3s) == 2 && idleMeshJobs(8, 6s) == 4,
           "Idle preparation should ramp up only after the viewport settles");
    expect(idleMeshJobs(1, 10s) == 1 && idleMeshJobs(2, 10s) == 1 && idleMeshJobs(3, 10s) == 2,
           "Leave capacity for visible charts on small pools");
    constexpr auto budget = 96U * 1024 * 1024;
    OseaSlice slice{};
    slice.length = 4'508'251;
    slice.featureCount = 16'631;
    expect(canWarmOsea(slice, budget), "A small adjacent Baltic tile should be prepared");
    expect(!canWarmOsea(slice, budget / 4), "Respect a smaller temporary memory budget");
    slice.featureCount = 119'724;
    expect(!canWarmOsea(slice, budget), "Dense speculative imports must include the feature index");
    slice.length = 23'093'976;
    slice.featureCount = 4'083;
    expect(!canWarmOsea(slice, budget), "Count the full shared slice even for a sparse band");
    expect(navigationVector("US5NYCDG") && navigationVector("openseamap:b2_20_60") &&
           !navigationVector("file:US5NYCDG") && !navigationVector("peru:1"),
           "Only downloaded NOAA and community cells should enable vector tracking");
    Chart empty;
    empty.inventoryId = "openseamap:neighbour";
    Chart surface;
    surface.inventoryId = "openseamap:centre";
    surface.tiles.emplace_back();
    std::vector<Chart> queued(8);
    for (auto& item : queued) item.inventoryId = empty.inventoryId;
    expect(!canQueueChart(queued, empty) && canQueueChart(queued, surface),
           "Empty light queries must be bounded separately from surface pages");
    queued.emplace_back().tiles.emplace_back();
    expect(canQueueChart(queued, surface), "A second geometry page should still fit");
    queued.emplace_back().tiles.emplace_back();
    expect(!canQueueChart(queued, surface), "A suspended viewer must still backpressure geometry");

    auto catalogue = std::make_shared<ProviderCatalogue>();
    ChartSources sources;
    sources.providerCatalogue = catalogue;
    auto& cell = (*catalogue)[surface.inventoryId];
    cell.usage = 2;
    expect(!usesOseaPreview(sources, surface.inventoryId), "General coverage is scale independent");
    cell.usage = 5;
    expect(usesOseaPreview(sources, surface.inventoryId), "A harbour preview may depend on zoom");

    const auto viewport = [](double scale) {
        auto view = noaaViewport(View{{0, 0}, scale * 0.00028}, {960, 600});
        view.quilt = std::make_shared<ChartQuilt>();
        return view;
    };
    const auto harbour = viewport(9750);
    const auto away = vectorZoomViews(harbour, -1);
    expect(away.size() == 1 && away.front().maxUsageBand == 5 && away.front().quilt == harbour.quilt &&
           away.front().meshViewport->required.contains(harbour.meshViewport->required),
           "Two zoom steps out must choose the neighbouring band with the same quilt");
    auto overview = viewport(2200000);
    const auto closer = vectorZoomViews(overview, 1);
    expect(closer.size() == 1 && closer.front().maxUsageBand == 2,
           "The Baltic overview must predict general coverage on the first zoom");
    overview.logicalSize.reset();
    expect(vectorZoomViews(overview, 1).empty(), "A noninteractive view must not speculate");
}

void rasterMotion() {
    auto camera = [](double x, double y, double metres) {
        NoaaViewport view{{-1, -1, 1, 1}, 5};
        Bounds visible{x - 640 * metres, y - 400 * metres, x + 640 * metres, y + 400 * metres};
        view.meshViewport = ChartPageRequest{visible, visible, metres, visible};
        return view;
    };
    const auto initial = camera(0, 0, 1);
    const auto east = rasterReadAhead(camera(20, 0, 1), initial);
    expect(east.size() == 1 && east[0].rasterRequired == Bounds{660, -400, 916, 400},
           "An eastward pan should warm only the leading strip");
    const auto diagonal = rasterReadAhead(camera(-250, 80, 1), initial);
    expect(diagonal.size() == 2 && diagonal[0].required.west == -1402 && diagonal[1].required.south == 480,
           "A rapid diagonal pan needs two bounded strips");
    const auto wrap = rasterReadAhead(camera(10 - worldWidth / 2, 0, 1), camera(worldWidth / 2 - 10, 0, 1));
    expect(wrap.size() == 1 && wrap[0].required.west == 650 - worldWidth / 2, "Date line pan reversed direction");
    expect(rasterReadAhead(camera(5000, 0, 1), initial).empty(), "A jump should discard speculative work");
    const auto zoom = rasterReadAhead(camera(40, -30, std::exp2(-0.25)), initial);
    expect(zoom.size() == 1 && std::abs(zoom[0].metresPerPixel - std::sqrt(0.5)) < 1e-8 &&
           std::abs(zoom[0].required.center().x - 40 * (1 + std::exp2(-0.25))) < 1e-8,
           "Zoom prediction should follow the cursor by one wheel step");
    const auto out = rasterReadAhead(camera(0, 0, std::exp2(0.25)), initial);
    expect(out.size() == 1 && std::abs(out[0].metresPerPixel - std::sqrt(2.0)) < 1e-8,
           "Zooming out predicted a finer page");
    expect(rasterScaleForView(74999, 75001) > 75000 && rasterScaleForView(75001, 74999) < 75000 &&
           rasterScaleForView(70000, 75001) < 75000 && rasterScaleForView(81000, 74999) > 75000 &&
           rasterScaleForView(25000, 75001) == 25000, "Raster hysteresis stuck or oscillated at the Santos boundary");
}

void pageAndPortrayal() {
    NoaaViewport view{{-1, -1, 1, 1}, 6};
    const Bounds required{-10, -10, 10, 10};
    const Bounds visible{-5, -5, 5, 5};
    view.meshViewport = ChartPageRequest{required, required, 2, visible};
    ResidentCharts charts;
    auto& cell = charts["cell"];
    cell.bounds = {-20, -20, 20, 20};
    cell.page = ChartMeshPage{visible};
    cell.portrayalRevision = 4;
    const ResidencyView residents{charts, 4};
    expect(!residents.current("cell", view), "Vector margins must fit inside the resident page");
    cell.page = ChartMeshPage{required};
    expect(residents.current("cell", view), "Full page with current portrayal was rejected");
    cell.page->previewScale = 5000;
    cell.awaitingRefinement = true;
    expect(covers(cell, view) && !residents.current("cell", view),
           "A spatial preview should display while still requesting the full generation");
    view.meshViewport->metresPerPixel = 1;
    expect(!covers(cell, view), "Zooming in beyond a spatial query must expose finer detail");
    view.meshViewport->metresPerPixel = 2;
    cell.bounds = {30, 30, 40, 40};
    Chart neighbor;
    neighbor.bounds = cell.bounds;
    neighbor.meshPage = cell.page;
    expect(!needsOseaRefinement(neighbor), "An empty offscreen light query should not index the whole cell");
    neighbor.tiles.emplace_back();
    expect(needsOseaRefinement(neighbor), "A light reaching the view still needs refinement");
    neighbor.tiles.clear();
    neighbor.bounds = {worldWidth, 0, worldWidth + 10, 10};
    expect(needsOseaRefinement(neighbor), "An in-view cell across the date line still needs refinement");
    cell.awaitingRefinement = false;
    expect(residents.current("cell", view), "An empty offscreen light query must settle for this view");
    cell.page->region = visible;
    expect(!covers(cell, view), "Offscreen light queries must be refreshed after panning beyond the page");
    cell.bounds = {-20, -20, 20, 20};
    cell.page = ChartMeshPage{required};
    cell.awaitingRefinement = false;
    ++cell.portrayalRevision;
    expect(!residents.current("cell", view), "A different vector portrayal was accepted");
    cell.raster = true;
    cell.page = ChartMeshPage{visible};
    cell.rasterRequestScale = 2;
    cell.awaitingRefinement = true;
    expect(covers(cell, view) && !residents.current("cell", view),
           "An interrupted first pass must retain usable coverage and request refinement again");
    cell.awaitingRefinement = false;
    expect(residents.current("cell", view), "Raster coverage uses the visible extent and ignores vector revisions");
    view.meshViewport->metresPerPixel = 1;
    expect(!residents.current("cell", view), "A different raster scale needs a new page");
    cell.rasterSamplingFloor = 2;
    expect(residents.current("cell", view), "A page at native resolution should be reused");
}

void visibleAndPinned() {
    NoaaViewport view{{-1, -1, 1, 1}, 6};
    const Bounds box{-10, -10, 10, 10};
    view.meshViewport = ChartPageRequest{box, box, 1};
    ResidentCharts charts;
    for (auto id : {"ready", "stale", "retry", "wrapped", "away"}) {
        auto& cell = charts[id];
        cell.bounds = box;
        cell.portrayalRevision = 1;
    }
    charts.at("ready").portrayalRevision = 2;
    charts.at("away").bounds = {30, 30, 50, 50};
    charts.at("wrapped").bounds = {worldWidth - 2, -1, worldWidth + 2, 1};
    const ResidencyView residents{charts, 2};
    expect(residents.anyOnScreen(view), "Returning to a resident area should allow immediate chart selection");
    auto outside = view;
    outside.meshViewport->required = {100, 100, 120, 120};
    expect(!residents.anyOnScreen(outside), "A distant cold view should still wait for discovery");
    outside.meshViewport->required = {30 + worldWidth, 30, 50 + worldWidth, 50};
    expect(residents.anyOnScreen(outside), "Resident chart discovery must include the next world copy");
    NoaaViewSelection selection;
    selection.visible = {"ready", "new", "stale"};
    selection.nearby = {"predicted"};
    const std::vector<std::string> pinned{"stale", "wrapped", "away", "retry", "absent"};
    const RetryTimes deferred{{"retry", {}}};
    expect(residents.missing(selection, view, pinned, deferred) ==
               std::vector<std::string>{"new", "stale", "wrapped"},
           "Load visible cells first and include only eligible pinned cells once");
    view.meshViewport.reset();
    expect(residents.pinnedOnScreen("away", view), "Without a viewport all resident pins are candidates");
}

void optionalCoverage() {
    ProviderCatalogue catalogue;
    for (const auto& [id, band] : {std::pair{"openseamap:b2_0_0", 2U}, {"openseamap:b3_0_0", 3U}, {"openseamap:b4_0_0", 4U}}) {
        ProviderCell cell;
        cell.provider = ChartProvider::openseamap;
        cell.usage = band;
        cell.osea = std::make_shared<OseaSlice>();
        catalogue.emplace(id, cell);
    }
    const std::vector<std::string> all{"US4TEST1", "openseamap:b4_0_0", "openseamap:b3_0_0", "openseamap:b2_0_0"};
    const auto drop = [&](const ResidentCharts& residents, std::vector<std::string> pinned, unsigned band) {
        DesiredCharts desired;
        desired.charts = desired.unavailable = all;
        desired.pinned = std::move(pinned);
        dropOptionalCoverage(desired, residents, &catalogue, band);
        return std::pair{desired.charts, desired.unavailable};
    };
    using Ids = std::vector<std::string>;
    const Ids own{all[0], all[1]};
    expect(drop({}, {}, 4) == std::pair{own, own}, "A missing broader chart must not block a safety profile");
    expect(drop({{all[2], {}}}, {}, 4) == std::pair{Ids{all[0], all[1], all[2]}, own},
           "Charts on screen must change their safety profile together");
    expect(drop({}, {all[3]}, 4) == std::pair{Ids{all[0], all[1], all[3]}, Ids{all[0], all[1], all[3]}},
           "A pinned chart is never optional");
    expect(drop({}, {}, 2) == std::pair{all, all}, "Charts of the view's own band remain required");
}

void rasterPrediction() {
    const auto view = noaaViewport({mercator(-77.17, -12.04), 3}, {1000, 640});
    ProviderCell cell;
    cell.provider = ChartProvider::peru;
    cell.coverage = {{-77.26, -12.08, -77.11, -11.98}};
    const auto in = neighborRasterPage(view, {.zoom = 1}, cell);
    const auto out = neighborRasterPage(view, {.zoom = -1}, cell);
    const auto east = neighborRasterPage(view, {.east = 1}, cell);
    expect(in && out && in->metresPerPixel < 3 && out->metresPerPixel > 3 &&
           in->required.center() == view.view->center, "Predict one wheel step at the focus");
    expect(east && east->required.center().x > view.meshViewport->rasterRequired->east &&
           east->required.east - east->required.west <= 256 * east->metresPerPixel,
           "Limit raster speculation to a small patch across the leading pan edge");
    cell.coverage = {{-81, -4, -80, -3}};
    expect(!neighborRasterPage(view, {}, cell), "Do not sample a distant sheet");
}

void inlandDownloads() {
    namespace fs = std::filesystem;
    auto path = (fs::temp_directory_path() / "chart_api-inland-XXXXXX").string();
    expect(mkdtemp(path.data()), "Cannot create inland cache");
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ignored; fs::remove_all(path, ignored); }
    } cleanup{path};
    ChartSources sources;
    sources.cacheDirectory = path;
    sources.providers.assign(automaticChartProviders.begin(), automaticChartProviders.end());
    sources.prefetchNm = 1; // In-view packages are independent of the off-screen radius.
    auto catalogue = std::make_shared<ProviderCatalogue>();
    sources.providerCatalogue = catalogue;
    const auto add = [&](ChartProvider provider, std::string name, std::string package, Bounds coverage) {
        ProviderCell cell;
        cell.provider = provider;
        cell.cell = name;
        cell.packageId = package;
        cell.packageUrl = "https://example.invalid/" + package + ".zip";
        cell.coverage = {coverage};
        catalogue->emplace(cell.id(), cell);
        return cell.id();
    };
    const auto near = add(ChartProvider::elwis, "NEAR", "WW1", {9.8, 51, 10.2, 51.3});
    const auto far = add(ChartProvider::elwis, "FAR", "WW1", {13.3, 52.4, 13.5, 52.6});
    const auto lahn = add(ChartProvider::elwis, "LAHN", "WW28", {7.60, 50.30, 7.65, 50.32});
    const auto local = add(ChartProvider::elwis, "LOCAL", "WW2", {9, 50, 10, 51});
    catalogue->at(local).packageUrl.clear();
    const auto us = add(ChartProvider::usace, "U37AG001", "U37AG001", {-80.02, 40.44, -79.51, 40.83});
    const Point size{1280, 800};
    const auto germany = noaaViewport({mercator(10, 51.1), 2000}, size);
    const auto states = noaaViewport({mercator(-88, 39), 2200}, size);
    using Ids = std::vector<std::string>;
    expect(germany.maxUsageBand == 1 && states.maxUsageBand == 1 &&
           inlandViewportDownloads(sources, germany, {}, {}) == Ids{near, lahn} &&
           inlandViewportDownloads(sources, states, {}, {}) == Ids{us},
           "Overview must queue in-view ZIPs once by nearest member without a river under the camera");
    std::vector<ChartInventoryCell> cells;
    appendViewportCells(cells, *catalogue, path, germany);
    expect(cells.empty(), "An overview must not wait for every waterway cell to be prepared");
    const auto german = inlandOverviewProviders(germany, {});
    const auto american = inlandOverviewProviders(states, {});
    expect(german.contains(ChartProvider::elwis) && !german.contains(ChartProvider::usace) &&
           american.contains(ChartProvider::usace) && !american.contains(ChartProvider::elwis) &&
           inlandOverviewProviders(germany, ChartProviderSelection{0}).mask == 0,
           "Only show the enabled inland overview for this country");
    const auto largeScreen = noaaViewport({mercator(10, 51.1), 750}, {2560, 2160});
    appendViewportCells(cells, *catalogue, path, largeScreen);
    expect(largeScreen.maxUsageBand == 2 && !cells.empty() &&
           inlandOverviewProviders(largeScreen, {}).contains(ChartProvider::elwis),
           "High-resolution country views need overview lines in the viewer and cells for headless preparation");
    cells.clear();
    const auto close = noaaViewport({mercator(7.62, 50.31), 10}, size);
    appendViewportCells(cells, *catalogue, path, close);
    expect(!cells.empty() && inlandOverviewProviders(close, {}).mask == 0,
           "The detailed chart should take over near the Lahn");
    expect(inlandViewportDownloads(sources, germany, Ids{far}, {{lahn, {}}}).empty(),
           "Do not repeat a visible package or a recently failed download");
    auto hidden = germany;
    auto quilt = std::make_shared<ChartQuilt>();
    quilt->hidden.insert(near);
    hidden.quilt = quilt;
    expect(inlandViewportDownloads(sources, hidden, {}, {}) == Ids{lahn, far},
           "A hidden member must not promote or suppress another member of the same package");
    const auto file = providerPackagePath(path, catalogue->at(lahn));
    fs::create_directories(file.parent_path());
    std::ofstream(file) << "cached";
    expect(inlandViewportDownloads(sources, germany, {}, {}) == Ids{near}, "A cached ZIP was scheduled again");
    const auto europe = noaaViewport({mercator(10, 51), 8000}, size);
    expect(inlandViewportDownloads(sources, europe, {}, {}).empty(),
           "Zooming out of Germany must not keep old waterway requests");
    sources.offline = true;
    expect(inlandViewportDownloads(sources, germany, {}, {}).empty(), "Offline inland download");
    sources.offline = false;
    sources.prefetchNm = 0;
    expect(inlandViewportDownloads(sources, states, {}, {}).empty(), "Disabled inland read-ahead");
    sources.prefetchNm = 200;
    sources.providers = {ChartProvider::openseamap};
    expect(inlandViewportDownloads(sources, germany, {}, {}).empty() &&
           inlandViewportDownloads(sources, states, {}, {}).empty(), "Disabled inland layers leaked queued work");
}

void peruDownloads() {
    namespace fs = std::filesystem;
    auto path = (fs::temp_directory_path() / "chart_api-peru-XXXXXX").string();
    expect(mkdtemp(path.data()), "Cannot create Peru cache");
    struct Cleanup {
        fs::path path;
        ~Cleanup() { std::error_code ignored; fs::remove_all(path, ignored); }
    } cleanup{path};
    ChartSources sources;
    sources.cacheDirectory = path;
    sources.providers = {ChartProvider::peru};
    sources.providerCatalogue = openProviderCatalogue(ChartProvider::peru, path, {}, false, {});

    const Point size{1280, 800};
    Navigation camera;
    const auto sw = mercator(-82, -19), ne = mercator(-68, 1);
    camera.fit({sw.x, sw.y, ne.x, ne.y}, size, 1.0);
    const auto country = noaaViewport(camera.view(), size);
    std::vector<ChartInventoryCell> cells;
    appendViewportCells(cells, *sources.providerCatalogue, path, country);
    const auto plan = chartCellsForViewportAndNearby(country, cells, path, false, false, false, {}, sources.prefetchNm);
    const auto downloads = peruViewportDownloads(sources, country, plan.visible, {});
    expect(plan.visible.size() == 104 && downloads.empty() && plan.visible.front() == "peru:126",
           "Show all 104 sheets in the national view, loading the coast before the insets");
    for (const auto& sheet : peruRasterSheets()) {
        expect(std::ranges::count(plan.visible, sheet.id()) == 1,
               "Every Amazon, Ucayali and national sheet should be displayed once");
    }
    // The December 16 KAP reference uses rectangle containment. Radius
    // selection includes all overlapping sheets even when one is eclipsed.
    using Ids = std::vector<std::string>;
    const auto check = [&](double lon, double lat, const Ids& expected) {
        const Bounds tiny{lon - 0.00001, lat - 0.00001, lon + 0.00001, lat + 0.00001};
        expect(peruRasterCoverageIntersects(tiny) == !expected.empty(), "Peru discovery hint disagrees with KAPs");
        auto found = chartCellsWithinRadius({lon, lat}, 0.0001, cells, path, false, false, false);
        std::ranges::sort(found);
        expect(found == expected, "Incorrect radius selection at a verified Peru coordinate");
        const auto camera = noaaViewport({mercator(lon, lat), 0.25}, size);
        const auto selected = chartCellsForViewportAndNearby(camera, cells, path, false, false, false, {}, 0);
        expect(selected.nearby.empty() && selected.visible.empty() == expected.empty() &&
               std::ranges::all_of(selected.visible, [&](const auto& id) {
                   return std::ranges::find(expected, id) != expected.end();
               }), "Read-ahead disabled should select only visible sheets");
    };
    check(-73.80, -10.66, {"peru:5301-01"});
    check(-74.50, -8.41, {"peru:5301-23", "peru:5301-24"});
    check(-75.01, -7.33, {"peru:5301-34"});
    check(-73.25, -3.73, {"peru:4101-06", "peru:4151"});
    check(-76.12, -5.89, {"peru:5231"});
    check(-70.02, -4.35, {"peru:4101-25"});
    check(-72.40, -4.43, {});
    check(-77.15, -12.04, {"peru:2235"});
    check(-81.00, -3.98, {"peru:111", "peru:112", "peru:1121"});
    const auto pucallpa = noaaViewport({mercator(-74.50, -8.41), 6}, size);
    expect(peruViewportDownloads(sources, pucallpa, {}, {{"peru:5301-23", {}}}) == Ids{"peru:5301-24"},
           "A deferred transfer must not block the adjacent Pucallpa sheet");
    auto hidden = pucallpa;
    auto quilt = std::make_shared<ChartQuilt>();
    quilt->hidden.insert("peru:5301-23");
    hidden.quilt = std::move(quilt);
    expect(peruViewportDownloads(sources, hidden, {}, {}) == Ids{"peru:5301-24"},
           "Do not prefetch a hidden river sheet through the in-view download pass");
    CellCancellation pan({"peru:4101-23", "peru:5301-23"}, sources.providerCatalogue);
    const auto amazon = pan.transferToken("peru:4101-23");
    const auto ucayali = pan.transferToken("peru:5301-23");
    pan.keepOnly(Ids{"peru:5301-23"});
    expect(amazon.stop_requested() && !ucayali.stop_requested(), "Stop the old 2301.KAP transfer after a pan");
    sources.prefetchNm = 1;
    const auto wide = noaaViewport({mercator(-75, -9), 19000}, {480, 320});
    const auto small = chartCellsForViewportAndNearby(wide, cells, path, false, false, false, {}, sources.prefetchNm);
    expect(small.visible.size() == 104 && small.nearby.empty() && small.visible.front() == "peru:126",
           "Small displays and short read-ahead radii must keep the river and coastal sheets visible");
    const auto port = noaaViewport({mercator(-80.39, -3.45), 6}, size);
    const auto close = chartCellsForViewportAndNearby(port, cells, path, false, false, false, {}, sources.prefetchNm);
    expect(close.visible == std::vector<std::string>{"peru:1112"} &&
           peruViewportDownloads(sources, port, close.visible, {}) == std::vector<std::string>{"peru:111"},
           "In a fully covered harbour, draw only the inset and cache the coast for zooming out");
    const auto gap = noaaViewport({mercator(-72.4, -4.43), 10}, size);
    expect(chartCellsForViewportAndNearby(gap, cells, path, false, false, false, {}, 0).visible.empty() &&
           peruViewportDownloads(sources, gap, {}, {}).empty(), "Do not draw or fetch 4101 between its river panels");

    const auto lima = noaaViewport({mercator(-77.14, -12.04), 120}, size);
    const auto callao = providerPackagePath(path, sources.providerCatalogue->at("peru:2235"));
    fs::create_directories(callao.parent_path());
    std::ofstream(callao) << "already cached";
    expect(peruViewportDownloads(sources, lima, {}, {{"peru:2239", {}}}) == std::vector<std::string>{"peru:2231"},
           "Skip cached, deferred and out-of-view sheets");
    const auto world = noaaViewport({mercator(-74, -9), worldWidth / size.x}, size);
    expect(peruViewportDownloads(sources, world, {}, {}).empty(), "World overview must stay on the basemap");
    sources.offline = true;
    expect(peruViewportDownloads(sources, country, {}, {}).empty(), "Do not download offline");
    sources.offline = false;
    sources.prefetchNm = 0;
    expect(peruViewportDownloads(sources, country, {}, {}).empty(), "Respect disabled read-ahead");
    sources.prefetchNm = 200;
    sources.providers.clear();
    expect(peruViewportDownloads(sources, country, {}, {}).empty(), "A disabled layer retains no download work");
}

void predictedTransfers() {
    auto catalogue = std::make_shared<ProviderCatalogue>();
    const std::string first = "openseamap:first", next = "openseamap:next", peru = "peru:2231";
    for (const auto& id : {first, next, peru}) {
        auto& cell = (*catalogue)[id];
        cell.provider = id == peru ? ChartProvider::peru : ChartProvider::openseamap;
        cell.packageId = "shared";
    }
    CellCancellation pan({first, peru}, catalogue);
    const auto pack = pan.transferToken(first);
    const auto sheet = pan.transferToken(peru);
    const std::vector<std::string> adjacent{next};
    expect(!pan.keepPredictedTransfer(adjacent), "A queued prediction must yield to the foreground");
    pan.setPackageTransferring(first, true);
    expect(!pan.keepPredictedTransfer({}) && !pan.keepPredictedTransfer(std::vector{peru}) &&
           !pan.keepPredictedTransfer(std::vector{next, peru}) &&
           !pan.keepPredictedTransfer(std::vector{next, std::string{"local"}}),
           "An unrelated transfer must not delay a cached, mixed or already resident view");
    expect(pan.keepPredictedTransfer(std::vector{first, next}) && pan.keepPredictedTransfer(adjacent),
           "Pans between members of an active pack must keep a single transfer");
    expect(pan.cancelled(first) && pan.cancelled(peru) && !pack.stop_requested() && sheet.stop_requested(),
           "Keep only the package, never the old pages or a similarly named package from another provider");
    pan.setPackageTransferring(first, false);
    expect(!pan.keepPredictedTransfer(adjacent), "A committed pack must release the foreground");

    for (const auto& id : {peru, std::string{"US5NYCBG"}}) {
        CellCancellation zoom({id}, catalogue);
        const auto transfer = zoom.transferToken(id);
        zoom.setPackageTransferring(id, true);
        expect(zoom.keepPredictedTransfer(std::vector{id}) && zoom.cancelled(id) && !transfer.stop_requested(),
               "The predicted sheet should survive a scale change independently of its preparation");
        zoom.keepOnly({});
        expect(transfer.stop_requested() && !zoom.keepPredictedTransfer(std::vector{id}),
               "A second movement must be able to cancel the retained transfer");
    }
}

void sourcesAndMotion() {
    ChartSources sources;
    auto catalogue = std::make_shared<ProviderCatalogue>();
    (*catalogue)["brasil:one"].packageSource = PackageSource::brazilSnapshot;
    (*catalogue)["elwis:two"] = {};
    sources.providerCatalogue = catalogue;
    ChartInventoryCell local;
    const LocalCells index{{"elwis:two", &local}};
    assign(sources, {"brasil:one", "elwis:two", "US5TESTA"}, index);
    expect(sources.localCells.size() == 1 && sources.localCells.front() == &local &&
               sources.noaaCells == std::vector<std::string>{"US5TESTA"} &&
               sources.remoteCells == std::vector<std::string>{"brasil:one"}, "Local overrides must win");
    expect(snapshotOnly(sources, "brasil:one") && !installedOnly(sources, "brasil:one") &&
               installedOnly(sources, "elwis:two"), "Snapshot and installed packages were confused");
    expect(unknownRegionalCell(sources, "peru:missing") && !unknownRegionalCell(sources, "US5TESTA"),
           "Only unknown qualified IDs need regional catalogue refresh");
    assign(sources, {}, index);
    expect(sources.localCells.empty() && sources.remoteCells.empty() && sources.noaaCells.empty(),
           "An empty batch must clear every source list");

    NoaaViewport before{{178, -2, -178, 2}, 4, std::pair{179.0, 0.0}};
    NoaaViewport after{{179, -1, -179, 1}, 5, std::pair{-179.0, 0.0}};
    const auto pan = updateMotion({}, before, after);
    expect(std::abs(pan.east - 1.2) < 1e-9 && pan.zoom == 1, "Date line pan lost direction or zoom");
    after.center = std::pair{0.0, 0.0};
    const auto jump = updateMotion(pan, before, after);
    expect(jump.east == 0 && jump.north == 0 && jump.zoom == 1, "A jump must reset only the pan prediction");
}

} // namespace

int main() {
    try {
        vectorTransitions();
        rasterMotion();
        pageAndPortrayal();
        optionalCoverage();
        visibleAndPinned();
        rasterPrediction();
        inlandDownloads();
        peruDownloads();
        predictedTransfers();
        sourcesAndMotion();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
