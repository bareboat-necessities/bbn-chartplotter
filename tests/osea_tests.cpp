/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "facade/runtime/background_loader.hpp"
#include "charts/inventory_store.hpp"
#include "charts/cached_coverage.hpp"
#include "charts/pack_roots.hpp"
#include "charts/loading/detail.hpp"
#include "platform/files.hpp"
#include <SDL.h>
#include "cache/cache_lock.hpp"
#include "charts/chart_plan.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/charts.hpp"
#include "downloader/osea_catalog.hpp"
#include "downloader/provider_viewport.hpp"
#include "enc/catalogue_mark_spool.hpp"
#include "enc/chart_row.hpp"
#include "enc/feature_model_gdal.hpp"
#include "enc/osea.hpp"
#include "noaa/noaa_catalog.hpp"
#include "portrayal/osea_density.hpp"
#include "enc/s101_text.hpp"
#include "enc/s57_crosswalk.hpp"
#include "portrayal/osea_water.hpp"
#include "portrayal/community_symbols.hpp"
#include "portrayal/enc.hpp"
#include "portrayal/native_enc/community.hpp"
#include "portrayal/native_enc/scan.hpp"
#include "portrayal/chart1_instructions.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"

#include "osea/slice.hpp"
#include "third_party/osea/reader.hpp"
#include "third_party/osea/hydro.hpp"
#include <nlohmann/json.hpp>
#include <ogr_geometry.h>
#include <openssl/sha.h>
#include <zstd.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <set>

namespace {

using namespace chart;
namespace fs = std::filesystem;
using Json = nlohmann::json;

void require(bool success, const char* error) {
    if (!success) throw std::runtime_error(error);
}

void rejects(auto action, int line = __builtin_LINE()) {
    try {
        action();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error("Invalid input was accepted at line " + std::to_string(line));
}

std::string digest(const std::string& data) {
    unsigned char bytes[32];
    SHA256(reinterpret_cast<const unsigned char*>(data.data()), data.size(), bytes);
    std::string result;
    for (auto c : bytes) {
        result += "0123456789abcdef"[c >> 4];
        result += "0123456789abcdef"[c & 15];
    }
    return result;
}

osea::Feature row(std::string id, std::string type, Json attributes, std::vector<osea::Path> geometry) {
    osea::Feature f;
    f.id = std::move(id);
    f.type = std::move(type);
    f.classCode = osea::vocabulary::lookup<osea::vocabulary::classNames>(f.type);
    f.attributes = std::move(attributes);
    f.source = Json::object();
    f.geometry = std::move(geometry);
    return f;
}

osea::Feature mark(std::string id, std::string type, Json attributes, osea::Point at, bool owner = true) {
    auto f = row(std::move(id), std::move(type), std::move(attributes), {{osea::Path::point, {at}}});
    f.anchor = at;
    f.ownsSymbol = owner;
    return f;
}

// An island in unsurveyed water, a real shoreline, a buoy and grouped lights.
// Construct the actual on-disk format so this test needs no network.
std::string tile(const std::string& name = "B42", unsigned views = osea::detailViews, bool secondIsland = false) {
    using enum osea::Path::Kind;
    const auto square = [](osea::Path::Kind kind, std::int32_t x, std::int32_t y, std::int32_t size) {
        return osea::Path{kind, {{x, y}, {x + size, y}, {x + size, y + size}, {x, y + size}, {x, y}}};
    };
    constexpr std::int32_t south = 500000000, shore = south + 500000, side = 500000;
    auto land = row("land", "LandArea", Json::object(), {square(exterior, 500000, shore, side)});
    auto sea = row("water", "UnsurveyedArea", Json::object(),
                   {square(exterior, 0, south, 2500000), square(hole, 500000, shore, side)});
    land.realEdges = {{line, {{500000, shore}, {1000000, shore}}}};
    if (secondIsland) {
        land.geometry.push_back(square(exterior, 1500000, shore, side));
        land.realEdges.push_back({line, {{1500000, shore}, {2000000, shore}}});
        sea.geometry.push_back(square(hole, 1500000, shore, side));
    }
    auto buoy = mark("n42/LateralBuoy", "LateralBuoy", {{"scaleMinimum", 7999U}, {"colour", {4}},
                     {"categoryOfLateralMark", 2}}, {1250000, 501250000});
    buoy.source = {{"seamark:name", name}, {"seamark:type", "buoy_lateral"}};
    buoy.provenance = 1704067200U;
    const Json rhythm = {{"lightCharacteristic", 2}, {"signalPeriod", 9}, {"signalGroup", {"3"}}};
    auto sector = rhythm;
    sector["lightSector"] = Json::array({Json{{"colour", {3}}}, Json{{"colour", {4}}}});
    const osea::Point station{1280000, 501250000};
    auto field = mark("n45/MooringArea", "MooringArea", {{"scaleMinimum", 7999U}, {"categoryOfMooringArea", {1, 2}}}, station);
    field.source = {{"seamark:name", "Cala"}};
    const std::vector<test::OseaBlock> blocks{{{land, sea}}, {{
        buoy,
        mark("n43/LightAllAround", "LightAllAround", {{"scaleMinimum", 7999U}, {"rhythmOfLight", rhythm}},
             {1260000, 501250000}),
        mark("n44/LightSectored", "LightSectored", {{"scaleMinimum", 7999U},
             {"sectorCharacteristics", Json::array({sector})}}, {1270000, 501250000}),
        mark("n45/SeabedArea", "SeabedArea", {{"scaleMinimum", 7999U},
             {"surfaceCharacteristics", {{{"natureOfSurface", 1}}, {{"natureOfSurface", 4}}}},
             {"featureName", Json::array({Json{{"name", "Cala"}}})}}, station, false),
        field,
        mark("n45/RestrictedArea", "RestrictedArea", {{"scaleMinimum", 7999U}, {"restriction", {1}}}, station, false),
    }, 7999}};
    const double size = views == osea::bandBit(3) ? 1.25 : .25;
    return test::oseaSlice(blocks, {0, 50, size, 50 + size}, views);
}

void testPrediction(const fs::path& cache, const ProviderCell& sample) {
    const ChartViewport view{{0.1, 50.1, 0.2, 50.2}, 4, std::pair{0.15, 50.15}};
    ProviderCatalogue catalogue;
    const auto add = [&](std::string id, unsigned band, std::uint64_t size) {
        auto cell = sample;
        cell.cell = id;
        cell.usage = band;
        cell.compilationScale = osea::bands[band - 1].scale;
        cell.coverage = {{0., 50., .25, 50.25}};
        auto slice = std::make_shared<OseaSlice>(*cell.osea);
        slice->pack = std::make_shared<OseaPack>(id, "fixture", size);
        cell.osea = std::move(slice);
        catalogue.emplace(cell.id(), cell);
        return cell.id();
    };
    const auto general = add("general", 2, 8'848'664);
    const auto coastal = add("coastal", 3, 50000);
    const auto detail = add("harbor", 5, 50000);
    add("more", 5, 50000);
    add("oversize", 5, 40U << 20);
    require(oseaPreview(catalogue, view, {}) == general, "Cold start missed a small General tile in a shared pack");
    auto oversized = catalogue;
    auto slice = std::make_shared<OseaSlice>(*oversized.at(general).osea);
    oversized.at(general).osea = slice;
    slice->length = 2U << 20;
    require(oseaPreview(oversized, view, {}).empty(), "Oversized tile was requested for a first view");
    slice->length = 700'000;
    slice->pack = std::make_shared<OseaPack>("large", "fixture", 32U << 20);
    require(oseaPreview(oversized, view, {}).empty(), "Unbounded preview transfer");
    const auto predict = [&](int zoom, bool online, unsigned radius) {
        return oseaReadAhead(catalogue, cache, view, radius, {}, {.zoom = zoom}, online).cells;
    };
    require(predict(1, true, 50) == std::vector{detail} && predict(-1, true, 50) == std::vector{coastal},
            "Follow the zoom direction with at most one additional cold pack");
    require(predict(1, false, 50).empty() && predict(0, true, 50).empty() && predict(1, true, 0).empty(),
            "Offline, idle and zero-radius views must not start speculative transfers");

    // Both neighbours are in the same screen ring. The nearer Harbor-only
    // chart is the finest available view and should win the one cold slot.
    catalogue.clear();
    const auto neighbor = [&](std::string id, unsigned band, Bounds box, unsigned mask) {
        const auto key = add(id, band, 50000);
        auto& cell = catalogue.at(key);
        cell.coverage = {box};
        auto slice = std::make_shared<OseaSlice>(*cell.osea);
        slice->viewMask = mask;
        slice->display = box;
        cell.osea = std::move(slice);
        return key;
    };
    const auto near = neighbor("b5_2500000_500000000", 5, {.25, 50., .5, 50.25}, osea::detailViews);
    neighbor("b5_2500000_502500000", 5, {.25, 50.25, .5, 50.5}, osea::detailViews);
    const ChartViewport close{{0., 50.01, .24, 50.23}, 6, std::pair{.12, 50.12}};
    const auto next = oseaReadAhead(catalogue, cache, close, 50, {}, {.east = 1}, true);
    require(next.cells == std::vector{near} && next.downloadPack == catalogue.at(near).archiveId() &&
            catalogue.at(near).compilationScale == 22000, "Read-ahead skipped the nearest Harbor-only pack");

    ChartActivation activation;
    ChartViewSelection request;
    request.visible = {detail};
    request.preview = general;
    activation.setDesired(desiredCharts(1, view, request));
    Chart coarse, fine;
    coarse.inventoryId = general;
    fine.inventoryId = detail;
    activation.addResident(coarse);
    activation.update();
    require(activation.plan().charts == std::vector<ActiveChart>{{&coarse, ChartRole::fallback}} &&
            activation.plan().pending == std::vector{detail}, "An overview cannot complete the detailed view");
    activation.markFailed(detail, 1);
    activation.update();
    require(!activation.plan().complete() && activation.plan().missing == std::vector{detail} &&
            activation.plan().charts == std::vector<ActiveChart>{{&coarse, ChartRole::fallback}},
            "Losing the last detail transfer must retain the available preview");
    activation.setDesired(desiredCharts(2, view, request));
    activation.markResourceLimited(detail, 2);
    activation.update();
    require(activation.plan().settled() && !activation.plan().complete() &&
            activation.plan().resourceLimited == std::vector{detail} &&
            activation.plan().charts == std::vector<ActiveChart>{{&coarse, ChartRole::fallback}},
            "A memory-limited detail request must keep the preview without duplicating it");
    activation.addResident(fine);
    activation.update();
    require(activation.plan().complete() && activation.plan().charts.size() == 1 &&
            activation.plan().charts.front().chart == &fine, "The preview must retire when detail is ready");
}

// Bands are published where they add detail. Zooming in over other water must
// keep the broader chart and its depth contours instead of an empty screen.
void broaderCharts(const fs::path& cache, const ProviderCell& cell) {
    ProviderCatalogue catalogue;
    const auto add = [&](unsigned band, double west, double south) {
        auto next = cell;
        const auto step = osea::bands[band - 1].step;
        next.usage = band;
        next.compilationScale = osea::bands[band - 1].scale;
        next.cell = "b" + std::to_string(band) + "_" + std::to_string(std::lround(west * 1e7)) + "_" +
            std::to_string(std::lround(south * 1e7));
        next.coverage = {{west, south, west + step, south + step}};
        auto slice = std::make_shared<OseaSlice>(*cell.osea);
        slice->display = next.coverage.front();
        next.osea = std::move(slice);
        const auto id = next.id();
        catalogue.emplace(id, std::move(next));
        return id;
    };
    const auto overview = add(1, -15, 45), general = add(2, -5, 45), coastal = add(3, -5, 45);
    const auto approach = add(4, -4, 45.5);
    const auto datelineEast = add(2, -180, 45), datelineWest = add(1, 165, 45);
    ProviderViewportIndex index;
    const auto snapshot = std::make_shared<const ProviderCatalogue>(catalogue);
    const auto visible = [&](ChartViewport viewport) {
        std::vector<ChartInventoryCell> cells, indexed;
        appendViewportCells(cells, catalogue, cache, viewport);
        index.append(indexed, snapshot, cache, viewport);
        require(std::ranges::equal(cells, indexed, {}, &ChartInventoryCell::id, &ChartInventoryCell::id),
                "Indexed viewport offered different broader charts");
        return chartCellsForViewportAndNearby(viewport, cells, cache, false, false, false, {}, 0).visible;
    };
    using Ids = std::vector<std::string>;
    require(visible({{-4.6, 45.1, -4.2, 45.4}, 3}) == Ids{coastal}, "A broader chart loaded beneath a complete one");
    require(visible({{-4.6, 45.1, -3.2, 45.4}, 3}) == Ids{general, coastal}, "Coastal gap lost the General chart");
    require(visible({{-4.1, 45.55, -3.9, 45.65}, 4}) == Ids{coastal, approach}, "Approach gap lost the Coastal chart");
    require(visible({{-4.6, 45.1, -4.5, 45.2}, 6}) == Ids{coastal}, "Harbor zoom lost the Coastal chart");
    require(visible({{-3.2, 48, -3.1, 48.1}, 6}) == Ids{general}, "Harbor zoom lost the General chart");
    require(visible({{-9.2, 48, -9.1, 48.1}, 5}) == Ids{overview}, "Harbor zoom lost the Overview chart");
    require(visible({{179.5, 48, -179.5, 48.5}, 4}) == Ids{datelineWest, datelineEast},
            "Broader charts were not found on both sides of the antimeridian");
    // The chart piano lists every scale at the center exactly once.
    ChartViewport piano{{-4.6, 45.1, -4.2, 45.4}, 2, std::pair{-4.4, 45.2}};
    piano.quilt = std::make_shared<const ChartQuilt>();
    std::vector<ChartInventoryCell> cells;
    appendViewportCells(cells, catalogue, cache, piano);
    const auto stack = chartCellsForViewportAndNearby(piano, cells, cache, false, false, false, {}, 0).stack;
    require(cells.size() == 3 && stack.size() == 3 && std::ranges::count(cells, true, &ChartInventoryCell::pianoOnly) == 1,
            "The chart piano repeated or lost a scale");
}

void selection(const fs::path& cache, const ProviderCell& cell) {
    const ChartViewport viewport{{-.08, 50.1, -.02, 50.2}, 6};
    ProviderCatalogue catalogue{{cell.id(), cell}};
    std::vector<ChartInventoryCell> inventory;
    ChartProviderSelection providers;
    providers.set(ChartProvider::openseamap, false);
    appendViewportCells(inventory, catalogue, cache, viewport, providers);
    require(inventory.empty(), "A hidden community provider still contributed cross-tile symbols");
    appendViewportCells(inventory, catalogue, cache, viewport);
    require(inventory.size() == 1 && inventory.front().symbolReachOnly, "Missing cross-tile light reach");
    auto west = cell.inventoryCell(cache);
    west.cell = "b5_-2500000_500000000";
    west.coverage = {{-.25, 50, 0, 50.25}};
    inventory.push_back(west);
    auto visible = [&] {
        return chartCellsForViewportAndNearby(viewport, inventory, cache, false, false, false, {}, 200);
    };
    const auto both = visible();
    require(both.visible.size() == 2 && both.nearby.empty(), "Light reach displaced the underlying tile");
    auto official = west;
    official.provider = ChartProvider::elwis;
    official.cell = "TEST";
    official.usageBand = 6;
    inventory.push_back(official);
    const auto covered = visible();
    require(covered.visible == std::vector{official.id()} && covered.nearby.empty(),
            "Community data displaced official coverage or triggered extra downloads");
    // Leave both providers in the cached catalogue and change only the filter.
    // Coverage selection must see the newly exposed community tile and light.
    ProviderCell inland;
    inland.cell = official.cell;
    inland.provider = official.provider;
    inland.coverage = official.coverage;
    inland.usage = official.usageBand;
    inland.packageId = "TEST";
    catalogue.emplace(inland.id(), inland);
    ProviderViewportIndex index;
    auto shared = cell;
    shared.cell = "b4_0_500000000";
    shared.usage = 4;
    auto slice = std::make_shared<OseaSlice>(*cell.osea);
    slice->viewMask = osea::detailViews;
    shared.osea = std::move(slice);
    auto mixed = catalogue;
    mixed.emplace(shared.id(), shared);
    auto snapshot = std::make_shared<const ProviderCatalogue>(std::move(mixed));
    const auto compare = [&](unsigned band, ChartProviderSelection filter) {
        std::vector<ChartInventoryCell> indexed, direct;
        index.append(indexed, snapshot, cache, {viewport.area, band}, filter);
        appendViewportCells(direct, *snapshot, cache, {viewport.area, band}, filter);
        require(indexed.size() == direct.size(), "Indexed viewport omitted or duplicated a chart");
        for (std::size_t i = 0; i < direct.size(); ++i) {
            require(indexed[i].id() == direct[i].id() && indexed[i].symbolReachOnly == direct[i].symbolReachOnly,
                    "Indexed selection changed chart order or light reach");
        }
    };
    for (unsigned band = 1; band <= 6; ++band) compare(band, {});
    compare(6, providers);
    snapshot = std::make_shared<const ProviderCatalogue>(catalogue);
    compare(6, {});
    providers.set(ChartProvider::openseamap, true);
    providers.set(ChartProvider::elwis, false);
    compare(6, providers);
    inventory = {west};
    appendViewportCells(inventory, catalogue, cache, viewport, providers);
    require(visible().visible == both.visible, "Hidden ELWIS coverage prevented OSEA gap filling");
    inventory.clear();
    catalogue.erase(inland.id());
    appendViewportCells(inventory, catalogue, cache, {viewport.area, 2});
    require(inventory.empty(), "World view requested detailed community tiles");
}

void run(const fs::path& cache, const fs::path& portrayal) {
    constexpr std::size_t mib = 1024 * 1024;
    static_assert(oseaContourLabelScale(70) == 0 && oseaContourLabelScale(500) == 22000 &&
                  oseaContourLabelScale(2000) == 90000 && oseaContourLabelScale(20000) == 700000);
    static_assert(oseaContextBand(5) == 3 && oseaContextBand(4) == 3 &&
                  oseaContextBand(3) == 2 && !oseaContextBand(2));
    static_assert(oseaContourScale(.2) == 500 && oseaContourScale(5.) == 2500 && oseaContourScale(250.) == 65000);
    require(oseaTileEdge(8.,55.034) && oseaTileEdge(7.98,55.25) && !oseaTileEdge(7.98,55.034),
            "Contour filtering must preserve shared tile endpoints");
    const auto amsterdam = oseaDecoderReservation(4 * mib + 6 * 40738982);
    require(amsterdam == 128 * mib && oseaDecoderReservation(512 * mib) == amsterdam,
            "Dense OSEA preparation should reserve one streaming workspace");
    require(oseaDecoderReservation(12 * mib) == 12 * mib, "Small OSEA charts were charged a full frame");
    {
        ResourceManager memory({.cpuBytes = 256 * mib, .temporaryBytes = 144 * mib});
        const auto budget = memory.snapshot().budget.temporaryBytes;
        require(amsterdam > ResourceSnapshot::optionalCapacity(budget) &&
                !memory.tryReserve(ResourceKind::preparation, amsterdam, Priority::nearbyChart),
                "Read-ahead should retain the pack and leave room for visible charts");
        auto adjacent = memory.tryReserve(ResourceKind::preparation, 80 * mib, Priority::visibleChart);
        require(adjacent && !memory.tryReserve(ResourceKind::preparation, amsterdam, Priority::firstVisibleChart),
                "Dense Amsterdam decoders cannot run simultaneously in 144 MiB");
        adjacent->shrink(8 * mib);
        require(memory.tryReserve(ResourceKind::preparation, amsterdam, Priority::firstVisibleChart).has_value(),
                "The center must fit while a neighbour indexes its completed spool");
    }
    const auto data = tile();
    const auto pack = data;
    const auto name = digest(pack) + ".pack";
    const auto path = cache / name;
    const auto index = providerCataloguePath(cache, ChartProvider::openseamap);
    fs::create_directories(index.parent_path());
    require(index.filename() == "europe-catalog-v7.json.zst", "Regional catalog needs its own refresh state");
    const auto output = cache / "b5_0_500000000.osea";
    {
        std::ofstream(output, std::ios::binary) << tile("東京湾・横浜港");
        const auto records = spoolOseaDataset(output, cache, {});
        bool named = false;
        records.replay([&](const ChartFeature& row) {
            if (row.type != "LateralBuoy") return;
            const auto* label = featureAttribute(row.attributes, "featureName.name");
            named = label && chart1_label_codes(attributeText(*label)) == U"東京湾・横浜港";
        });
        require(named, "Lost Japanese seamark lettering between OSEA decoding and chart portrayal");
    }
    {
        std::ofstream(output, std::ios::binary) << tile("B42", osea::detailViews, true);
        int collections = 0;
        readOseaRecords(output, [&](const ChartFeature& row) {
            if (row.type != "LandArea" && row.type != "Coastline" && row.type != "UnsurveyedArea") return;
            OGRGeometry* raw{};
            require(OGRGeometryFactory::createFromWkb(row.geometry.data(), nullptr, &raw, row.geometry.size(),
                    wkbVariantIso) == OGRERR_NONE, "Cannot read multi-island WKB");
            std::unique_ptr<OGRGeometry> shape(raw);
            if (row.type == "UnsurveyedArea") {
                require(shape->toPolygon()->getNumInteriorRings() == 2, "Lost island holes");
            } else {
                require(shape->getGeometryType() == wkbGeometryCollection &&
                        shape->toGeometryCollection()->getNumGeometries() == 2 &&
                        row.bounds && row.bounds->minX == .05 && row.bounds->maxX == .2,
                        "Lost a shell, real edge or multipart bounds");
                ++collections;
            }
            std::vector<std::uint8_t> bytes(shape->WkbSize());
            require(shape->exportToWkb(wkbNDR, bytes.data(), wkbVariantIso) == OGRERR_NONE && bytes == row.geometry,
                    "Direct path encoding differs from GDAL ISO WKB");
        }, {});
        require(collections == 2, "Missing multi-island land or coastline");
        // Keep the second island and its real southern shore, discard the
        // first, and retain the water shell even though all its corners are
        // outside the page. The two ends of the clipped line are outside too.
        unsigned land = 0, water = 0, edges = 0;
        readOseaRecords(output, [&](const ChartFeature& row) {
            if (row.type == "DataCoverage") return;
            require(row.bounds.has_value(), "Missing clipped component bounds");
            if (row.type == "Coastline") {
                ++edges;
                require(row.bounds->minX == .16 && row.bounds->maxX == .19 &&
                        row.bounds->minY == 50.05 && row.bounds->maxY == 50.05,
                        "Lost a crossing shoreline or added a page edge");
            } else if (row.type == "LandArea") {
                ++land;
                require(row.bounds->minY == 50.05 && row.bounds->maxY == 50.08, "Lost the second island");
            } else if (row.type == "UnsurveyedArea") {
                ++water;
                require(row.bounds->minY == 50.04 && row.bounds->maxY == 50.05, "Lost the second water hole");
            } else throw std::runtime_error("Unexpected feature in shoreline preview");
        }, {}, OseaWindow{{.16, 50.04, .19, 50.08}, 8000});
        require(land == 1 && water == 1 && edges == 1, "Partial island preview is incomplete");
        fs::remove(output);
    }
    auto obsolete = data;
    obsolete[4] = 6;
    auto damaged = data;
    damaged[data.size() - 40] ^= 1; // A checksum covers every frame.
    for (auto& invalid : {obsolete, damaged}) {
        std::ofstream(output, std::ios::binary) << invalid;
        rejects([&] { readOseaRecords(output, [](const auto&) {}, {}); });
        fs::remove(output);
    }
    const std::string base = "https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/";
    const auto packUrl = base + "tiles-europe-v7-n45-e0/" + name;
    const Json asset = {{"bytes", pack.size()}, {"sha256", digest(pack)},
                        {"url", packUrl}, {"band", 4}};
    const Json entry = {{"id", "b4_0_500000000.osea"}, {"pack", name}, {"offset", 0},
                        {"features", {0, 6}}, {"length", data.size()}, {"sha256", digest(data)}, {"bounds", {0, 50, .25, 50.25}},
                        {"display", {-.1, 50, .25, 50.25}}};
    const auto releases = [&](const std::string& market) {
        return Json{{"charts", base + "tiles-" + market + "-v7-"}, {"catalog", base + "tiles-" + market + "-catalog-v7/"}};
    };
    Json catalog = {{"format", 7}, {"schema", 7}, {"coveragePolicy", 3}, {"bands", osea::bandTable()},
                    {"releases", releases("europe")},
                    {"assets", {{name, asset}}}, {"tiles", Json::array({entry})}};
    std::ofstream(index) << catalog;
    std::ofstream(path, std::ios::binary) << pack;
    {
        const auto regional = cache / "regions";
        const auto au = oseaCataloguePath(regional, OseaRegion::australia);
        const auto jp = oseaCataloguePath(regional, OseaRegion::japan);
        fs::create_directories(au.parent_path());
        auto sample = catalog;
        sample["tiles"][0]["id"] = "b4_1510000000_-340000000.osea";
        sample["tiles"][0]["display"] = {151, -34, 151.25, -33.75};
        sample["releases"] = releases("australia");
        sample["assets"][name]["url"] = base + "tiles-australia-v7-s45-e150/" + name;
        {
            auto bounded = sample;
            const std::string id = "ga-perth-2026";
            bounded["hydrography"][id] = {{"dataset",id},{"datum","MSL"},{"kind","modeled"},
                {"units","m"},{"navigationSuitable",false},{"processingSha256",digest("fixture")},
                {"rasterSha256","a4e448f5305a770fb5cddf2538810f85ad7e80f9a5a1a3698d1e4887c4bed79f"},
                {"sha256","a8d2b62d9d530042c00d7520e09e57defe6109d00300fa34cf6dbcc40843aeb9"}};
            auto& ref = bounded["tiles"][0]["depth"];
            ref = {{"bytes",4u << 20},{"sha256",digest("depth")},{"source",id},{"datum","MSL"}};
            std::ofstream(au) << bounded;
            require(readOseaCatalogue(au, {}).size() == 2, "Valid modeled depth limit rejected");
            for (const auto& [key, value] : {std::pair{"dataset", "another"}, {"datum", "LAT"}, {"units", "ft"}}) {
                auto wrong = bounded;
                wrong["hydrography"][id][key] = value;
                std::ofstream(au) << wrong;
                rejects([&] { readOseaCatalogue(au, {}); });
            }
            auto unknown = bounded;
            unknown.erase("hydrography");
            std::ofstream(au) << unknown;
            rejects([&] { readOseaCatalogue(au, {}); });
            ref["bytes"] = (4u << 20) + 1;
            std::ofstream(au) << bounded;
            rejects([&] { readOseaCatalogue(au, {}); });
        }
        {
            // The published survey headers have no field for their own ID.
            auto surveyed = sample;
            const std::string id = "PANGAEA.972152";
            surveyed["hydrography"][id] = {{"datum","MSL"},{"kind","interpolated"},{"units","m"}};
            surveyed["tiles"][0]["depth"] = {{"bytes",64},{"sha256",digest("depth")},{"source",id},{"datum","MSL"}};
            std::ofstream(au) << surveyed;
            const auto cells = readOseaCatalogue(au, {});
            require(cells.size() == 2 && cells[0].osea->depthSource == id, "Survey header without an ID rejected");
        }
        {
            // A datum can be a sentence. The reference must repeat it exactly.
            auto imas = sample;
            const std::string id = "au-imas-sydney-shallow",
                datum = "IMAS native composite vertical reference (unspecified)";
            imas["hydrography"][id] = {{"dataset",id},{"datum",datum},{"kind","modeled"},
                {"units","m"},{"navigationSuitable",false},{"processingSha256",digest("fixture")},
                {"sha256","bcfcfbe57c80fb18e6ff190097050d158cabd031d4434f04156cd31147d33a13"}};
            auto& ref = imas["tiles"][0]["depth"];
            ref = {{"bytes",4u << 20},{"sha256",digest("depth")},{"source",id},{"datum",datum}};
            std::ofstream(au) << imas;
            require(readOseaCatalogue(au, {}).size() == 2, "A long datum was rejected");
            ref["datum"] = datum + " ";
            std::ofstream(au) << imas;
            rejects([&] { readOseaCatalogue(au, {}); });
        }
        {
            PackScope viewer(std::make_shared<pack_roots_detail::Registry>());
            const auto root = regional / "packs/osea-australia-east/edition-5";
            const auto published = oseaCataloguePath(root, OseaRegion::australia);
            fs::create_directories(published.parent_path());
            std::ofstream(published) << sample;
            currentPacks()->roots.push_back(root);
            auto cached = sample;
            cached["tiles"][0]["id"] = "b4_1512500000_-340000000.osea";
            cached["tiles"][0]["display"] = {151.25, -34, 151.5, -33.75};
            std::ofstream(au) << cached;
            const auto read = [&] { return openOseaRegion(OseaRegion::australia, regional, {}, true, {}, nullptr); };
            require(read()->size() == 4, "Partial catalogue hid packed Sydney cells");
            std::ofstream(au) << "truncated catalogue";
            require(read()->contains("openseamap:b5_1510000000_-340000000"), "Damaged cache hid Sydney pack");
        }
        std::ofstream(au) << sample;
        std::ofstream(jp) << sample;
        rejects([&] { (void)openOseaRegion(OseaRegion::japan, regional, {}, true, {}, nullptr); });
        sample["tiles"][0]["id"] = "b4_1397500000_355000000.osea";
        sample["tiles"][0]["display"] = {139.75, 35.5, 140, 35.75};
        sample["releases"] = releases("japan");
        sample["assets"][name]["url"] = base + "tiles-japan-v7-n30-e135/" + name;
        std::ofstream(jp) << sample;
        const auto merged = openProviderCatalogue(ChartProvider::openseamap, regional, {}, true, {});
        require(merged->size() == 4 && merged->contains("openseamap:b5_1510000000_-340000000") &&
                merged->contains("openseamap:b4_1397500000_355000000"), "Missing independent Pacific charts");
        const auto downloads = openProviderDownloadCatalogue(ChartProvider::openseamap, regional, {}, true, {});
        require(downloads->size() == merged->size(), "Missing Pacific background downloads");
        const std::array enabled{ChartProvider::openseamap};
        for (const auto& [id, tile] : *merged) {
            if (tile.usage != 5) continue;
            const auto& box = tile.coverage.front();
            const ChartViewport nearby{{box.west - .12, box.south + .1, box.west - .09, box.south + .12}, 6};
            require(!chartProvidersForView(enabled, nearby).empty(), "Pacific viewport skipped discovery");
            const auto ahead = oseaReadAhead(*downloads, regional, nearby, 50, {}, {.east = 1}, true);
            require(ahead.downloadPack == tile.archiveId() && ahead.cells.size() == 1 && ahead.cells.front() == id,
                    "Missing Pacific predictive download");
            const auto saved = providerPackagePath(regional, tile);
            fs::create_directories(saved.parent_path());
            fs::copy_file(path, saved);
            const auto warm = oseaReadAhead(*merged, regional, nearby, 50, {});
            require(warm.downloadPack.empty() && warm.cells == ahead.cells, "Missing Pacific cached preparation");
            fs::remove(saved);
        }
        require(openOseaRegion(OseaRegion::europe, regional, {}, true, {}, nullptr)->empty() &&
                openOseaRegion(OseaRegion::japan, regional, {}, true, {}, nullptr)->size() == 2,
                "Bulk selection must stay in the requested region");
        std::ofstream(au) << "invalid";
        const auto retained = openOseaRegions(regional, {}, true, {}, nullptr, merged.get());
        require(retained->size() == 4 && retained->contains("openseamap:b5_1510000000_-340000000"),
                "Failed Australian refresh discarded previous rows");
        fs::remove(au);
        const auto missing = openOseaRegions(regional, {}, true, {}, nullptr, merged.get());
        require(missing->size() == 4 && missing->contains("openseamap:b5_1510000000_-340000000") &&
                missing->contains("openseamap:b4_1397500000_355000000"),
                "Missing offline catalogue discarded Australian or Japanese rows");
        require(openOseaRegions(regional, {}, true, {}, nullptr)->size() == 2,
                "An offline startup without a snapshot should only see Japan");
        ChartSources radius;
        radius.cacheDirectory = regional;
        radius.providers = {ChartProvider::openseamap};
        radius.enableNoaa = false;
        radius.offline = true;
        rejects([&] {
            downloadChartsForRadius(radius, {2.35, 48.85}, {2.3, 48.8, 2.4, 48.9}, 2, {}, {});
        });
    }
    const auto cells = readOseaCatalogue(index, {});
    require(cells.size() == 2 && cells.back().id() == "openseamap:b5_0_500000000", "Tile identity lost");
    const auto& cell = cells.back();
    require(supportedPackMesh("enc-pages-18") && !supportedPackMesh("enc-pages-17") &&
            supportedPackMeshOrder("18-0f") && !supportedPackMeshOrder("17-0f") && !supportedPackMeshOrder("180-0f"),
            "Installed packs must contain current meshes");
    require(preparedMeshDirectory == "p" && preparedMeshOrder("enc-pages-15", 0xfedcba9876543210ULL) ==
            "15-fedcba9876543210", "Expected a compact mesh directory with the complete record order");
    {
        HttpFetchResult response;
        response.status = 206;
        response.bytes = 10;
        response.contentRange = "bytes 10-19/25";
        require(validOseaRange(response, 10, 20, 25), "Rejected exact range");
        require(!validOseaRange(response, 10, 20, 26), "Accepted incorrect pack size");
        response.contentLength = 9;
        require(!validOseaRange(response, 10, 20, 25), "Accepted short response");
        response.contentLength = 10;
        for (auto status : {200, 416}) {
            response.status = status;
            require(!validOseaRange(response, 10, 20, 25), "Accepted refused range");
        }
        // Exercise the complete transfer policy without relying on a live CDN.
        const auto target = cache / "bounded.pack";
        const auto temp = cache / "bounded.incoming";
        const auto full = data + data + data + data;
        auto slice = std::make_shared<OseaSlice>(*cell.osea);
        slice->pack = std::make_shared<OseaPack>(OseaPack{digest(full), packUrl, full.size()});
        slice->offset = static_cast<std::uint32_t>(data.size());
        auto first = cell, second = cell;
        first.osea = slice;
        auto adjacent = std::make_shared<OseaSlice>(*slice);
        adjacent->offset += slice->length;
        second.osea = adjacent;
        int requests = 0;
        auto attempt = [&](int status, bool corrupt = false) {
            return fetchOseaRange(target, temp, first, {&second, &first}, {},
                [&](const std::string& url, const fs::path& file, std::uint64_t limit,
                    std::stop_token, const HttpFetchOptions& opts, HttpFetchResult& reply) {
                    const auto range = std::to_string(data.size()) + "-" + std::to_string(data.size()*3-1);
                    require(url == packUrl && limit == full.size() && opts.range == range && opts.identityEncoding,
                            "Incorrect coalesced request");
                    if (++requests == 1) throw RetryableDownloadError("interrupted");
                    reply.status = status;
                    if (status == 416) throw std::runtime_error("range refused");
                    auto body = status == 206 ? data+data : full;
                    if (corrupt) body.back() ^= 1;
                    reply.bytes = body.size();
                    reply.contentRange = "bytes " + range + "/" + std::to_string(limit);
                    std::ofstream(file, std::ios::binary) << body;
                });
        };
        rejects([&] { attempt(206, true); });
        require(requests == 2 && !cachedOseaSlice(target, first, {}), "Published part of a corrupt group");
        require(!attempt(416), "Failed to select whole-pack fallback");
        require(attempt(206) && cachedOseaSlice(target, first, {}) && cachedOseaSlice(target, second, {}) &&
                !fs::exists(target), "Lost a coalesced slice");
        fs::remove(target.string() + ".ranges");
        rejects([&] { attempt(200, true); });
        require(!fs::exists(target), "Unverified whole response became visible");
        require(attempt(200) && fs::is_regular_file(target), "Ignored range did not yield a reusable pack");
        validateOseaPack(target, first, {});
        auto partial = cache / "partial.pack";
        std::ofstream(partial.string()+".ranges", std::ios::binary) << data;
        require(cachedOseaSlice(partial, cell, {}) && cachedOseaSlice(partial, cells.front(), {}),
                "Shared range not reusable");
        extractOseaTile(partial, cell, output, {});
        fs::remove(output);
        fs::resize_file(partial.string()+".ranges", data.size()-1);
        require(!cachedOseaSlice(partial, cell, {}), "Truncated range accepted");
        rejects([&]{ extractOseaTile(partial, cell, output, {}); });
        fs::remove(output);
    }
    {
        namespace h = osea::hydro;
        h::Block b;
        b.source = {{"source","test"},{"survey","unknown"},{"datum","LAT"},{"quality","unknown"},
                    {"units","m"},{"factor",10},{"kind","charted"},{"restrictions","test only"},
                    {"attributes",{{"QUASOU","(2:1,4)"},{"TECSOU","7"},{"STATUS","1"}}}};
        b.points = {{100000,500100000,41},{150000,500120000,-3}};
        b.shapes = {{{{"layer","DEPARE"},{"DRVAL1","0"},{"DRVAL2","5"}},
                     {{{0,500000000},{200000,500000000},{200000,500200000},{0,500000000}}},true}};
        b.shapes.push_back({{{"layer","DEPCNT"},{"VALDCO","44"},{"SCAMIN","65000"}},{{{0,500000000},{10000,500010000}},{{15000,500015000},{20000,500020000}}},false});
        auto block = h::encode(b);
        h::Bytes payload;
        h::varint(payload,block.size());
        payload.insert(payload.end(),block.begin(),block.end());
        const std::string raw(payload.begin(),payload.end());
        {
            auto companion = output;
            companion.replace_extension(".oh7");
            require(oseaPreparationReservation(output, mib, {}) == mib, "Geography-only budget changed");
            std::ofstream(companion, std::ios::binary) << raw << raw;
            const auto expected = hydroFrameBudget(block.size(), ZSTD_getFrameContentSize(block.data(), block.size()));
            require(expected > mib && oseaPreparationReservation(output, mib, {}) == expected &&
                    oseaSliceReservation(1, 2 * raw.size()) >= expected, "Incorrect streaming depth reservation");
            fs::resize_file(companion, 2 * raw.size() - 1);
            rejects([&] { oseaPreparationReservation(output, mib, {}); });
            fs::remove(companion);
        }
        auto sample = catalog;
        sample["tiles"][0]["depth"] = {{"bytes",raw.size()},{"sha256",digest(raw)},{"source","PANGAEA.972152"},{"datum","LAT"}};
        std::ofstream(index) << sample;
        rejects([&]{readOseaCatalogue(index,{});});
        // Private surveys have no header, only a local catalogue can use them.
        sample["localEvaluation"] = true;
        auto& layer = sample["tiles"][0]["depth"];
        layer["source"]="PANGAEA.898407";
        layer["datum"]="Normal Null, EGG97, geoid separation 40.17 m";
        std::ofstream(index) << sample;
        const auto sylt = readOseaCatalogue(index,{});
#ifdef OSEA_GERMAN_SOUNDINGS
        require(!sylt.back().osea->depthPath.empty(),"Enabled German sounding source lost");
        fs::create_directories(sylt.back().osea->depthPath.parent_path());
        std::ofstream(sylt.back().osea->depthPath, std::ios::binary) << raw;
        require(sylt.back().version().starts_with("points-"),"Cached point survey lost its exclusion marker");
        fs::remove(sylt.back().osea->depthPath);
#else
        require(sylt.back().osea->depthPath.empty() && sylt.back().osea->depthSha256.empty(),
                "Disabled German sounding source still requested");
#endif
        layer["source"]="PANGAEA.972152";
        layer["datum"]="MSL";
        std::ofstream(index) << sample;
        require(!readOseaCatalogue(index,{}).back().osea->depthPath.empty(),"German contour source lost");
        layer["source"]="PANGAEA.972153";
        std::ofstream(index) << sample;
        require(!readOseaCatalogue(index,{}).back().osea->depthPath.empty(),"Sylt contours disabled by point option");
        layer["source"]="RWS";
        layer["datum"]="LAT";
        std::ofstream(index) << sample;
        auto views = readOseaCatalogue(index,{});
        require(views.back().osea->depthSha256 == digest(raw), "Lost depth reference");
        {
            ChartSources radius;
            radius.cacheDirectory = cache / "depth-radius";
            radius.providers = {ChartProvider::openseamap};
            radius.enableNoaa = false;
            radius.offline = true;
            const auto saved = providerPackagePath(radius.cacheDirectory, views.back());
            fs::create_directories(saved.parent_path());
            fs::copy_file(path, saved);
            const auto local = providerCataloguePath(radius.cacheDirectory, ChartProvider::openseamap);
            std::ofstream(local) << sample;
            auto rows = std::make_shared<ProviderCatalogue>();
            for (const auto& view : readOseaCatalogue(local, {})) rows->emplace(view.id(), view);
            radius.providerCatalogue = rows;
            const auto companion = saved.parent_path() / (digest(raw) + ".depth.pack");
            const auto checkRadius = [&] {
                downloadChartsForRadius(radius, {0.1, 50.1}, {0.05, 50.05, 0.15, 50.15}, 2, {}, {});
            };
            rejects(checkRadius);
            std::ofstream(companion, std::ios::binary) << std::string(raw.size(), 'x');
            rejects(checkRadius);
            std::ofstream(companion, std::ios::binary) << raw;
            checkRadius();
            fs::remove(companion);
            downloadChartsForRadius(radius, {2.35, 48.85}, {2.3, 48.8, 2.4, 48.9}, 2, {}, {});
        }
        auto depth = path.parent_path() / (digest(raw)+".depth.pack");
        std::ofstream(depth, std::ios::binary) << raw;
        {
            auto layered = views.back();
            auto slice = std::make_shared<OseaSlice>(*layered.osea);
            slice->depthPath = depth;
            layered.osea = slice;
            const auto hash = digest(digest(data) + digest(raw));
            require(layered.version() == "hydro-" + hash, "Depth fingerprint changed");
            require(oseaContextFromVersion(layered.version()).empty(), "Native depth inherited context");
            slice->depthTile = "b3_0_500000000.osea";
            const auto saved = layered.version();
            slice->depthTile.clear();
            require(oseaContextFromVersion(saved) == "b3_0_500000000.osea", "Lost offline model context");
            rejects([&]{ oseaContextFromVersion(layered.version() + "@invalid"); });
            // Interleave a cache commit between extraction and publication,
            // then evict the cached depth while its staged copy is still in use.
            fs::remove(depth);
            require(layered.version() == digest(data) && layered.completeVersion() == "hydro-" + hash,
                    "A missing depth file changed the version of a complete chart");
            const auto plain = extractOseaTile(path, layered, output, {});
            std::ofstream(depth, std::ios::binary) << raw;
            require(plain.version() == digest(data) && layered.version() == "hydro-" + hash,
                    "Late depth download relabeled a geography-only generation");
            const auto supplemented = extractOseaTile(path, layered, output, {});
            fs::remove(depth);
            require(supplemented.version() == "hydro-" + hash && layered.version() == digest(data),
                    "Cache eviction relabeled an extracted depth generation");
            std::ofstream(depth, std::ios::binary) << raw;
            // This checksummed fixture contains charted observations. A
            // modeled catalog reference must never promote those to soundings.
            slice->depthSource = "ga-perth-2026";
            auto declared = std::make_shared<OseaPack>(*slice->pack);
            declared->hydrography = std::make_shared<const Json>(Json{{"ga-perth-2026", {{"kind", "modeled"}}}});
            const auto original = std::exchange(slice->pack, declared);
            rejects([&]{ cacheOseaDepth(layered, true, {}); });
            rejects([&]{ extractOseaTile(path, layered, output, {}); });
            require(!fs::exists(fs::path(output).replace_extension(".oh7")),
                    "Rejected source left a staged companion");
            slice->pack = original;
            // Attribution validation accounts for the whole pack and the
            // largest decoded frame, and cannot quarantine a valid pack when
            // preparation has temporarily consumed the available memory.
            auto modeled = b;
            modeled.points.clear();
            modeled.source["dataset"] = "ga-perth-2026";
            modeled.source["kind"] = "modeled";
            auto frame = h::encode(modeled);
            h::Bytes modeledPayload;
            h::varint(modeledPayload, frame.size());
            modeledPayload.insert(modeledPayload.end(), frame.begin(), frame.end());
            const std::string modeledRaw(modeledPayload.begin(), modeledPayload.end());
            auto modeledSlice = std::make_shared<OseaSlice>(*slice);
            auto modeledPack = std::make_shared<OseaPack>(*slice->pack);
            modeledPack->hydrography = std::make_shared<const Json>(Json{{"ga-perth-2026", modeled.source}});
            modeledSlice->pack = modeledPack;
            modeledSlice->depthPath = path.parent_path() / (digest(modeledRaw) + ".depth.pack");
            modeledSlice->depthBytes = modeledRaw.size();
            modeledSlice->depthSha256 = digest(modeledRaw);
            modeledSlice->localEvaluation = false;
            auto modeledCell = layered;
            modeledCell.osea = modeledSlice;
            const fs::path incoming = modeledSlice->depthPath.string() + ".incoming";
            std::ofstream(incoming, std::ios::binary) << modeledRaw;
            const auto required = modeledRaw.size() + hydroFrameBudget(frame.size(),
                ZSTD_getFrameContentSize(frame.data(), frame.size()));
            ResourceManager resources({.cpuBytes = 64*mib, .temporaryBytes = 16*mib});
            {
                auto busy = resources.tryReserve(ResourceKind::preparation, 13*mib);
                require(bool(busy), "Could not simulate concurrent preparation");
                bool denied = false;
                try { cacheOseaDepth(modeledCell, false, {}, &resources); }
                catch (const ResourcePressure&) { denied = true; }
                require(denied && fs::is_regular_file(incoming) && !fs::exists(modeledSlice->depthPath),
                        "Decoder contention discarded or published a completed transfer");
            }
            cacheOseaDepth(modeledCell, false, {}, &resources);
            require(!fs::exists(incoming) && fs::is_regular_file(modeledSlice->depthPath),
                    "Retry did not validate and install the completed transfer");
            {
                auto busy = resources.tryReserve(ResourceKind::preparation, 13*mib);
                require(bool(busy), "Could not simulate concurrent preparation");
                const auto geography = extractOseaTile(path, modeledCell, output, {}, &resources);
                require(geography.version() == digest(data) &&
                        !fs::exists(fs::path(output).replace_extension(".oh7")),
                        "Decoder contention blocked or mislabeled the geographic tile");
                bool denied = false;
                try { cacheOseaDepth(modeledCell, false, {}, &resources); }
                catch (const ResourcePressure&) { denied = true; }
                require(denied && fs::is_regular_file(modeledSlice->depthPath) &&
                        !fs::exists(modeledSlice->depthPath.string() + ".invalid"),
                        "Memory contention quarantined a valid depth pack");
            }
            cacheOseaDepth(modeledCell, false, {}, &resources);
            const auto memory = resources.snapshot();
            const auto kind = static_cast<std::size_t>(ResourceKind::decompression);
            require(memory.peakBytes[kind] >= required && memory.bytes[kind] == 0,
                    "Depth attribution decoder was not admitted or leaked its charge");
            const auto refined = extractOseaTile(path, modeledCell, output, {}, &resources);
            require(refined.version() == modeledCell.version() && refined.version() != digest(data),
                    "Refinement did not recover the cached depth after memory became available");
            fs::remove(modeledSlice->depthPath);
            std::ofstream(incoming, std::ios::binary) << std::string(modeledRaw.size(), 'x');
            rejects([&]{ cacheOseaDepth(modeledCell, false, {}, &resources); });
            require(!fs::exists(incoming) && !fs::exists(modeledSlice->depthPath),
                    "An altered incoming companion survived validation");
            {
                // Published companions share one file. Fetch a single range.
                const std::string lead(100, 'l'), group = lead + modeledRaw + std::string(50, 't');
                const auto file = digest(group) + ".depth";
                auto published = catalog;
                published["hydrography"] = {{"ga-perth-2026", modeled.source}};
                published["assets"][file] = {{"kind", "depth"}, {"square", "n45-e0"},
                                             {"sha256", digest(group)}, {"bytes", group.size()}};
                published["tiles"][0]["depth"] = {{"sha256", digest(modeledRaw)}, {"bytes", modeledRaw.size()},
                    {"sources", {"ga-perth-2026"}}, {"pack", file}, {"offset", lead.size()}};
                std::ofstream(index) << published;
                const auto detail = readOseaCatalogue(index, {}).back();
                const auto& target = detail.osea->depthPath;
                fs::create_directories(target.parent_path());
                const auto fetch = [&](long status, bool corrupt) {
                    cacheOseaDepth(detail, false, {}, nullptr, Priority::nearbyChart,
                        [&](const std::string& url, const fs::path& body, std::uint64_t limit, std::stop_token,
                            const HttpFetchOptions& options, HttpFetchResult& reply) {
                            const auto range = std::to_string(lead.size()) + "-" +
                                std::to_string(lead.size() + modeledRaw.size() - 1);
                            require(url == base + "tiles-europe-v7-n45-e0/" + file && limit == group.size() &&
                                    options.range == range, "Requested the wrong part of a depth file");
                            auto bytes = status == 206 ? modeledRaw : group;
                            if (corrupt) bytes[bytes.size() / 2] ^= 1;
                            reply.status = status;
                            reply.bytes = bytes.size();
                            reply.contentRange = "bytes " + range + "/" + std::to_string(limit);
                            std::ofstream(body, std::ios::binary) << bytes;
                        });
                };
                rejects([&] { fetch(206, true); });
                require(!fs::exists(target) && !fs::exists(target.string() + ".incoming"), "Kept a corrupt depth range");
                rejects([&] {
                    cacheOseaDepth(detail, false, {}, nullptr, Priority::nearbyChart,
                        [](const std::string&, const fs::path& body, std::uint64_t, std::stop_token,
                           const HttpFetchOptions&, HttpFetchResult&) {
                            std::ofstream(body, std::ios::binary) << "partial";
                            throw std::runtime_error("The connection was lost");
                        });
                });
                require(std::ranges::none_of(fs::directory_iterator(target.parent_path()), [&](const auto& entry) {
                    return entry.path().string().starts_with(target.string()) && entry.path().extension() != ".lock";
                }), "Kept a part of an interrupted depth range");
                for (const long status : {206, 200}) {
                    fetch(status, false);
                    std::ifstream stored(target, std::ios::binary);
                    require(std::string(std::istreambuf_iterator<char>(stored), {}) == modeledRaw,
                            "Lost a depth companion inside a shared file");
                    stored.close();
                    fs::remove(target);
                }
                auto outside = published;
                outside["tiles"][0]["depth"]["offset"] = group.size() - modeledRaw.size() + 1;
                std::ofstream(index) << outside;
                rejects([&] { readOseaCatalogue(index, {}); });
                std::ofstream(index) << sample;
            }
            slice->depthSource = "PANGAEA.898407";
            require(layered.version() == "points-" + hash, "Lost historical soundings marker");
            slice->depthSource = "PANGAEA.972152";
            require(layered.version() == "grid-" + hash, "Survey fingerprint changed");
            slice->depthSource = "PANGAEA.972153";
            require(layered.version() == "syltgrid-" + hash, "Sylt fingerprint changed");
        }
        extractOseaTile(path,views.back(),output,{});
        int groups = 0, areas = 0, contours = 0;
        readOseaRecords(output,[&](const ChartFeature& f) {
            if (f.type=="Sounding") {
                ++groups;
                const auto* quality = featureAttribute(f.attributes, "qualityOfVerticalMeasurement");
                const auto* technique = featureAttribute(f.attributes, "techniqueOfVerticalMeasurement");
                const auto* status = featureAttribute(f.attributes, "status");
                require(quality && technique && status &&
                        std::get<std::vector<std::int64_t>>(*quality) == std::vector<std::int64_t>{1,4} &&
                        std::get<std::vector<std::int64_t>>(*technique) == std::vector<std::int64_t>{15} &&
                        std::get<std::vector<std::int64_t>>(*status) == std::vector<std::int64_t>{1},
                        "Lost sounding quality or technique crosswalk");
                require(f.bounds && f.bounds->minX==.01 && f.bounds->maxX==.015,"Lost multipoint extent");
            }
            if (f.type=="DepthContour") {
                ++contours;
                require(f.scaleMinimum==65000,"Charted contour lost its own scale limit");
                require(f.geometry.size()==91 && f.geometry[1]==5,"Disjoint contour paths were connected");
            }
            if (f.type=="DepthArea") {
                ++areas;
                require(featureAttribute(f.attributes,"depthRangeMaximumValue"),"Missing depth interval");
            }
        },{});
        require(groups==1 && areas==1 && contours==1,"Hydrographic layer was not ingested");
        {
            const auto records = spoolOseaDataset(output, cache, {});
            PortrayalSettings settings{};
            for (double threshold : {30.,44.}) {
                settings.safety_contour = threshold;
                require(!native_enc_detail::scanEncRecords(records, EncOrigin{}, settings, {}).second,
                        "An evaluation contour was selected as a safety contour");
            }
        }
        {
            auto modeled = b;
            modeled.source["kind"]="modeled";
            modeled.source["navigationSuitable"]=false;
            modeled.source["dataset"]="fixture";
            modeled.source["edition"]="2026";
            modeled.source["resolutionMetres"]=50;
            modeled.source["processingSha256"]=digest("test");
            auto stage=[&] {
                auto encoded=h::encode(modeled);
                h::Bytes frame;
                h::varint(frame,encoded.size());
                frame.insert(frame.end(),encoded.begin(),encoded.end());
                std::ofstream(fs::path(output).replace_extension(".oh7"),std::ios::binary)
                    .write(reinterpret_cast<const char*>(frame.data()),frame.size());
            };
            stage();
            rejects([&]{ readOseaRecords(output,[](const ChartFeature&){},{}); });
            modeled.points.clear();
            // A contour wholly inside the fixture island must disappear.
            modeled.shapes.push_back({{{"layer","DEPCNT"},{"VALDCO","30"}},
                {{{600000,500600000},{900000,500900000}}},false});
            stage();
            int derived=0;
            auto modelMetadata = readOseaRecords(output,[&](const ChartFeature& f) {
                if (f.sourceType!="osea:DepthContour" && f.sourceType!="osea:DepthArea") return;
                const auto* index = featureAttribute(f.sourceAttributes,"osea:sourceIndex");
                require(std::string_view(f.conversion) == Conversion::modeledDepth &&
                        index && std::get<std::int64_t>(*index) == 0 &&
                        !featureAttribute(f.sourceAttributes,"osea:quality"),"Modeled header was not shared");
                ++derived;
            },{});
            require(featureAttribute(modelMetadata.sourceAttributes,"osea:source[0].edition") &&
                    featureAttribute(modelMetadata.sourceAttributes,"osea:source[0].resolutionMetres") &&
                    featureAttribute(modelMetadata.sourceAttributes,"osea:source[0].dataset"),"Missing modeled provenance");
            require(derived==2,"Missing modeled contours or depth areas");
            require(modelMetadata.depthDatum=="LAT","Lost verified model datum");
            // A Coastal line continues past the detailed chart boundary.
            modeled.shapes.push_back({{{"layer","DEPCNT"},{"VALDCO","50"},{"SCAMIN","700000"}},
                {{{2000000,501200000},{3000000,501200000}}},false});
            stage();
            for (const std::string parent : {"", "b3_12500000_500000000.osea", "b2_0_500000000.osea"})
                rejects([&]{ readOseaRecords(output,[](const ChartFeature&){},{},{},parent); });
            bool clipped = false;
            const auto context = readOseaRecords(output,[&](const ChartFeature& f) {
                if (f.sourceType != "osea:DepthContour") return;
                require(f.bounds && f.bounds->maxX <= .25, "Context leaked beyond the chart");
                if (f.bounds->minX == .2 && f.bounds->maxX == .25) {
                    require(f.scaleMinimum == 700000, "Context lost the broader chart's scale limit");
                    clipped = true;
                }
            },{},{},"b3_0_500000000.osea");
            require(clipped && context.depthDatum == "LAT" &&
                    featureAttribute(context.sourceAttributes,"osea:contextTile"),"Missing clipped context or datum");
            modeled.shapes.pop_back();
            for (const std::string datum : {"Unverified survey reference", "Kartverket native, unverified",
                                            "Local lake reference, unverified", "unknown", "MSL"}) {
                modeled.source["datum"]=datum;
                stage();
                const auto metadata = readOseaRecords(output,[](const ChartFeature&){},{});
                const auto* reference = featureAttribute(metadata.sourceAttributes,"osea:source[0].datum");
                require(reference && std::get<std::string>(*reference)==datum,"Lost source datum provenance");
                require(metadata.depthDatum==(datum=="MSL" ? "MSL" : ""),
                        "Incorrect sounding datum for a modeled source");
            }

            // Direct-file opens bypass Catalog::open. Even a well-formed charted
            // frame following a valid model must not inject coarse soundings.
            const auto coastal = cache / "b3_0_500000000.osea";
            const auto sidecar = fs::path(coastal).replace_extension(".oh7");
            std::ofstream(coastal, std::ios::binary) << tile("B42", osea::bandBit(3));
            fs::copy_file(fs::path(output).replace_extension(".oh7"), sidecar);
            int models = 0, soundings = 0, limited = 0;
            auto inspect = [&](const ChartFeature& f) {
                if (std::string_view(f.conversion) == Conversion::modeledDepth) ++models;
                if (f.type == "DepthContour" && f.scaleMinimum) {
                    // The model must not disappear before the General chart takes over.
                    require(chartBandForViewScale(f.scaleMinimum - 1., 3) == 3 &&
                            chartBandForViewScale(f.scaleMinimum + 1., 3) == 2,
                            "Modeled depths and their chart leave the screen at different scales");
                    ++limited;
                }
                if (f.type == "Sounding") ++soundings;
            };
            readOseaRecords(coastal, inspect, {});
            require(models == 2 && limited == 1, "Standalone coastal model lost");
            std::ofstream(sidecar, std::ios::binary | std::ios::app) << raw;
            rejects([&]{ readOseaRecords(coastal, inspect, {}); });
            require(!soundings, "Standalone coastal survey supplied navigation observations");
            fs::remove(sidecar);
            fs::remove(coastal);
        }
        // Read a previously extracted point-only sidecar even in the OFF build.
        b.shapes.clear();
        b.source["country"]="DE";
        b.source["dataset"]="PANGAEA.898407";
        b.source["datum"]="Normal Null, EGG97, geoid separation 40.17 m";
        b.source["kind"]="measured";
        b.source["survey"]="2016-09-22";
        block = h::encode(b);
        payload.clear();
        h::varint(payload,block.size());
        payload.insert(payload.end(),block.begin(),block.end());
        std::ofstream(fs::path(output).replace_extension(".oh7"),std::ios::binary)
            .write(reinterpret_cast<const char*>(payload.data()),payload.size());
        groups=0;
        const auto survey = readOseaRecords(output,[&](const ChartFeature& f) {
            if (f.type!="Sounding") return;
            ++groups;
            require(featureAttribute(f.sourceAttributes,"osea:dataset") &&
                    featureAttribute(f.sourceAttributes,"osea:survey"),"Missing survey provenance");
        },{});
#ifdef OSEA_GERMAN_SOUNDINGS
        require(groups==1 && survey.depthDatum=="Normal Null, EGG97, geoid separation 40.17 m",
                "Missing opt-in Sylt survey");
#else
        require(!groups && !featureAttribute(survey.sourceAttributes,"osea:depth"),
                "Disabled Sylt sidecar restored cached depths");
#endif
        extractOseaTile(path, cell, output, {});
        require(!fs::exists(fs::path(output).replace_extension(".oh7")), "Stale depth survived geography extraction");
        std::ofstream(depth, std::ios::binary) << std::string(raw.size(), 'x');
        rejects([&]{extractOseaTile(path,views.back(),output,{});});
        require(!fs::exists(fs::path(output).replace_extension(".oh7")), "Corrupt depth staged");
        fs::resize_file(depth,raw.size()-1);
        rejects([&]{extractOseaTile(path,views.back(),output,{});});
        fs::remove(depth);
        fs::remove(output);
        sample["tiles"][0]["depth"]["sha256"] = "../bad";
        std::ofstream(index) << sample;
        rejects([&]{readOseaCatalogue(index,{});});
        std::ofstream(index) << catalog;
    }
    const auto package = providerPackagePath(cache / "new profile", cell);
    {
        auto inventory = std::make_shared<ProviderCatalogue>();
        for (const auto& c : cells) inventory->emplace(c.id(),c);
        const std::array enabled{ChartProvider::openseamap};
        fs::create_directories(package.parent_path());
        const auto file = package.string() + ".ranges";
        std::ofstream(file,std::ios::binary) << data;
        auto scan = [&]{ return discoverCachedEncSources(cache / "new profile", false, enabled, inventory, {}, nullptr); };
        require(scan().archives.size()==2, "Offline discovery lost shared range");
        std::ofstream(file,std::ios::binary) << std::string(data.size(),'x');
        require(scan().archives.empty(), "Offline discovery admitted corrupt range");
        fs::remove(file);
    }
    const auto lockPath = providerCellLockPath(package, cell);
    require(lockPath == package.parent_path() / "b5_0_500000000.cell.lock" &&
            providerCellLockPath(package, cells.front()) != lockPath, "Expected distinct portable cell locks per band");
    {
        const CacheLock lock(lockPath, {});
        require(fs::is_regular_file(lockPath), "Provider cell lock is not a real filesystem file");
    }
    require(cells[0].osea->pack == cell.osea->pack && cells[0].version() == cell.version() &&
            cells[0].usage == 4 && cell.usage == 5, "Unshared detail slice");
    {
        ChartSources bulk;
        bulk.cacheDirectory = cache / "Europe";
        const auto catalogue = providerCataloguePath(bulk.cacheDirectory, ChartProvider::openseamap);
        const auto saved = providerPackagePath(bulk.cacheDirectory, cell);
        fs::create_directories(saved.parent_path());
        std::ofstream(catalogue) << catalog;
        fs::copy_file(path, saved);
        std::vector<LoadProgress> progress;
        const auto check = [&] {
            progress.clear();
            downloadProviderCharts(bulk, ChartProvider::openseamap, [&](LoadProgress p) {
                progress.push_back(std::move(p));
            });
        };
        for (const auto offline : {true, false}) {
            bulk.offline = offline;
            check();
            require(progress.size() == 1 && progress.front().total == 1 && progress.front().completed == 1 &&
                    progress.front().label == name + ": cached", "Shared OSEA pack must be checked only once");
        }
        require(!fs::exists(bulk.cacheDirectory / "noaa"), "European download created a NOAA cache");
        require(!fs::exists(bulk.cacheDirectory / "dataset-generations") &&
                !fs::exists(bulk.cacheDirectory / "chart-inventory.sqlite"), "Download started chart preparation");
        bulk.offline = true;
        auto partial = catalog;
        partial["progress"]["complete"] = false;
        std::ofstream(catalogue) << partial;
        rejects(check);
        require(progress.size() == 1 && progress.front().label == name + ": cached",
                "Partial releases must still cache every published pack");
        std::ofstream(catalogue) << catalog;
        std::ofstream(saved, std::ios::binary) << std::string(pack.size(), 'x');
        rejects(check);
        require(progress.size() == 1 && progress.front().label.find("SHA-256") != std::string::npos,
                "Same-size OSEA damage was not detected");
        fs::remove(saved);
        rejects(check);
        require(progress.size() == 1 && progress.front().label.ends_with("archive not cached"),
                "Missing OSEA pack was not reported");
    }
    if (!portrayal.empty()) {
        // As in the Amsterdam snapshot, three jobs can run but only one
        // decoder fits. Exercise full cells with no viewport or warm-up.
        ChartSources sources;
        sources.cacheDirectory = cache / "packs/osea-europe-north/cold";
        sources.catalogue = portrayal;
        sources.enableNoaa = false;
        sources.offline = true;
        sources.providers = {ChartProvider::openseamap};
        auto catalogue = std::make_shared<ProviderCatalogue>();
        for (const auto& item : cells) {
            catalogue->emplace(item.id(), item);
            sources.remoteCells.push_back(item.id());
        }
        sources.providerCatalogue = catalogue;
        const auto saved = providerPackagePath(sources.cacheDirectory, cell);
        fs::create_directories(saved.parent_path());
        fs::copy_file(path, saved);
        sources.resources = std::make_shared<ResourceManager>(ResourceBudgets{.temporaryBytes = 7 * mib});
        WorkerPool workers(3, sources.resources);
        std::size_t loaded{};
        streamCharts(sources, [&](Chart chart) {
            require(!chart.tiles.empty(), "Empty cold OSEA chart");
            ++loaded;
        }, {}, {}, &workers);
        const auto stats = sources.resources->snapshot();
        require(loaded == cells.size() && stats.peakTemporaryBytes >= 4 * mib &&
                stats.peakPending == 0 && stats.rejected == 0,
                "Full-cell OSEA decoders competed for the same workspace");

        // The light crosses the edge of the installed tile. Its base
        // footprint cannot be found by a query west of longitude zero.
        {
            const auto root = cache / "packs";
            const auto registry = (root / "registry.sqlite").u8string();
            auto db = sqlite::open(reinterpret_cast<const char*>(registry.c_str()), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
            sqlite::execute(db.get(), R"(
                CREATE TABLE active(id,revision,manifest);
                CREATE TABLE footprints(id,n);
                CREATE TABLE extent(n,w,e,s,north);
                INSERT INTO active VALUES('osea-europe-north','cold','{"version":5}');
                INSERT INTO footprints VALUES('osea-europe-north',1);
                INSERT INTO extent VALUES(1,0,1,50,51);
            )");
            const ChartViewport view{{-.08, 50.1, -.02, 50.2}, 6};
            const auto empty = cache / "offline";
            fs::create_directories(empty);
            std::vector<ChartInventoryCell> reach;
            appendViewportCells(reach, *catalogue, empty, view);
            require(reach.size()==1 && reach.front().symbolReachOnly, "Expected a cross-edge symbol");
            auto select = [&] {
                return chartCellsForViewportAndNearby(view, reach, empty, false, false, true, {}, 0).visible;
            };
            require(select().empty(), "Uninstalled symbol marked available");
            // The shared preparation pool predates this viewer and its pack install.
            PackScope viewer(std::make_shared<pack_roots_detail::Registry>());
            // An offline viewer has already settled on an empty view. Mount
            // a pack with its own catalogue without moving the camera.
            {
                auto live = sources;
                live.cacheDirectory = cache / "stationary";
                // Setup has already installed the base map and its symbols.
                // Keep atlas rasterization out of the viewport timeout.
                fs::create_directories(live.cacheDirectory);
                fs::copy(sources.cacheDirectory / "portrayal", live.cacheDirectory / "portrayal",
                         fs::copy_options::recursive);
                live.remoteCells.clear();
                live.providerCatalogue.reset();
                live.prefetchNm = 0;
                live.areaView = ChartViewport{{.1, 50.1, .2, 50.2}, 6};
                live.area = live.areaView->area;
                live.optionalAreaCoverage = true;
                std::ofstream(providerCataloguePath(sources.cacheDirectory, ChartProvider::openseamap)) << catalog;
                BackgroundLoader loader(workers, live, true, false, 16, false, [] {});
                const auto waitForView = [&](const char* phase) {
                    bool visible = false;
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
                    while (std::chrono::steady_clock::now() < deadline) {
                        if (auto update = loader.take()) {
                            for (const auto& page : update->charts)
                                if (page.id() == cell.id() && !page.tiles.empty()) visible = true;
                            if (update->finished) {
                                if (!update->error.empty()) throw std::runtime_error(update->error);
                                return visible;
                            }
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    }
                    throw std::runtime_error(std::string("Stationary pack view did not settle ") + phase);
                };
                require(!waitForView("before installation"), "Chart visible before pack installation");
                setPackRoot(root);
                loader.requestViewport(*live.areaView);
                require(waitForView("after installation"), "New OSEA pack required a camera move");
            }
            const auto visible = select();
            require(!cachedChartCoverage(empty, {}).empty(), "Offline pack has no coverage outline");
            auto offline = sources;
            offline.cacheDirectory = empty;
            offline.remoteCells = visible;
            const auto tileCount = [&] {
                std::optional<std::size_t> count;
                streamCharts(offline, [&](Chart chart) {
                    require(!count && chart.id() == cell.id(), "Wrong offline pack page");
                    count = chart.tiles.size();
                }, {}, {}, &workers);
                return count.value();
            };
            require(tileCount() > 0 && !fs::exists(providerPackagePath(empty, cell).parent_path()),
                    "Mounted pack required a raw OpenSeaMap archive");

            // A pack prepared before the harbor label change still works
            // offline. A different key must not bypass the portrayal check.
            {
                using namespace chart_loading;
                const auto& folder = sources.cacheDirectory;
                const auto head = InventoryStore(folder / "chart-inventory.sqlite", true).active("installed", cell.id(), false);
                require(head.has_value(), "Missing pack head");
                const auto manifest = readGenerationManifest(folder, *head);
                const auto file = folder / head->generationManifest;
                const auto bundle = folder / generationDirectory / head->cell.fingerprint;
                const auto publish = [&](const fs::path& mesh) {
                    writeGenerationManifest(file, bundle, false, manifest.source, mesh, manifest.member, folder);
                };
                CatalogueCompiler symbols(folder, portrayal, true, sources.portrayal.palette, {}, false);
                const auto old = portrayalKey({}, symbols.layoutDigest(), {}, LabelLayout::original);
                const auto selector = fingerprintSources({}, {}, oseaNormalization);
                const auto previous = manifest.mesh.parent_path() / (fingerprintSources({}, {}, old + ":" + selector) + ".mesh");
                require(previous != manifest.mesh, "New charts used the previous label key");
                fs::copy_file(manifest.mesh, previous);
                publish(previous);
                require(tileCount() > 0, "Previous label layout lost chart coverage");
                require(!fs::exists(empty / "pack-portrayal"), "Rebuilt a compatible pack mesh");
                const auto unknown = previous.parent_path() / (std::string(64, '0') + ".mesh");
                fs::rename(previous, unknown);
                publish(unknown);
                try {
                    tileCount();
                    throw std::runtime_error("Unknown pack portrayal was accepted");
                } catch (const std::runtime_error& error) {
                    if (std::string_view(error.what()).find("Incompatible prepared portrayal") == std::string_view::npos) throw;
                }
                publish(manifest.mesh);
            }
            // The built-in S-57 renderer cannot draw OSEA feature records.
            // Give a relocated viewer a repair command instead of a key error.
            {
                auto basic = offline;
                basic.cacheDirectory = cache / "without-symbols";
                basic.catalogue.clear();
                try {
                    streamCharts(basic, [](Chart) {});
                    throw std::runtime_error("Drew an OSEA pack without its required symbols");
                } catch (const std::runtime_error& error) {
                    if (std::string_view(error.what()).find("--prepare-catalogue") == std::string_view::npos) throw;
                }
            }
            setPackRoot({});
            require(visible == std::vector{cell.id()} && select().empty(), "Offline pack lost a cross-edge light");

            // This packed tile lies outside the test region. Only a separate
            // full archive in the writable cache can supply it without clipping.
            sqlite::execute(db.get(), R"(
                UPDATE active SET manifest='{"version":5,"coverage":{"type":"Polygon",
                    "coordinates":[[[1,1],[2,1],[1,2],[1,1]]]}}';
            )");
            setPackRoot(root);
            require(cachedChartCoverage(empty, {}).empty(), "Overview shows tiles outside the installed region");
            require(tileCount() == 0, "Pack supplied geometry beyond its region");
            const auto independent = providerPackagePath(empty, cell);
            fs::create_directories(independent.parent_path());
            fs::copy_file(path, independent);
            require(tileCount() > 0, "Pack clipped independently cached chart geometry");
            fs::rename(independent, independent.string() + ".ranges");
            require(tileCount() > 0, "Pack clipped an independently verified range");
            setPackRoot({});
            require(select() == visible, "Offline selection ignored an independently verified range");
            fs::resize_file(independent.string() + ".ranges", 0);
            require(select().empty(), "A truncated range supplied offline coverage");
            setPackRoot(root);
            require(tileCount() == 0, "A truncated range bypassed the pack boundary");
            setPackRoot({});

            // A standalone installed generation remains usable across its
            // entire footprint after raw files have been removed.
            fs::copy_file(path, independent);
            require(tileCount() > 0, "Could not prepare independent chart");
            fs::remove(independent);

            // Online, a pack that already holds the advertised depth is shown
            // without another transfer.
            auto layered = cell;
            auto slice = std::make_shared<OseaSlice>(*cell.osea);
            slice->depthSha256 = std::string(64, 'a');
            slice->depthBytes = 1;
            auto online = sources;
            online.offline = false;
            online.cacheDirectory = cache / "online";
            const auto packages = providerPackagePath(online.cacheDirectory, cell).parent_path();
            slice->depthPath = packages / (slice->depthSha256 + ".depth.pack");
            layered.osea = slice;
            online.providerCatalogue = std::make_shared<ProviderCatalogue>(ProviderCatalogue{{cell.id(), layered}});
            online.remoteCells = {cell.id()};
            online.resources = std::make_shared<ResourceManager>(ResourceBudgets{.temporaryBytes = 128 * mib});
            {
                const auto inventory = (root / "osea-europe-north/cold/chart-inventory.sqlite").u8string();
                const auto packed = sqlite::open(reinterpret_cast<const char*>(inventory.c_str()), SQLITE_OPEN_READWRITE);
                sqlite::Statement version(packed.get(), "UPDATE revision SET provider_version=?");
                version.bind(1, layered.completeVersion());
                version.run();
            }
            require(layered.version() != layered.completeVersion(), "The fixture needs a missing depth file");
            offline.providerCatalogue = online.providerCatalogue;
            setPackRoot(root);
            require(tileCount() > 0, "Newer regional pack hid an independent installed generation");
            setPackRoot({});
            sqlite::execute(db.get(), R"(UPDATE active SET manifest='{"version":5}';)");
            setPackRoot(root);
            std::vector<std::string> shown;
            streamCharts(online, [&](Chart chart) { shown.push_back(chart.sourcePackageVersion); });
            setPackRoot({});
            require(shown == std::vector{layered.completeVersion()}, "Installed pack was not shown online");
            require(!fs::exists(packages), "Installed chart was downloaded again");

            // The standalone viewer reuses preparation threads created before
            // its engine. A pack installed through the running chart belongs
            // only to that engine. There is no separate raw archive to read.
            WorkerPool existingPool(2, online.resources);
            {
                PackScope viewer(std::make_shared<pack_roots_detail::Registry>());
                setPackRoot(root);
                // Also run the online cache check on a transfer thread.
                for (auto [offline, refresh] : {std::pair{true, false}, {false, false}, {false, true}}) {
                    online.offline = offline;
                    online.refreshCachedCells = refresh;
                    shown.clear();
                    streamCharts(online, [&](Chart chart) { shown.push_back(chart.sourcePackageVersion); },
                                 {}, {}, &existingPool);
                    require(shown == std::vector{layered.completeVersion()}, "Live installation was not visible");
                    require(!fs::exists(packages), "Worker tried to extract the original OSEA archive");
                }
            }
            require(chartPackRoots().empty(), "Viewer packs escaped into another session");
        }

        // A broader chart that cannot be opened leaves a gap on the screen.
        // It must not keep the previous safety contour on the other charts.
        for (const bool damaged : {false, true}) {
            auto gap = sources;
            gap.cacheDirectory = cache / (damaged ? "safety-damaged" : "safety-missing");
            gap.remoteCells.clear();
            gap.prefetchNm = 0;
            gap.resources = std::make_shared<ResourceManager>(ResourceBudgets{.temporaryBytes = 128 * mib});
            const auto archive = providerPackagePath(gap.cacheDirectory, cell);
            fs::create_directories(archive.parent_path());
            if (damaged) std::ofstream(archive, std::ios::binary) << std::string(pack.size(), 'x');
            auto coastal = catalog;
            coastal["tiles"][0].update({{"id", "b3_0_500000000.osea"}, {"features", {6}},
                {"bounds", {0, 50, 1.25, 51.25}}, {"display", {0, 50, 1.25, 51.25}}});
            coastal["assets"][name]["band"] = 3;
            std::ofstream(providerCataloguePath(gap.cacheDirectory, ChartProvider::openseamap)) << coastal;
            const std::vector<std::string> broader{"openseamap:b3_0_500000000"};
            const auto view = noaaViewport({mercator(.12, 50.12), 2}, {800, 600});
            require(view.maxUsageBand > 3, "The safety fixture must zoom past the Coastal band");
            require(SDL_InitSubSystem(SDL_INIT_EVENTS) == 0, "Cannot initialize loader events");
            {
                WorkerPool pool(2, gap.resources);
                BackgroundLoader loader(pool, gap, true, false, 16, /*warmCachedMeshes=*/false);
                const auto await = [&](const auto& predicate) {
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
                    while (std::chrono::steady_clock::now() < deadline) {
                        if (auto update = loader.take(); update && predicate(*update)) return true;
                        SDL_Event event{};
                        SDL_WaitEventTimeout(&event, 20);
                    }
                    return false;
                };
                loader.requestViewport(view);
                require(await([&](const LoadUpdate& update) {
                    return update.desired && (damaged ? update.desired->charts : update.desired->unavailable) == broader;
                }), "The broader chart was not selected for the gap");
                SafetyConfiguration safety{1, gap.portrayal};
                safety.portrayal.safety_contour = 8;
                loader.requestSafety(safety, view);
                SafetyPreparationStatus status;
                const bool finished = await([&](const LoadUpdate& update) {
                    if (!update.safety || update.safety->requested.revision != 1 ||
                        update.safety->state == SafetyPreparationState::pending) return false;
                    status = *update.safety;
                    return true;
                });
                for (const auto& [id, reason] : status.unavailable) std::cerr << id << ": " << reason << '\n';
                require(finished && status.state == SafetyPreparationState::active && status.effective.revision == 1,
                        "A broader chart that cannot be opened blocked the safety profile");
            }
            SDL_QuitSubSystem(SDL_INIT_EVENTS);
        }

        // A distant stationary camera cannot select either band by prediction.
        for (bool partialOnly : {false, true}) {
            // Either a full pack or a verified slice must produce both meshes.
            sources.cacheDirectory = cache / (partialOnly ? "idle-slice" : "idle");
            sources.remoteCells.clear();
            sources.prefetchNm = 0;
            sources.resources = std::make_shared<ResourceManager>(ResourceBudgets{.temporaryBytes = 128 * mib});
            const auto packPath = providerPackagePath(sources.cacheDirectory, cell);
            fs::create_directories(packPath.parent_path());
            if (partialOnly) std::ofstream(packPath.string() + ".ranges", std::ios::binary) << data;
            else fs::copy_file(path, packPath);
            std::ofstream(providerCataloguePath(sources.cacheDirectory, ChartProvider::openseamap)) << catalog;
            sources.areaView = noaaViewport({mercator(-74, 40), 5}, {800, 600});
            sources.area = sources.areaView->area;
            sources.optionalAreaCoverage = true;
            require(SDL_InitSubSystem(SDL_INIT_EVENTS) == 0, "Cannot initialize loader events");
            {
                WorkerPool pool(3, sources.resources);
                InventoryStore inventory(sources.cacheDirectory / "chart-inventory.sqlite");
                // Hold most of the optional workspace briefly on the slice
                // pass. The first denied decoder must still get another turn.
                auto held = sources.resources->tryReserve(ResourceKind::preparation,
                    partialOnly ? 95 * mib : 0, Priority::visibleChart);
                require(held.has_value(), "Cannot reserve idle sweep test workspace");
                BackgroundLoader loader(pool, sources, true, false, 16);
                const auto ready = [&](const ProviderCell& item) {
                    const auto head = inventory.active("installed", item.id(), false);
                    if (!head || head->generationManifest.empty()) return false;
                    auto mesh = sources.cacheDirectory / head->generationManifest;
                    return fs::is_regular_file(mesh.replace_extension(".mesh"));
                };
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
                while (!std::ranges::all_of(cells, ready)) {
                    const auto now = std::chrono::steady_clock::now();
                    const auto usage = sources.resources->snapshot();
                    if (held && (usage.rejected || now >= deadline - std::chrono::seconds(6))) held.reset();
                    if (now >= deadline) {
                        std::cerr << "Idle OSEA " << (partialOnly ? "slice" : "archive")
                                  << " rejected=" << usage.rejected << " pending=" << usage.pending;
                        for (const auto& item : cells) if (!ready(item)) std::cerr << " missing=" << item.id();
                        std::cerr << '\n';
                        throw std::runtime_error("Idle sweep missed a downloaded OSEA band");
                    }
                    if (auto update = loader.take()) {
                        require(update->error.empty(), update->error.c_str());
                        require(update->charts.empty(), "Offscreen OSEA mesh reached the viewer");
                    }
                    SDL_Event event{};
                    SDL_WaitEventTimeout(&event, 20);
                }
            }
            SDL_QuitSubSystem(SDL_INIT_EVENTS);
        }
    }
    for (const auto& view : cells) {
        const auto local = cache / (view.cell + ".osea");
        extractOseaTile(path, view, local, {});
        bool buoy = false;
        const auto metadata = readOseaRecords(local, [&](const ChartFeature& r) {
            buoy |= r.sourceType == "osea:LateralBuoy";
        }, {});
        require(metadata.usageBand == view.usage && buoy == (view.usage == 5), "Incorrect detail mask");
    }
    auto sparse = catalog;
    sparse["tiles"][0]["features"] = {0, 0, 6};
    std::ofstream(index) << sparse;
    rejects([&] { readOseaCatalogue(index, {}); });
    sparse = catalog;
    std::ofstream(index) << sparse;
    ProviderCatalogue remote;
    for (auto& view : readOseaCatalogue(index, {})) remote.emplace(view.id(), view);
    const ChartViewport waterfront{{.1, 50.1, .2, 50.2}, 6};
    std::vector<ChartInventoryCell> visible;
    appendViewportCells(visible, remote, cache, waterfront);
    require(visible.front().usageBand == 5 &&
            chartCellsForViewportAndNearby(waterfront, visible, cache, false, false, false, {}, 0).visible ==
                std::vector{visible.front().id()}, "Missing non-port waterfront at close zoom");
    {
        ChartViewport close{{.1, 50.1, .2, 50.2}, 6, std::pair{.15, 50.15}};
        close.quilt = std::make_shared<ChartQuilt>();
        std::vector<ChartInventoryCell> keys;
        appendViewportCells(keys, remote, cache, close);
        const auto selected = chartCellsForViewportAndNearby(close, keys, cache, false, false, false, {}, 0);
        require(selected.stack.size() == 2 && selected.visible == std::vector{visible.front().id()} &&
                std::ranges::count(selected.stack, 5u, &ChartStackEntry::band) == 1,
                "Close zoom duplicated a Harbor key");
    }
    {
        const auto invalid = tile("B42", 56);
        std::ofstream(output, std::ios::binary) << invalid;
        rejects([&] { readOseaRecords(output, [](const auto&) {}, {}); });
        fs::remove(output);
    }
    {
        const auto payload = tile("B42", osea::detailViews);
        const auto hash = digest(payload), file = hash + ".pack";
        auto& row = sparse["tiles"][0];
        row["pack"] = file;
        row["sha256"] = hash;
        row["length"] = payload.size();
        sparse["assets"] = {{file, {{"sha256", hash}, {"bytes", payload.size()}, {"band", 4},
                                    {"url", base + "tiles-europe-v7-n45-e0/" + file}}}};
        std::ofstream(index) << sparse;
        std::ofstream(cache / file, std::ios::binary) << payload;
        remote.clear();
        for (auto& view : readOseaCatalogue(index, {})) remote.emplace(view.id(), view);
        const auto& harbor = remote.at(visible.front().id());
        const auto local = cache / (harbor.cell + ".osea");
        validateOseaPack(cache / file, harbor, {});
        extractOseaTile(cache / file, harbor, local, {});
        bool buoy = false;
        const auto metadata = readOseaRecords(local, [&](const ChartFeature& f) {
            buoy |= f.sourceType == "osea:LateralBuoy" && f.scaleMinimum == 7999;
        }, {});
        require(metadata.usageBand == 5 && buoy, "Harbor-only view lost its close-zoom features");
    }
    require(cell.downloadUrl() == packUrl && oseaCatalogUrl == base + "tiles-europe-catalog-v7/charts.json.zst",
            "The catalog and regional download locations were confused");
    require(cell.version() == digest(data) && cell.archiveId() == digest(pack) &&
            cell.downloadBytes() == pack.size(), "Confused tile and archive identity");
    auto split = catalog;
    const auto half = data.size() / 2;
    if (half >= 64) {
        auto& tiles = split["tiles"];
        tiles[0]["length"] = half;
        auto other = entry;
        other["id"] = "b4_2500000_500000000.osea";
        other["display"] = {.25, 50, .5, 50.25};
        other["offset"] = half;
        other["length"] = data.size() - half;
        tiles.push_back(other);
        std::ofstream(index) << split;
        const auto pair = readOseaCatalogue(index, {});
        require(pair.size() == 4 && pair.front().osea->pack == pair.back().osea->pack, "Duplicate pack metadata");
    }
    auto west = catalog;
    west["tiles"][0]["id"] = "b4_-2500000_500000000.osea";
    west["tiles"][0]["display"] = {-.25, 50, 0, 50.25};
    std::ofstream(index) << west;
    rejects([&] { readOseaCatalogue(index, {}); });
    const auto westUrl = base + "tiles-europe-v7-n45-w15/" + name;
    west["assets"][name]["url"] = westUrl;
    std::ofstream(index) << west;
    require(readOseaCatalogue(index, {}).front().downloadUrl() == westUrl, "Wrong release west of Greenwich");
    for (const auto& url : {base + "tiles-europe-v7/" + name, base + "tiles-europe-catalog-v7/" + name,
                            packUrl + "?alt",
                            base + "tiles-europe-v7-n45-e0/../" + name, base + "tiles-europe-v7-n45-e0/other.pack"}) {
        auto bad = catalog;
        bad["assets"][name]["url"] = url;
        std::ofstream(index) << bad;
        rejects([&] { readOseaCatalogue(index, {}); });
    }
    auto wrongBand = catalog;
    wrongBand["assets"][name]["band"] = 5;
    std::ofstream(index) << wrongBand;
    rejects([&] { readOseaCatalogue(index, {}); });
    auto old = catalog;
    old["format"] = old["schema"] = 6;
    std::ofstream(index) << old;
    rejects([&] { readOseaCatalogue(index, {}); });
    for (unsigned n : {0u, 7u}) {
        auto wrongCount = catalog;
        wrongCount["tiles"][0]["features"][1] = n;
        std::ofstream(index) << wrongCount;
        const auto mismatched = readOseaCatalogue(index, {});
        rejects([&] { extractOseaTile(path, mismatched.back(), output, {}); });
    }
    ProviderCatalogue all;
    for (unsigned i = 1; i <= osea::bands.size(); ++i) {
        auto copy = cell;
        copy.usage = i;
        copy.compilationScale = osea::bands[i-1].scale;
        copy.cell[1] = char('0' + i);
        const auto step = osea::bands[i-1].step;
        const auto south = i == 1 ? 45. : 50.;
        copy.coverage = {{0, south, step, south + step}};
        if (i == 1) copy.cell = "b1_0_450000000";
        all.emplace(copy.id(), copy);
    }
    ProviderViewportIndex pianoIndex;
    auto snapshot = std::make_shared<const ProviderCatalogue>(all);
    for (unsigned i = 1; i <= osea::bands.size(); ++i) {
        ChartViewport view{{.1, 50.1, .2, 50.2}, i, std::pair{.15, 50.15}};
        auto quilt = std::make_shared<ChartQuilt>();
        view.quilt = quilt;
        std::vector<ChartInventoryCell> indexed, direct;
        pianoIndex.append(indexed, snapshot, cache, view);
        appendViewportCells(direct, all, cache, view);
        const auto select = [&](const auto& inventory) {
            return chartCellsForViewportAndNearby(view, inventory, cache, false, false, false, {}, 200);
        };
        const auto automatic = select(indexed);
        require(automatic.stack.size() == osea::bands.size() && automatic.stack == select(direct).stack &&
                automatic.visible.size() == 1 && automatic.nearby.empty() &&
                all.at(automatic.visible.front()).usage == i, "Piano changed automatic OSEA work");
        for (unsigned band = 1; band <= osea::bands.size(); ++band) {
            const auto key = std::ranges::find(automatic.stack, band, &ChartStackEntry::band);
            require(key != automatic.stack.end() && key->scale == osea::bands[band-1].scale,
                    "Missing OSEA scale key");
            quilt->reference = key->id;
            require(select(indexed).visible == std::vector{key->id}, "OSEA key did not select its own view");
        }
        quilt->reference.clear();
        quilt->hidden.insert(automatic.visible.front());
        const auto hidden = select(indexed);
        require(hidden.stack.size() == osea::bands.size() && hidden.visible.empty(), "Hidden band triggered another scale");
        ChartProviderSelection disabled;
        disabled.set(ChartProvider::openseamap, false);
        indexed.clear();
        pianoIndex.append(indexed, snapshot, cache, view, disabled);
        require(indexed.empty(), "Disabled OSEA layer populated piano");
        view.quilt.reset();
        std::vector<ChartInventoryCell> result;
        appendViewportCells(result, all, cache, view);
        const auto plain = select(result);
        require(plain.visible.size() == 1 && all.at(plain.visible.front()).usage == i, "Mixed usage bands in one viewport");
        if (i < osea::bands.size()) {
            const auto scale = osea::bands[i-1].floor;
            require(chartBandForScale(scale) == i + 1 && chartBandForScale(scale + 1) == i,
                    "Zoom thresholds diverged from published bands");
        }
    }
    std::ofstream(index) << catalog;
    validateOseaPack(path, cell, {});
    extractOseaTile(path, cell, output, {});
    // A small first view should query the pack by display reach. Neither
    // light is inside this rectangle, but their ranges extend into it.
    unsigned lights = 0, waterPages = 0;
    readOseaRecords(output, [&](const ChartFeature& row) {
        if (row.type == "DataCoverage") {
            require(row.bounds && row.bounds->minX == 0 && row.bounds->maxX == .25, "Lost the full cell footprint");
        } else if (row.type == "UnsurveyedArea") {
            ++waterPages;
            require(row.bounds && row.bounds->minX == .137 && row.bounds->maxX == .139 &&
                    row.bounds->minY == 50.123 && row.bounds->maxY == 50.127, "Water was not clipped to its page");
        } else {
            require((row.type == "LightAllAround" || row.type == "LightSectored") &&
                    featureAttribute(row.sourceAttributes, "osea:anchor"), "Page lost light metadata or kept a remote mark");
            ++lights;
        }
    }, {}, OseaWindow{{.137, 50.123, .139, 50.127}, 7999});
    require(lights == 3 && waterPages == 1, "Missing light sectors or water in a partial view");
    readOseaRecords(output, [&](const ChartFeature& row) {
        require(row.type == "DataCoverage" || row.type == "UnsurveyedArea",
                "The wider page retained a block beyond its SCAMIN");
    }, {}, OseaWindow{{.123, 50.123, .139, 50.127}, 8000});
    unsigned island = 0;
    readOseaRecords(output, [&](const ChartFeature& row) {
        if (row.type == "DataCoverage") return;
        require(row.type == "LandArea" && row.bounds && row.bounds->minX == .06 && row.bounds->maxX == .09,
                "Clipping added a false coastline or flooded an island");
        ++island;
    }, {}, OseaWindow{{.06, 50.06, .09, 50.09}, 8000});
    require(island == 1, "Island disappeared from the initial page");
    // The complete import must still see the original rings and records.
    unsigned count = 0, aroundCount = 0, sectorCount = 0;
    const auto info = readOseaRecords(output, [&](const ChartFeature& row) {
        ++count;
        if (row.type == "DataCoverage") require(row.sourceType == "osea:DataCoverage", "Lost community origin");
        else if (row.type == "UnsurveyedArea") {
            OGRPolygon water;
            std::size_t consumed{};
            require(water.importFromWkb(row.geometry.data(), row.geometry.size(), wkbVariantIso, consumed) == OGRERR_NONE &&
                    water.getNumInteriorRings() == 1, "Water covered the island");
        } else if (row.type == "LateralBuoy") {
            const auto* seamark = featureAttribute(row.sourceAttributes, "seamark:type");
            const auto* origin = featureAttribute(row.sourceAttributes, "osea:timestamp");
            require(row.sourceId == "n42/LateralBuoy" && row.scaleMinimum == 7999 &&
                    featureAttribute(row.sourceAttributes, "osea:anchor") &&
                    featureAttribute(row.attributes, "marksNavigationalSystemOf") &&
                    featureAttribute(row.sourceAttributes, "seamark:name") &&
                    seamark && attributeText(*seamark) == "buoy_lateral" &&
                    origin && attributeText(*origin) == "1704067200" &&
                    !featureAttribute(row.sourceAttributes, "osea:visibility"), "Lost mark metadata");
        } else if (row.type == "LightAllAround" || row.type == "LightSectored") {
            if (row.type == "LightSectored") ++sectorCount;
            else ++aroundCount;
            const auto* group = featureAttribute(row.attributes, "rhythmOfLight.signalGroup");
            require(group && attributeText(*group) == "3" && ChartRow(row, EncStandard::s101).number("SIGPER") == 9,
                    "Lost light group or period during portrayal");
        } else if (row.type == "SeabedArea" || row.type == "MooringArea" || row.type == "RestrictedArea") {
            const ChartRow record(row, EncStandard::s101);
            require(featureAttribute(row.sourceAttributes, "osea:anchor"), "Missing co-located mark");
            if (row.type == "SeabedArea") {
                require(featureAttribute(row.attributes, "featureName.name") && record.text("OBJNAM").empty() &&
                        attributeText(*featureAttribute(row.attributes, "surfaceCharacteristics[1].natureOfSurface")) == "4",
                        "Seabed mixture or single name ownership lost");
            } else if (row.type == "MooringArea") {
                require(attributeText(*record.value("categoryOfMooringArea")) == "1,2" &&
                        record.text("OBJNAM") == "Cala", "Mooring field lost");
            } else {
                require(attributeText(*record.value("RESTRN")) == "1", "Anchoring ban lost");
            }
        } else if (row.type == "Coastline") {
            require(row.sourceType == "osea:boundary", "Synthetic coastline");
        } else require(row.type == "LandArea", "Unexpected record");
    }, {});
    require(count == 11 && aroundCount == 1 && sectorCount == 2 &&
            info.cell == cell.cell && info.usageBand == 5 && info.compilationScale == 22000 && info.depthUnits.empty(), "Unexpected light, surface or depth metadata");
    {
        std::size_t largest{}, measured{};
        const auto records = spoolOseaDataset(output, cache, {}, {}, &largest);
        records.replay([&](const ChartFeature& row) { measured = std::max(measured, row.geometry.size()); });
        require(largest && largest == measured, "Wrong geometry size for parallel OSEA indexing");
        const auto sectorOrEdge = [](std::string_view source, std::string_view type) {
            return source == "osea:boundary" || type == "LightSectored";
        };
        std::vector<std::size_t> ordinals;
        records.replayKind(RecordKind::feature, [&](const ChartFeature& row, std::size_t ordinal) {
            require(sectorOrEdge(row.sourceType, row.type) && !row.geometry.empty(), "Wrong class or missing geometry");
            ordinals.push_back(ordinal);
        }, sectorOrEdge);
        require(ordinals == std::vector<std::size_t>{3, 7, 8}, "Filtered spool changed chart pick IDs");
        constexpr std::array<std::string_view, 1> types{"osea:LightSectored"};
        std::stop_source stop;
        rejects([&] {
            records.replaySourceTypes(types, ChartRecordLinks::required,
                [&](const ChartFeature&, std::size_t) { stop.request_stop(); }, stop.get_token());
        });
        ordinals.clear();
        records.replaySourceTypes(types, ChartRecordLinks::required,
            [&](const ChartFeature&, std::size_t ordinal) { ordinals.push_back(ordinal); });
        require(ordinals == std::vector<std::size_t>{7, 8}, "Canceled spool replay affected the next pass");
    }
    broaderCharts(cache, cell);
    selection(cache, cell);
    testPrediction(cache, cell);
    ProviderCatalogue neighbours;
    const ChartViewport view{{-.18, 50.1, -.15, 50.12}, 6};
    for (int i = 0; i < 6; ++i) {
        auto neighbour = cell;
        neighbour.cell = std::to_string(i) + "_test";
        neighbours.emplace(neighbour.id(), neighbour);
    }
    require(oseaReadAhead(neighbours, cache, view, 200, {}).cells.empty(), "Prefetch requested a new pack");
    const auto forward = oseaReadAhead(neighbours, cache, view, 200, {}, {.east = 1}, true);
    require(forward.downloadPack == cell.archiveId() && forward.cells.size() == 4 &&
            oseaReadAhead(neighbours, cache, view, 200, {}, {.east = -1}, true).cells.empty(),
            "Do not start a new transfer behind a moving viewport");
    const auto saved = providerPackagePath(cache, cell);
    fs::create_directories(saved.parent_path());
    fs::copy_file(path, saved);
    require(oseaReadAhead(neighbours, cache, view, 200, {}).cells.size() == 4, "Unbounded or missing read-ahead");
    for (auto radius : {0, 1}) {
        require(oseaReadAhead(neighbours, cache, view, radius, {}).cells.empty(), "Ignored prefetch radius");
    }
    require(oseaReadAhead(neighbours, cache, {{-2, 50.1, -1.8, 50.2}, 6}, 200, {}).cells.empty(),
            "Unrelated harbour entered the idle queue");
    std::stop_source cancelled;
    cancelled.request_stop();
    rejects([&] { readOseaCatalogue(index, cancelled.get_token()); });
    rejects([&] { readOseaRecords(output, [](const auto&) {}, cancelled.get_token()); });
    std::ofstream(path, std::ios::binary) << pack.substr(0, pack.size() - 1) << char(pack.back() ^ 1);
    rejects([&] { validateOseaPack(path, cell, {}); });
    rejects([&] { extractOseaTile(path, cell, output, {}); });
    catalog["assets"][name]["url"] = "https://example.org/" + name;
    std::ofstream(index) << catalog;
    rejects([&] { readOseaCatalogue(index, {}); });
    catalog["assets"][name] = asset;
    catalog["tiles"][0]["offset"] = 1;
    std::ofstream(index) << catalog;
    rejects([&] { readOseaCatalogue(index, {}); });
}

void drainageBanks() {
    OseaBankDensity density;
    using Point = Projection::Position;
    const Point a{0, 10}, b{1000, 10};
    density.add(a, b);
    require(density.limit(a, b) == 0, "Isolated coastline lost");
    for (int n = 1; n < 20; ++n) density.add({0, n * 20.0}, {1000, n * 20.0});
    const auto limit = density.limit(a, b);
    require(limit > 15000 && limit < 65000 && density.limit(b, a) == limit,
            "Crowded banks should emerge in the Harbor band");
    require(density.limit({-1000, 10}, {0, 10}) == 0, "Density leaked into a neighbouring cell");
    for (int n = 20; n < 100; ++n) density.add({0, n * 9.0}, {1000, n * 9.0});
    require(density.limit(a, b) == 15000, "Bank strokes hidden at close zoom");
    OseaWaterwayNames names;
    const auto add = [&](std::string_view name, float x, float scale) {
        names.add(name, EncPoint{x, 10, "NEWOBJ", {}}, scale);
    };
    add("Canal", 0, 100000);
    add("Canal", 1000, 100000);
    add("Canal", 8000, 100000);
    add("River", 1000, 100000);
    add("Minor first", 0, 15000);
    add("Minor first", 500, 30000);
    add("Major first", 500, 30000);
    add("Major first", 0, 15000);
    std::vector<float> limits;
    std::move(names).finish([&](EncPoint, float scale) { limits.push_back(scale); });
    require(limits == std::vector<float>{100000, 16666, 100000, 100000, 8333, 30000, 30000, 8333},
            "Repeated waterway names lost spacing or visibility priority");
}

// Contour labels follow the selected unit and never overstate a depth.
void contourLabels() {
    using enum SoundingUnit;
    require(oseaContourLabel(20, metres) == "20 m" && oseaContourLabel(20, feet) == "65 ft" &&
            oseaContourLabel(20, fathoms) == "10.9 fm" && oseaContourLabel(18.288, fathoms) == "10 fm" &&
            oseaContourLabel(3.048, feet) == "10 ft" && oseaContourLabel(2.5, metres) == "2.5 m",
            "Contour label lost its unit or overstated the depth");
    require(oseaContourLabel(0, feet) == "0 ft" && oseaContourLabel(-1, feet) == "-4 ft",
            "Drying contour label is wrong");
    require(oseaContourLabel(30, feet, " MSL (model)") == "98 ft MSL (model)", "Contour label lost its reference");
}

void caves() {
    using namespace native_enc_detail;
    require(osea_cave("18") && osea_cave("2,18") && !osea_cave("") && !osea_cave("1,8") && !osea_cave("118"),
            "Cave category was misread");
    require(osea_cave_label("") == "Cave" && osea_cave_label("Calypso Cave") == "Calypso Cave" &&
            osea_cave_label("Grotta Azzurra") == "Grotta Azzurra (cave)", "Cave caption is wrong");
    // S-57 calls a helipad a category of runway.
    ChartFeature helipad;
    helipad.type = "Helipad";
    helipad.sourceType = "osea:Helipad";
    helipad.sourceId = "n1/Helipad";
    OGRPoint place(1, 2);
    helipad.geometry.resize(place.WkbSize());
    require(static_cast<const OGRGeometry&>(place).exportToWkb(wkbNDR, helipad.geometry.data()) == OGRERR_NONE,
            "Could not write a point");
    const ChartRow record(helipad, EncStandard::s101);
    require(record.primitive() == 1 && record.source().type == "Helipad" &&
            s101FeatureAcronym("Helipad") == "RUNWAY", "Helipad became a runway");
}

// National limits at sea differ from internal ones, and land borders keep
// the catalogue line.
void maritimeLimits() {
    const std::vector<FeatureAttribute> land{{"boundary", std::string("administrative")}};
    auto sea = land;
    sea.push_back({"maritime", std::string("yes")});
    const std::vector<FeatureAttribute> named{{"boundary", std::string("maritime")}};
    const auto style = [](std::string_view type, const auto& source) {
        return native_enc_detail::osea_limit_stroke(s101FeatureAcronym(type), source);
    };
    const auto territorial = style("TerritorialSeaArea", sea);
    require(territorial && territorial->dashes.size() == 2, "Territorial sea is not a dash-dot line");
    for (const auto* type : {"ContiguousZone", "ExclusiveEconomicZone", "ContinentalShelfArea"}) {
        const auto zone = style(type, sea);
        require(zone && zone->dashes.size() == 2 && zone->width < territorial->width, "Zone resembles a territorial sea");
    }
    for (const auto* type : {"StraightTerritorialSeaBaseline", "AdministrationArea"}) {
        const auto limit = style(type, sea);
        require(limit && limit->dashes.size() == 1 && limit->width < territorial->width, "Internal limit too prominent");
    }
    require(style("AdministrationArea", named).has_value(), "Missed boundary=maritime");
    require(!style("AdministrationArea", land) && !style("RestrictedArea", sea), "Changed a line that is not a limit at sea");
}

// Objects without an S-101 class need a mark of their own. Each one must
// appear on the chart, including classes that a later OSEA revision adds.
void communityObjects(const fs::path& cache) {
    using native_enc_detail::communityMark;
    using enum osea::Path::Kind;
    std::vector<std::string> classes;
    for (const auto& entry : osea::vocabulary::classNames) {
        if (entry.spelling.starts_with("osea:")) classes.emplace_back(entry.spelling);
    }
    require(classes.size() >= 25, "The vocabulary lost its extension classes");
    classes.emplace_back("osea:Unknown-250");
    // An object of a class to come says what it is, from its tags or its class.
    ChartFeature later;
    require(communityMark("osea:TidalPool", later).caption == "Tidal pool" &&
            communityMark("osea:Unknown-250", later).caption == "unknown object", "A new class has no label");
    later.sourceAttributes = {{"man_made", "wave_power"}};
    require(communityMark("osea:Unknown-250", later).caption == "wave power", "A new class hides what its tags say");
    later.sourceAttributes = {{"man_made", "offshore_platform_support_structure"}};
    require(communityMark("osea:TidalPool", later).caption == "Tidal pool" &&
            communityMark("osea:OffshorePlatformSupportStructure", later).caption == "unknown object",
            "A label too long for the chart leaves an object without one");
    test::OseaBlock block{{}, 7999};
    const auto expected = [](const std::string& type) { return "way/" + type; };
    std::int32_t x = 100000;
    for (const auto& type : classes) {
        const auto mark = communityMark(type, {});
        require(!mark.symbols.empty() || !mark.stroke.empty(), "An extension class has no appearance");
        for (const auto symbol : mark.symbols) {
            require(communitySymbol(symbol) || symbol.starts_with("NOTMRK"), "A mark has no artwork");
        }
        if (type == "osea:Unknown-250") continue; // Only a newer writer can produce it.
        const osea::Point at{x, 501000000};
        auto line = row(expected(type), type, {{"scaleMinimum", 7999U}},
                        {{osea::Path::line, {at, {x + 20000, 501020000}}}});
        line.anchor = at;
        line.ownsSymbol = true;
        block.features.push_back(std::move(line));
        x += 50000;
    }
    auto board = mark("n1/osea:NoticeMark", "osea:NoticeMark", {{"scaleMinimum", 7999U}, {"osea:notice", Json::array({
        Json{{"osea:noticeCategory", "no_anchoring"}, {"osea:noticeFunction", "prohibition"},
             {"osea:noticeImpact", {"upstream", "downstream"}}},
        Json{{"osea:noticeCategory", "speed_limit"}, {"text", "6"}}})}}, {1500000, 501500000});
    auto camera = mark("n2/osea:LiveData", "osea:LiveData", {{"scaleMinimum", 7999U},
        {"osea:liveData", {"webcam"}}}, {1600000, 501500000}, false);
    auto flat = row("w3/osea:IntertidalArea", "osea:IntertidalArea", {{"scaleMinimum", 7999U}},
        {{exterior, {{1700000, 501500000}, {1800000, 501500000}, {1800000, 501600000}, {1700000, 501500000}}}});
    block.features.insert(block.features.end(), {board, camera, flat});
    const auto water = row("water", "UnsurveyedArea", Json::object(), {{exterior,
        {{0, 500000000}, {2500000, 500000000}, {2500000, 502500000}, {0, 502500000}, {0, 500000000}}}});

    const auto file = cache / "b5_0_500000000.osea";
    std::ofstream(file, std::ios::binary) << test::oseaSlice({{{water}}, block}, {0, 50, .25, 50.25}, osea::detailViews);
    ChartDataset dataset;
    dataset.metadata = readOseaRecords(file, [&](const ChartFeature& f) { dataset.features.push_back(f); }, {});
    std::vector<EncPoint> points;
    std::size_t corners{}, segments{};
    EncCellLayout layout;
    EncSceneConsumer consumer;
    consumer.point = [&](EncPoint point) { points.push_back(std::move(point)); };
    consumer.sounding = [](Sounding) {};
    consumer.triangles = [&](std::span<const ChartVertex> batch) { corners += batch.size(); };
    consumer.lines = [&](std::span<const ChartVertex> batch) { segments += batch.size(); };
    read_enc_streamed(file, &layout, nullptr, {}, chartRecords(dataset), cache, consumer);
    fs::remove(file);
    const auto marks = std::ranges::count_if(classes, [](const auto& type) { return !communityMark(type, {}).stroke.empty(); });
    require(corners > 6 && segments + corners >= 2 * static_cast<std::size_t>(marks), "A route or tidal flat has no shape");
    const auto get = [](const EncPoint& point, std::string_view key) -> std::string_view {
        const auto found = std::ranges::find_if(point.attributes, [&](const auto& field) { return field.first == key; });
        return found == point.attributes.end() ? std::string_view{} : std::string_view{found->second};
    };
    const auto instructions = [&](std::string_view text) {
        return std::ranges::count_if(points, [&](const EncPoint& point) {
            return get(point, "SYMINS").find(text) != std::string_view::npos;
        });
    };
    for (const auto& type : classes) {
        const auto mark = communityMark(type, {});
        if (type == "osea:Unknown-250" || mark.symbols.empty()) continue;
        require(std::ranges::any_of(points, [&](const EncPoint& point) {
            return get(point, "ENC_PLACE_CLASS") == type && get(point, "PORTRAYAL_OSEA") == "1";
        }), "An extension object stayed invisible");
    }
    require(instructions("SY(OSN_NO_ANCHOR,0,-2.4") == 1 && instructions("SY(OSN_SPEED,0,2.4") == 1 &&
            instructions("TX('6',") == 1, "Boards of one post do not stand side by side with their value");
    require(instructions("SY(OSM_WEBCAM,0,4.8") == 1, "A camera hides the mark of the structure that carries it");

    const auto pair = parse_chart1_point_instructions("SY(OSN_STOP,0,-2.4,0);SY(OSN_SPEED,0,2.4,1)", false);
    require(pair.size() == 2 && pair[0].offset_x_mm == -2.4F && pair[1].offset_x_mm == 2.4F &&
            pair[1].offset_y_mm == 1, "Lost the offset of a mark");
    for (const auto* text : {"SY(OSN_STOP,0,1)", "SY(OSN_STOP,0,x,0)", "SY(OSN_STOP,0,1,2,3)"}) {
        require(parse_chart1_point_instructions(text, false).empty(), "Accepted a malformed symbol offset");
    }

    // The inspector writes identifiers as words.
    const auto post = std::ranges::find(dataset.features, "n1/osea:NoticeMark", &ChartFeature::sourceId);
    require(post != dataset.features.end(), "Lost the notice mark");
    const auto text = describeRecord(post->attributes, "eng");
    require(readableType(post->type) == "Notice mark" && readableType("LateralBuoy") == "LateralBuoy" &&
            std::ranges::find(text, "notice: category no anchoring, function prohibition, impact upstream, downstream") !=
                text.end() &&
            std::ranges::find(text, "notice: category speed limit, 6") != text.end(), "Notice board text is not readable");
    const std::vector<FeatureAttribute> limits{{"osea:maximumDraught", 2.5}, {"osea:maximumStay", std::string("3 days")},
        {"osea:information.n1/ContactDetails.attributes.telecommunications.telecommunicationIdentifier", std::string("+31")}};
    const auto lines = describeRecord(limits, "eng");
    require(lines.size() == 3 && lines[0] == "maximum draught: 2.5 m" && lines[1] == "maximum stay: 3 days" &&
            lines[2].starts_with("contact details: "), "Extension attributes are not readable");
}

// The portrayal holds the marks of one position together. A lighthouse with
// many sectors has to fit, with every sector on its own bearings.
void testManySectors(const fs::path& cache) {
    constexpr int count = 36;
    Json rhythms = Json::array();
    for (int i = 0; i < count; ++i) {
        rhythms.push_back({{"lightCharacteristic", 2}, {"signalPeriod", 2}, {"lightSector", Json::array({Json{
            {"colour", {i % 2 ? 1 : 3}}, {"valueOfNominalRange", 8},
            {"sectorLimit", {{"sectorLimitOne", {{"sectorBearing", i * 10}}},
                             {"sectorLimitTwo", {{"sectorBearing", (i + 1) * 10}}}}}}})}});
    }
    const test::OseaBlock block{{mark("w1/LightSectored/sectors", "LightSectored",
        {{"scaleMinimum", 7999U}, {"sectorCharacteristics", rhythms}}, {1200000, 501250000})}, 7999};
    const auto water = row("water", "UnsurveyedArea", Json::object(), {{osea::Path::exterior,
        {{0, 500000000}, {2500000, 500000000}, {2500000, 502500000}, {0, 502500000}, {0, 500000000}}}});
    const auto file = cache / "b5_0_500000000.osea";
    std::ofstream(file, std::ios::binary) << test::oseaSlice({{{water}}, block}, {0, 50, .25, 50.25}, osea::detailViews);
    ChartDataset dataset;
    dataset.metadata = readOseaRecords(file, [&](const ChartFeature& f) { dataset.features.push_back(f); }, {});
    const auto directory = cache / "sectors";
    fs::create_directories(directory);
    std::set<std::pair<int, int>> bearings;
    {
        CatalogueMarkSpool spool(directory, {});
        EncCellLayout layout;
        EncSceneConsumer consumer;
        consumer.point = [&](EncPoint point) { spool.append(std::move(point)); };
        consumer.sounding = [](Sounding) {};
        consumer.triangles = consumer.lines = [](std::span<const ChartVertex>) {};
        read_enc_streamed(file, &layout, nullptr, {}, chartRecords(dataset), cache, consumer);
        spool.forEachBatch(22000, [&](EncScene& batch) {
            require(batch.points.empty() || batch.points.size() == count, "The sectors of one light were separated");
            for (const auto& point : batch.points) {
                std::map<std::string, std::string> fields;
                for (const auto& [name, value] : point.attributes) fields.emplace(name, value);
                bearings.emplace(std::stoi(fields.at("sectorLimit.sectorLimitOne")),
                                 std::stoi(fields.at("sectorLimit.sectorLimitTwo")));
            }
        }, {});
    }
    fs::remove_all(directory);
    fs::remove(file);
    std::set<std::pair<int, int>> expected;
    for (int i = 0; i < count; ++i) expected.emplace(i * 10, (i + 1) * 10);
    require(bearings == expected, "A sector of the light is missing or has other bearings");
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 2) return 1;
    auto pattern = (fs::temp_directory_path() / "chart_api-osea-XXXXXX").string();
    if (!chart::platform::mkdtemp(pattern.data())) return 1;
    try {
        chart::platform::initializeRuntime();
        drainageBanks();
        contourLabels();
        caves();
        maritimeLimits();
        communityObjects(pattern);
        testManySectors(pattern);
        run(pattern, argc == 2 ? argv[1] : "");
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        fs::remove_all(pattern);
        return 1;
    }
    fs::remove_all(pattern);
}

