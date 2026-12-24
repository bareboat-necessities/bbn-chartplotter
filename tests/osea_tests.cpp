/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "app/background_loader.hpp"
#include "charts/inventory_store.hpp"
#include "charts/pack_roots.hpp"
#include "platform/files.hpp"
#include <SDL.h>
#include "cache/cache_lock.hpp"
#include "charts/chart_plan.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/charts.hpp"
#include "downloader/osea_catalog.hpp"
#include "downloader/provider_viewport.hpp"
#include "enc/feature_model_gdal.hpp"
#include "enc/osea.hpp"
#include "noaa/noaa_catalog.hpp"
#include "portrayal/osea_density.hpp"
#include "enc/s57_crosswalk.hpp"
#include "portrayal/osea_water.hpp"
#include "portrayal/native_enc/scan.hpp"
#include "portrayal/chart1_instructions.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"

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

namespace {

using namespace chart;
namespace fs = std::filesystem;
using Json = nlohmann::json;

void require(bool success, const char* error) {
    if (!success) throw std::runtime_error(error);
}

void rejects(auto action) {
    try {
        action();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error("Invalid input was accepted");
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

// An island in unsurveyed water, a real shoreline, a buoy and grouped lights.
// Construct the actual on-disk format so this test needs no network or Python codecs.
std::string tile(const std::string& name = "B42", bool mixed = false,
                 unsigned views = osea::detailViews, bool secondIsland = false) {
    const auto empty = Json::array();
    const auto fields = Json::object();
    const Json shore = {2, 500000, 500500000, 500000, 0, 0, 500000, -500000, 0, 0, -500000};
    auto hole = shore;
    hole[0] = 3;
    const Json outer = {2, 0, 500000000, 2500000, 0, 0, 2500000, -2500000, 0, 0, -2500000};
    Json land = {"land", 0, fields, empty, empty, empty, nullptr, false, {shore},
                       {{1, 500000, 500500000, 500000, 0}}};
    Json sea = {"water", 1, fields, empty, empty, empty, nullptr, false, {outer, hole}, empty};
    if (secondIsland) {
        auto island = shore;
        island[1] = 1500000;
        land[8].push_back(island);
        land[9].push_back({1, 1500000, 500500000, 500000, 0});
        island[0] = 3;
        sea[8].push_back(island);
    }
    const Json buoy = {"n42", 2, {{"scaleMinimum", 7999}, {"colour", {4}}, {"categoryOfLateralMark", 2}},
                       {{3, 4}}, empty, empty, {1250000, 501250000}, true, {{0, 1250000, 501250000}}, empty};
    const Json rhythm = {{"lightCharacteristic", 2}, {"signalPeriod", 9}, {"signalGroup", {"3"}}};
    auto sector = rhythm;
    sector["lightSector"] = Json::array({Json{{"colour", {3}}}, Json{{"colour", {4}}}});
    const Json around = {"n43", 5, {{"scaleMinimum", 7999}, {"rhythmOfLight", rhythm}},
                         empty, empty, empty, {1260000, 501250000}, true, {{0, 1260000, 501250000}}, empty};
    const Json sectored = {"n44", 6, {{"scaleMinimum", 7999}, {"sectorCharacteristics", {sector}}},
                           empty, empty, empty, {1270000, 501250000}, true, {{0, 1270000, 501250000}}, empty};
    const Json bottom = {"n45/SeabedArea", 7, {{"scaleMinimum", 7999},
        {"surfaceCharacteristics", {{{"natureOfSurface", 1}}, {{"natureOfSurface", 4}}}},
        {"featureName", Json::array({Json{{"name", "Cala"}}})}}, empty, empty, empty,
        {1280000, 501250000}, false, {{0, 1280000, 501250000}}, empty};
    const Json field = {"n45/MooringArea", 8, {{"scaleMinimum", 7999}, {"categoryOfMooringArea", {1, 2}}},
                        {{3, 9}}, empty, empty, {1280000, 501250000}, true, {{0, 1280000, 501250000}}, empty};
    const Json limit = {"n45/RestrictedArea", 10, {{"scaleMinimum", 7999}, {"restriction", {1}}},
                        empty, empty, empty, {1280000, 501250000}, false, {{0, 1280000, 501250000}}, empty};
    const Json dictionary = {"LandArea", "UnsurveyedArea", "LateralBuoy", "seamark:name", name,
                             "LightAllAround", "LightSectored", "SeabedArea", "MooringArea", "Cala", "RestrictedArea"};
    std::string header = "OSEA", frames;
    const auto put = [&](std::uint32_t value, unsigned width = 4) {
        for (unsigned i = 0; i < width; ++i) header += static_cast<char>(value >> (8 * i));
    };
    const auto bounds = [&] { for (auto n : {0, 500000000, 2500000, 502500000}) put(n); };
    put(6, 2);
    put(views, 2);
    if (views == osea::bandBit(3)) {
        for (auto n : {0, 500000000, 12500000, 512500000}) put(n);
    } else bounds();
    put(2);
    for (unsigned i = 0; i < 2; ++i) {
        const bool thematic = i == 1;
        auto rows = thematic ? Json::array({buoy, around, sectored, bottom, field, limit}) : Json::array({land, sea});
        auto pool = dictionary;
        const auto local = [&](const Json& value) {
            pool.push_back(value);
            return Json::array({0, pool.size() - 1});
        };
        const auto paths = [](const Json& input) {
            std::vector<std::uint8_t> bytes;
            const auto var = [&](std::uint64_t n) {
                while (n >= 128) {
                    bytes.push_back(static_cast<std::uint8_t>(n) | 128);
                    n >>= 7;
                }
                bytes.push_back(static_cast<std::uint8_t>(n));
            };
            var(input.size());
            for (const auto& path : input) {
                var((path.size() / 2) * 4 + path[0].get<unsigned>());
                for (std::size_t i = 1; i < path.size(); ++i) {
                    const auto delta = path[i].get<std::int64_t>();
                    var((delta < 0 ? -delta * 2 - 1 : delta * 2) * (i % 2 ? 2 : 1));
                }
            }
            return Json::binary(std::move(bytes));
        };
        Json core = Json::array(), inspection = Json::array();
        for (auto& row : rows) {
            Json attributes = Json::array(), source = Json::array();
            for (auto& [key, value] : row[2].items()) {
                if (key == "scaleMinimum") continue;
                attributes.push_back(local(key));
                attributes.push_back(value);
            }
            for (const auto& pair : row[3]) {
                source.push_back(Json::array({0, pair[0]}));
                source.push_back(-1 - pair[1].get<int>());
            }
            auto identity = row[0];
            if (row[0] == "n42") {
                identity = Json::array({4 * 42, pool.size()});
                pool.push_back("/LateralBuoy");
                source.push_back(89);
                source.push_back(1);
            }
            core.push_back(Json::array({identity, Json::array({0, row[1]}), attributes, source, row[4],
                                        row[6], row[7], paths(row[8]), paths(row[9])}));
            if (row[0] == "n42") {
                inspection.push_back(Json::array({empty,
                    1704067200}));
            } else inspection.push_back(Json::array({empty, nullptr}));
        }
        const auto raw = Json::to_cbor(Json::array({mixed && thematic ? 4 : 6, pool, core, Json::binary({})}));
        const auto info = Json::to_cbor(Json::array({6, pool, inspection}));
        const auto compress = [](const auto& bytes) {
            std::string frame(ZSTD_compressBound(bytes.size()), 0);
            const auto size = ZSTD_compress(frame.data(), frame.size(), bytes.data(), bytes.size(), 1);
            require(!ZSTD_isError(size), "Cannot compress fixture");
            frame.resize(size);
            return frame;
        };
        auto frame = compress(raw), extra = compress(info);
        put(thematic, 1);
        put(osea::blockViews(views, thematic ? 7999 : 0), 1);
        put(rows.size(), 2);
        put(thematic ? 7999 : 0);
        bounds();
        put(28 + 48 * 2 + frames.size());
        put(frame.size() + extra.size());
        put(raw.size() + info.size());
        put(frame.size());
        put(raw.size());
        put(thematic ? 7999 : 0);
        frames += frame + extra;
    }
    return header + frames;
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
    require(index.filename() == "europe-catalog-v6-shared.json", "Regional catalog needs its own refresh state");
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
        std::ofstream(output, std::ios::binary) << tile("B42", false, osea::detailViews, true);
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
    obsolete[4] = 5;
    for (auto& invalid : {obsolete, tile("B42", true)}) {
        std::ofstream(output, std::ios::binary) << invalid;
        rejects([&] { readOseaRecords(output, [](const auto&) {}, {}); });
        fs::remove(output);
    }
    const std::string base = "https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/";
    const auto packUrl = base + "tiles-europe-v6-n45-e0/" + name;
    const Json asset = {{"bytes", pack.size()}, {"sha256", digest(pack)},
                        {"url", packUrl}, {"band", 4}};
    const Json entry = {{"id", "b4_0_500000000.osea"}, {"pack", name}, {"offset", 0},
                        {"features", {0, 6}}, {"length", data.size()}, {"sha256", digest(data)}, {"bounds", {0, 50, .25, 50.25}},
                        {"display", {-.1, 50, .25, 50.25}}};
    Json catalog = {{"format", 6}, {"schema", 6}, {"coveragePolicy", 3}, {"bands", osea::bandTable()},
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
        sample["assets"][name]["url"] = base + "tiles-australia-v6-s45-e150/" + name;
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
            auto wrongMember = bounded;
            wrongMember["hydrography"][id]["rasterSha256"] = digest("wrong member");
            std::ofstream(au) << wrongMember;
            rejects([&] { readOseaCatalogue(au, {}); });
            ref["bytes"] = (4u << 20) + 1;
            std::ofstream(au) << bounded;
            rejects([&] { readOseaCatalogue(au, {}); });
        }
        {
            // The registered IMAS datum is longer than an unregistered one may be.
            auto imas = sample;
            const std::string id = "au-imas-sydney-shallow",
                datum = "IMAS native composite vertical reference (unspecified)";
            imas["hydrography"][id] = {{"dataset",id},{"datum",datum},{"kind","modeled"},
                {"units","m"},{"navigationSuitable",false},{"processingSha256",digest("fixture")},
                {"sha256","bcfcfbe57c80fb18e6ff190097050d158cabd031d4434f04156cd31147d33a13"}};
            auto& ref = imas["tiles"][0]["depth"];
            ref = {{"bytes",4u << 20},{"sha256",digest("depth")},{"source",id},{"datum",datum}};
            std::ofstream(au) << imas;
            require(readOseaCatalogue(au, {}).size() == 2, "Registered IMAS datum rejected");
            ref["datum"] = imas["hydrography"][id]["datum"] = datum + " ";
            std::ofstream(au) << imas;
            rejects([&] { readOseaCatalogue(au, {}); });
        }
        std::ofstream(au) << sample;
        std::ofstream(jp) << sample;
        rejects([&] { (void)openOseaRegion(OseaRegion::japan, regional, {}, true, {}, nullptr); });
        sample["tiles"][0]["id"] = "b4_1397500000_355000000.osea";
        sample["tiles"][0]["display"] = {139.75, 35.5, 140, 35.75};
        sample["assets"][name]["url"] = base + "tiles-japan-v6-n30-e135/" + name;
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
    require(supportedPackMesh("enc-pages-18") && supportedPackMesh("enc-pages-17") && supportedPackMesh("enc-pages-16") &&
            !supportedPackMesh("enc-pages-15") && supportedPackMeshOrder("18-0f") && supportedPackMeshOrder("17-0f") &&
            supportedPackMeshOrder("16-0f") && !supportedPackMeshOrder("15-0f") && !supportedPackMeshOrder("160-0f"),
            "Installed packs must open current meshes and the compatible previous versions");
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
            companion.replace_extension(".oh6");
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
        auto& layer = sample["tiles"][0]["depth"];
        layer["source"]="PANGAEA.898407";
        layer["datum"]="Normal Null, EGG97, geoid separation 40.17 m";
        std::ofstream(index) << sample;
        const auto sylt = readOseaCatalogue(index,{});
#ifdef OSEA_GERMAN_SOUNDINGS
        require(!sylt.back().osea->depthPath.empty(),"Enabled German sounding source lost");
        fs::create_directories(sylt.back().osea->depthPath.parent_path());
        std::ofstream(sylt.back().osea->depthPath, std::ios::binary) << raw;
        require(sylt.back().version().starts_with("points6-"),"Cached point survey lost its exclusion marker");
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
            require(layered.version() == "hydro6-" + hash, "Depth fingerprint changed");
            require(oseaContextFromVersion(layered.version()).empty(), "Native depth inherited context");
            slice->depthTile = "b3_0_500000000.osea";
            const auto saved = layered.version();
            slice->depthTile.clear();
            require(oseaContextFromVersion(saved) == "b3_0_500000000.osea", "Lost offline model context");
            rejects([&]{ oseaContextFromVersion(layered.version() + "@invalid"); });
            // Interleave a cache commit between extraction and publication,
            // then evict the cached depth while its staged copy is still in use.
            fs::remove(depth);
            const auto plain = extractOseaTile(path, layered, output, {});
            std::ofstream(depth, std::ios::binary) << raw;
            require(plain.version() == digest(data) && layered.version() == "hydro6-" + hash,
                    "Late depth download relabeled a geography-only generation");
            const auto supplemented = extractOseaTile(path, layered, output, {});
            fs::remove(depth);
            require(supplemented.version() == "hydro6-" + hash && layered.version() == digest(data),
                    "Cache eviction relabeled an extracted depth generation");
            std::ofstream(depth, std::ios::binary) << raw;
            // This checksummed fixture contains charted observations. A
            // modeled catalog reference must never promote those to soundings.
            slice->depthSource = "ga-perth-2026";
            rejects([&]{ cacheOseaDepth(layered, true, {}); });
            rejects([&]{ extractOseaTile(path, layered, output, {}); });
            require(!fs::exists(fs::path(output).replace_extension(".oh6")),
                    "Rejected source left a staged companion");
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
                        !fs::exists(fs::path(output).replace_extension(".oh6")),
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
            slice->depthSource = "PANGAEA.898407";
            require(layered.version() == "points6-" + hash, "Lost historical soundings marker");
            slice->depthSource = "PANGAEA.972152";
            require(layered.version() == "grid6-" + hash, "Survey fingerprint changed");
            slice->depthSource = "PANGAEA.972153";
            require(layered.version() == "syltgrid6-" + hash, "Sylt fingerprint changed");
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
                std::ofstream(fs::path(output).replace_extension(".oh6"),std::ios::binary)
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
            const auto sidecar = fs::path(coastal).replace_extension(".oh6");
            std::ofstream(coastal, std::ios::binary) << tile("B42", false, osea::bandBit(3));
            fs::copy_file(fs::path(output).replace_extension(".oh6"), sidecar);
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
        std::ofstream(fs::path(output).replace_extension(".oh6"),std::ios::binary)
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
        require(!fs::exists(fs::path(output).replace_extension(".oh6")), "Stale depth survived geography extraction");
        std::ofstream(depth, std::ios::binary) << std::string(raw.size(), 'x');
        rejects([&]{extractOseaTile(path,views.back(),output,{});});
        require(!fs::exists(fs::path(output).replace_extension(".oh6")), "Corrupt depth staged");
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
                CREATE TABLE active(id,revision);
                CREATE TABLE footprints(id,n);
                CREATE TABLE extent(n,w,e,s,north);
                INSERT INTO active VALUES('osea-europe-north','cold');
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
            setPackRoot(root);
            const auto visible = select();
            setPackRoot({});
            require(visible == std::vector{cell.id()} && select().empty(), "Offline pack lost a cross-edge light");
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
        const auto invalid = tile("B42", false, 56);
        std::ofstream(output, std::ios::binary) << invalid;
        rejects([&] { readOseaRecords(output, [](const auto&) {}, {}); });
        fs::remove(output);
    }
    {
        const auto payload = tile("B42", false, osea::detailViews);
        const auto hash = digest(payload), file = hash + ".pack";
        auto& row = sparse["tiles"][0];
        row["pack"] = file;
        row["sha256"] = hash;
        row["length"] = payload.size();
        sparse["assets"] = {{file, {{"sha256", hash}, {"bytes", payload.size()}, {"band", 4},
                                    {"url", base + "tiles-europe-v6-n45-e0/" + file}}}};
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
    require(cell.downloadUrl() == packUrl && oseaCatalogUrl == base + "tiles-europe-catalog-v6/catalog.json",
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
    const auto westUrl = base + "tiles-europe-v6-n45-w15/" + name;
    west["assets"][name]["url"] = westUrl;
    std::ofstream(index) << west;
    require(readOseaCatalogue(index, {}).front().downloadUrl() == westUrl, "Wrong release west of Greenwich");
    for (const auto& url : {base + "tiles-europe-v6/" + name, base + "tiles-europe-catalog-v6/" + name,
                            packUrl + "?alt",
                            base + "tiles-europe-v6-n45-e0/../" + name, base + "tiles-europe-v6-n45-e0/other.pack"}) {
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
    old["format"] = old["schema"] = 5;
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
            const auto legacy = makePortrayalRecord(row, EncStandard::s101);
            require(group && attributeText(*group) == "3" &&
                    std::string_view(legacy->GetFieldAsString("SIGGRP")) == "3" &&
                    legacy->GetFieldAsDouble("SIGPER") == 9, "Lost light group or period during portrayal");
        } else if (row.type == "SeabedArea" || row.type == "MooringArea" || row.type == "RestrictedArea") {
            const auto record = makePortrayalRecord(row, EncStandard::s101);
            require(featureAttribute(row.sourceAttributes, "osea:anchor"), "Missing co-located mark");
            if (row.type == "SeabedArea") {
                require(featureAttribute(row.attributes, "featureName.name") && record->GetFieldIndex("OBJNAM") < 0 &&
                        std::string_view(record->GetFieldAsString("NATSUR")) == "1,4",
                        "Seabed mixture or single name ownership lost");
            } else if (row.type == "MooringArea") {
                require(std::string_view(record->GetFieldAsString("categoryOfMooringArea")) == "1,2" &&
                        std::string_view(record->GetFieldAsString("OBJNAM")) == "Cala", "Mooring field lost");
            } else {
                require(std::string_view(record->GetFieldAsString("RESTRN")) == "1", "Anchoring ban lost");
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
    const auto record = makePortrayalRecord(helipad, EncStandard::s101);
    require(record && std::string_view(record->GetFieldAsString("CATRUN")) == "2", "Helipad became a runway");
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

} // namespace

int main(int argc, char** argv) {
    if (argc > 2) return 1;
    auto pattern = (fs::temp_directory_path() / "bbn-osea-XXXXXX").string();
    if (!chart::platform::mkdtemp(pattern.data())) return 1;
    try {
        chart::platform::initializeRuntime();
        drainageBanks();
        contourLabels();
        caves();
        maritimeLimits();
        run(pattern, argc == 2 ? argv[1] : "");
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        fs::remove_all(pattern);
        return 1;
    }
    fs::remove_all(pattern);
}
