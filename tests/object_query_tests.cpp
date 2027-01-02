/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

// Finds objects by class, distance and name, in one store or many.
#include "cache/cache_paths.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/feature_store.hpp"
#include "charts/inventory_store.hpp"
#include "sqlite/sqlite.hpp"

#include <chart_api/chart/chartplotter.hpp>
#include <ogr_geometry.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>

namespace {

using namespace chart;
namespace api = chart_api::chart;

void require(bool condition, std::string_view reason) {
    if (!condition) throw std::runtime_error(std::string(reason));
}

template<class T> T value(api::Result<T> result, std::string_view what) {
    if (!result) throw std::runtime_error(std::string(what) + ": " + result.error().message);
    return std::move(result).value();
}

ChartFeature feature(std::string id, std::string type, std::string name, const OGRGeometry& geometry,
                     std::vector<FeatureAttribute> attributes = {}) {
    ChartFeature feature;
    feature.sourceId = std::move(id);
    feature.type = std::move(type);
    feature.sourceType = feature.type;
    if (!name.empty()) feature.attributes.emplace_back("featureName.name", std::move(name));
    std::ranges::move(attributes, std::back_inserter(feature.attributes));
    feature.geometry.resize(geometry.WkbSize());
    require(geometry.exportToWkb(wkbNDR, feature.geometry.data(), wkbVariantIso) == OGRERR_NONE, "Cannot construct a test feature");
    OGREnvelope bounds;
    geometry.getEnvelope(&bounds);
    feature.bounds = FeatureBounds{bounds.MinX, bounds.MinY, bounds.MaxX, bounds.MaxY};
    return feature;
}

OGRPolygon rectangle(double west, double south, double east, double north) {
    OGRLinearRing ring;
    for (const auto& [x, y] : {std::pair{west, south}, {west, north}, {east, north}, {east, south}}) ring.addPoint(x, y);
    ring.closeRings();
    OGRPolygon polygon;
    polygon.addRing(&ring);
    return polygon;
}

ChartDataset cell(std::string name, int scale, std::vector<ChartFeature> features) {
    ChartDataset cell;
    cell.metadata.cell = std::move(name);
    cell.metadata.compilationScale = scale;
    cell.metadata.depthUnits = cell.metadata.elevationUnits = "m";
    cell.features = std::move(features);
    return cell;
}

const FeatureAttribute marina{"categoryOfHarbourFacility", std::vector<std::string>{"5"}};
const FeatureAttribute ferry{"categoryOfHarbourFacility", std::vector<std::string>{"3"}};

// A coast with a marina in every cell, a little further north each time.
void writeCoast(FeatureStore& store) {
    for (int i = 0; i < 9; ++i) {
        const auto number = std::to_string(i);
        const double y = i * .02; // 1.2 NM apart.
        const OGRPoint berth(0, y), quay(.001, y), buoy(.01, y);
        store.replace("coast", number, "1", cell("C" + number, 12000, {
            feature("m" + number, "HarbourFacility", "Marina " + number, berth, {marina}),
            feature("f" + number, "HarbourFacility", "Ferry " + number, quay, {ferry}),
            feature("b" + number, "LateralBuoy", "", buoy)}));
    }
    const OGRPoint castle(.3, .3), rock(-.1, 0), town(1, 1), road(.002, 0), old(.05, .05);
    store.replace("coast", "names", "1", cell("NAMES", 12000, {
        feature("light", "Landmark", "Castle Point Light", castle),
        feature("rock", "UnderwaterAwashRock", "The Old Castle", rock),
        feature("town", "BuiltUpArea", "Castle", town),
        feature("road", "Road", "Castle Road", road),
        feature("malmo", "BuiltUpArea", "Malm\u00f6", town),
        feature("pier", "ShorelineConstruction", "Main Pier", old, {{"featureName.name[1]", std::string("Schlossbr\u00fccke")}}),
        feature("mole", "ShorelineConstruction", "Old Mole", old, {{"featureName.name[1]", std::string("Harbour Island")},
                                                                   {"featureName.name[2]", std::string("\u00c5s Rock")}})}));
}

std::vector<std::string> names(const ObjectMatches& found) {
    std::vector<std::string> list;
    for (const auto& match : found.list) list.push_back(match.feature.name);
    return list;
}

void testNearest(const FeatureStore& store) {
    ObjectSearch search{.name = {}, .kinds = {{"HarbourFacility", "categoryOfHarbourFacility", {"5"}}},
                        .longitude = 0, .latitude = .081, .radiusMetres = {}, .limit = 4};
    auto found = store.objects(search);
    require(names(found) == std::vector<std::string>{"Marina 4", "Marina 5", "Marina 3", "Marina 6"}, "Wrong order of the closest marinas");
    require(found.more, "The limit left something out");
    const auto& first = found.list[0];
    require(std::abs(first.distanceMetres - 110.6) < 1 && first.bearing && std::abs(*first.bearing - 180) < .1, "Wrong way to a marina");
    require(first.compilationScale == 12000 && first.latitude > .0799 && first.latitude < .0801, "Lost position or scale");

    search.limit = 100;
    found = store.objects(search);
    require(found.list.size() == 9 && !found.more, "A nearest search has to go on until everything is found");
    // The ferries are of the same class, but nobody asked for them.
    search.limit = 9;
    require(!store.objects(search).more, "Nothing is left out if the last one just fits");
    search.limit = 8;
    found = store.objects(search);
    require(found.list.size() == 8 && found.more, "One is left out");
    search.radiusMetres = 3000;
    require(names(store.objects(search)) == std::vector<std::string>{"Marina 4", "Marina 5", "Marina 3"}, "The radius does not hold");
    search.kinds = {{"LateralBuoy", {}, {}}, {"HarbourFacility", "categoryOfHarbourFacility", {"3"}}};
    require(store.objects(search).list.size() == 6, "Several classes do not add up");

    std::stop_source stop;
    stop.request_stop();
    bool stopped = false;
    try {
        (void)store.objects(search, stop.get_token());
    } catch (const std::exception&) {
        stopped = true;
    }
    require(stopped, "A cancelled search went on");
}

void testNames(const FeatureStore& store) {
    const auto find = [&](std::string name) {
        return store.objects({.name = std::move(name), .kinds = {}, .longitude = 0, .latitude = 0, .radiusMetres = {}, .limit = 20});
    };
    // The whole name goes first, then the closest, and streets go last.
    require(names(find("castle")) == std::vector<std::string>{"Castle", "The Old Castle", "Castle Point Light", "Castle Road"},
            "Wrong order of names");
    require(names(find("CAST lig")) == std::vector<std::string>{"Castle Point Light"}, "Beginnings of words do not match");
    for (const auto* text : {"cas-poi", "CASTLE/point", "castle, (light)"})
        require(names(find(text)) == std::vector<std::string>{"Castle Point Light"}, "Punctuation separates words");
    require(names(find("malmo")) == std::vector<std::string>{"Malm\u00f6"}, "Accents must not matter");
    require(find("astle").list.empty(), "The middle of a word is no match");
    require(find("\"* ( AND NEAR").list.empty(), "Punctuation is not a query");
    const auto other = find("schloss");
    require(other.list.size() == 1 && other.list[0].feature.name == "Main Pier" &&
            other.list[0].otherName == "Schlossbr\u00fccke", "Lost the name in another language");
    require(find("harbour rock").list.empty(), "The words are in two different names");
    const auto accent = find("as roc");
    require(accent.list.size() == 1 && accent.list[0].otherName == "\u00c5s Rock", "Shows a name without the words");
    const auto kind = store.objects({.name = "castle", .kinds = {{"Landmark", {}, {}}}, .longitude = 0, .latitude = 0, .radiusMetres = {}, .limit = 20});
    require(names(kind) == std::vector<std::string>{"Castle Point Light"}, "Name and class do not combine");
}

void testAreas(const std::filesystem::path& path) {
    FeatureStore store(path);
    store.replace("a", "1", "1", cell("AREA", 20000, {
        feature("around", "AnchorageArea", "Inside", rectangle(-.01, -.01, .01, .01)),
        feature("east", "AnchorageArea", "East", rectangle(.02, -.05, .05, .05)),
        feature("line", "AnchorageArea", "Dateline", rectangle(179.95, 60, 179.99, 60.1))}));
    ObjectSearch search{.name = {}, .kinds = {{"AnchorageArea", {}, {}}}, .longitude = 0, .latitude = 0, .radiusMetres = {}, .limit = 10};
    const auto found = store.objects(search);
    require(names(found) == std::vector<std::string>{"Inside", "East", "Dateline"}, "Wrong order of areas");
    require(found.list[0].distanceMetres == 0 && !found.list[0].bearing, "The origin is inside the area");
    require(std::abs(found.list[1].distanceMetres - 2226) < 5 && std::abs(*found.list[1].bearing - 90) < .5,
            "An area is as far away as its nearest part");
    search.longitude = -179.99;
    search.latitude = 60.05;
    search.radiusMetres = 3000;
    require(names(store.objects(search)) == std::vector<std::string>{"Dateline"}, "The date line hides an object");
}

// Neighbouring charts and charts of other scales repeat what they show.
void testRepeats(const std::filesystem::path& path) {
    FeatureStore store(path, FeatureStore::Mode::readWrite, {.shards = 4});
    const FeatureAttribute high{"verticalClearanceFixed.verticalClearanceValue", 9.}, low{"verticalClearanceFixed.verticalClearanceValue", 4.};
    store.replace("r", "fine", "1", cell("FINE", 12000, {
        feature("town", "BuiltUpArea", "Harbortown", OGRPoint(.01, 0)),
        feature("buoy", "LateralBuoy", "3", OGRPoint(0, .01)),
        feature("other", "LateralBuoy", "3", OGRPoint(0, .012)),
        feature("water", "SeaAreaNamedWaterArea", "Long Reach", rectangle(.1, .1, .12, .12)),
        feature("anchorage", "AnchorageArea", "Long Reach", rectangle(.1, .1, .12, .12)),
        feature("west", "Bridge", "Twin Bridge", rectangle(.2, 0, .201, .001), {high}),
        feature("east", "Bridge", "Twin Bridge", rectangle(.202, 0, .203, .001), {low})}));
    store.replace("r", "coarse", "1", cell("COARSE", 350000, {
        feature("town", "BuiltUpArea", "Harbortown", OGRPoint(.03, .01)),
        feature("buoy", "LateralBuoy", "", OGRPoint(.001, .01)),
        feature("bank", "LandRegion", "The Graves", rectangle(.49, .03, .51, .05)),
        feature("city", "BuiltUpArea", "Newport", OGRPoint(.8, 0)),
        feature("island", "LandArea", "Newport", rectangle(.75, -.1, .85, .1))}));
    store.replace("r", "middle", "1", cell("MIDDLE", 40000, {
        feature("bank", "LandArea", "The Graves", OGRPoint(.5, 0)),
        feature("city", "BuiltUpArea", "Newport", rectangle(.795, -.02, .805, -.01)),
        feature("far", "LandArea", "The Graves", OGRPoint(1.5, 0))}));
    const auto find = [&](std::string type) {
        return uniqueObjects(store.objects({.name = {}, .kinds = {{std::move(type), {}, {}}}, .longitude = 0, .latitude = 0, .radiusMetres = {}, .limit = 50}), 50).list;
    };
    const auto town = find("BuiltUpArea");
    require(town.size() == 2 && town[0].feature.cell == "FINE" && std::abs(town[0].distanceMetres - 1113) < 2, "The detailed chart knows best");
    require(find("LateralBuoy").size() == 2, "Two buoys with one number are not the same, but two charts of one are");
    const auto bridge = find("Bridge");
    require(bridge.size() == 1 && attributeText(*featureAttribute(bridge[0].attributes, low.code)) == "4", "The lowest span of a bridge counts");
    const auto reach = uniqueObjects(store.objects({.name = "long reach", .kinds = {}, .longitude = 0, .latitude = 0, .radiusMetres = {}, .limit = 50}), 50).list;
    require(reach.size() == 1 && reach[0].feature.type == "AnchorageArea", "The name of the water repeats the anchorage");
    const auto graves = uniqueObjects(store.objects({.name = "graves", .kinds = {}, .longitude = .5, .latitude = .02, .radiusMetres = {}, .limit = 50}), 50).list;
    require(graves.size() == 2 && graves[0].feature.cell == "MIDDLE" && std::abs(graves[0].latitude) < 1e-6,
            "A small-scale chart may write a name miles away, but not on another coast");
    const auto city = uniqueObjects(store.objects({.name = "newport", .kinds = {}, .longitude = .76, .latitude = 0, .radiusMetres = {}, .limit = 50}), 50).list;
    require(city.size() == 1 && city[0].feature.type == "BuiltUpArea" && city[0].feature.cell == "MIDDLE" &&
            city[0].distanceMetres > 3900, "A town is not as near as the island with its name");
    require(uniqueObjects(store.objects({.name = {}, .kinds = {{"LateralBuoy", {}, {}}}, .longitude = 0, .latitude = 0, .radiusMetres = {}, .limit = 50}), 1).more,
            "Lost that there is more");
}

// What one chart shows twice is there twice.
void testNeighbors(const std::filesystem::path& path) {
    FeatureStore store(path);
    const auto rock = [](std::string id, double x) { return feature(std::move(id), "UnderwaterAwashRock", "", OGRPoint(x, 0)); };
    store.replace("n", "fine", "1", cell("FINE", 12000, {rock("a", 0), rock("b", .0003),
        feature("white", "LightSectored", "", OGRPoint(0, .1)), feature("red", "LightAllAround", "", OGRPoint(0, .1)),
        feature("rear", "LightAllAround", "", OGRPoint(0, .1002)),
        feature("west", "Obstruction", "", rectangle(.2, 0, .2002, .0002)), feature("east", "Obstruction", "", rectangle(.2003, 0, .2005, .0002))}));
    store.replace("n", "coarse", "1", cell("COARSE", 40000, {rock("a", .0001), rock("b", .0004)}));
    const auto count = [&](std::vector<FeatureKind> kinds) {
        return uniqueObjects(store.objects({.name = {}, .kinds = std::move(kinds), .longitude = -.01, .latitude = 0, .radiusMetres = {}, .limit = 50}), 50).list.size();
    };
    require(count({{"UnderwaterAwashRock", {}, {}}}) == 2, "Lost one of two rocks");
    require(count({{"Obstruction", {}, {}}}) == 2, "Lost one of two obstructions");
    require(count({{"LightAllAround", {}, {}}, {"LightSectored", {}, {}}}) == 2, "The parts of a light are one, but its neighbor is another");
}

// Charts say in which unit they measure.
// A search may run on a new thread each time. Nothing may outlive its thread.
void testThreads(const FeatureStore& store) {
    for (int i = 0; i < 30; ++i) {
        std::size_t count{};
        std::jthread([&] { count = store.objects({.name = "castle", .kinds = {}, .longitude = 0, .latitude = 0, .radiusMetres = {}, .limit = 5}).list.size(); }).join();
        require(count > 0, "A search on a new thread found nothing");
    }
}

void testUnits(const std::filesystem::path& path) {
    FeatureStore store(path, FeatureStore::Mode::readWrite, {.shards = 4});
    const auto clear = [](double height) { return FeatureAttribute{"verticalClearanceFixed.verticalClearanceValue", height}; };
    const auto write = [&](std::string name, std::string units, double height) {
        auto chart = cell(name, name == "FEET" ? 12000 : 40000, {
            feature("bridge", "Bridge", "Ferry Bridge", rectangle(0, 0, .001, .001), {clear(height), {"verticalClearanceOpen.verticalClearanceValue", 1.}}),
            feature("wreck", "Wreck", name, OGRPoint(1, 1), {{"valueOfSounding", std::int64_t{10}}, {"height", 10.}})});
        chart.metadata.depthUnits = chart.metadata.elevationUnits = std::move(units);
        store.replace("u", name, "1", chart);
    };
    const auto find = [&](std::string type) {
        return uniqueObjects(store.objects({.name = {}, .kinds = {{std::move(type), {}, {}}}, .longitude = 0, .latitude = 0, .radiusMetres = {}, .limit = 9}), 9).list;
    };
    const auto near = [](std::optional<double> metres, double expected) { return metres && std::abs(*metres - expected) < 1e-9; };
    write("PLAIN", "", 1);
    require(find("Bridge").size() == 1 && !find("Bridge")[0].clearanceMetres && !find("Wreck")[0].depthMetres, "Guessed a unit");
    write("METRES", "m", 9);
    require(near(find("Bridge")[0].clearanceMetres, 9), "Lost a clearance in metres");
    write("FEET", "ft", 20);
    const auto bridge = find("Bridge");
    require(bridge.size() == 1 && near(bridge[0].clearanceMetres, 6.096) &&
            attributeText(*featureAttribute(bridge[0].attributes, clear(0).code)) == "20", "Twenty feet are less than nine metres");
    for (const auto& wreck : find("Wreck"))
        if (wreck.feature.name == "FEET") require(near(wreck.depthMetres, 3.048) && near(wreck.heightMetres, 3.048), "Took feet for metres");
}

// A store that has more may hide something nearer than what others found.
void testMerge() {
    const auto matches = [](std::vector<double> metres, bool more) {
        ObjectMatches found{{}, more};
        for (const auto distance : metres) found.list.emplace_back().distanceMetres = distance;
        return found;
    };
    const std::vector<std::optional<ObjectMatches>> parts{matches({1, 3}, true), std::nullopt, matches({2, 4, 9}, false)};
    const auto merged = mergeObjects(parts);
    require(merged.more && merged.list.size() == 3 && std::ranges::none_of(merged.list, [](const auto& match) { return match.distanceMetres > 3; }),
            "Went beyond what a store has answered");
}

// An installed pack has its own inventory, which says what is active.
void writePack(const std::filesystem::path& root, unsigned shards, const ChartDataset& cell) {
    const auto source = root / "noaa" / (cell.metadata.cell + ".zip");
    std::filesystem::create_directories(source.parent_path());
    std::ofstream(source) << "chart";
    InventoryRevision revision;
    revision.identity = revision.cell.cell = cell.metadata.cell;
    revision.cell.provider = ChartProvider::noaa;
    revision.cell.source = source;
    revision.cell.fingerprint.assign(64, 'e');
    revision.status = InventoryStatus::prepared;
    revision.generationManifest = "dataset-generations/one.manifest";
    InventoryStore inventory(root / "chart-inventory.sqlite");
    FeatureStore writer(root / "features.sqlite", FeatureStore::Mode::readWrite,
                        {.inventory = root / "chart-inventory.sqlite", .shards = shards});
    writer.stage({datasetSourceRecord(root, portablePathText(source)), {}, revision.cell.fingerprint}, cell);
    require(inventory.activateGeneration(revision, 0), "Cannot install a test pack");
}

// The engine asks its own database and every installed pack.
void testPacks(const std::filesystem::path& path) {
    const auto packs = path / "packs";
    std::filesystem::create_directories(packs);
    {
        const auto registry = sqlite::open((packs / "registry.sqlite").string().c_str(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        sqlite::execute(registry.get(), R"(
            CREATE TABLE active(id TEXT PRIMARY KEY,revision TEXT,manifest TEXT);
            CREATE TABLE footprints(n INTEGER PRIMARY KEY,id TEXT);
            CREATE VIRTUAL TABLE extent USING rtree(n,w,e,s,north);
            INSERT INTO active VALUES('noaa-west','v1','{"version":5}'),('noaa-east','v1','{"version":5}'),
                ('brazil-raster','v1','{"version":5}');
        )");
    }
    // Scanned sheets have no objects to find. The search is complete without them.
    std::filesystem::create_directories(packs / "brazil-raster" / "v1");
    const auto light = [](std::string id, std::string name, double x) {
        return feature(std::move(id), "LightAllAround", std::move(name), OGRPoint(x, 0),
                       {{"rhythmOfLight.lightCharacteristic", std::int64_t(2)}, {"colour", std::vector<std::string>{"3"}},
                        {"rhythmOfLight.signalPeriod", 4.}});
    };
    for (const auto& [name, x, shards] : {std::tuple{"west", -.05, 4U}, {"east", .03, 1U}}) {
        const auto root = packs / (std::string("noaa-") + name) / "v1";
        std::filesystem::create_directories(root);
        writePack(root, shards, cell(name, 12000, {light("own", std::string(name) + " light", x), light("both", "Shared light", 0)}));
    }
    api::EngineOptions options;
    options.network.offline = true;
    options.storage.cacheDirectory = path;
    const auto open = [&] {
        auto engine = value(api::Engine::create(options), "Engine");
        engine->start().value();
        return engine;
    };
    const auto light5 = api::ObjectRequest{.name = {}, .kinds = {{"LightAllAround", {}, {}}}, .near = {0, -.06}, .radiusMeters = {}, .limit = 5};
    {
        const auto engine = open();
        const auto found = value(engine->queries().findObjects(light5), "Search");
        require(found.objects.size() == 3 && !found.more && !found.incomplete, "Packs alone have to do");
        for (const auto& object : found.objects) {
            const auto detail = value(engine->queries().feature(object.feature.id), "Inspect pack match");
            require(detail.chart.cell == object.feature.cell && !detail.geometryWkb.empty(), "Wrong search origin");
        }
        require(found.objects[0].feature.name == "west light" && found.objects[1].feature.name == "Shared light" &&
                found.objects[2].feature.name == "east light", "The packs are not in one order");
        require(found.objects[0].light == "Fl R 4s" && found.objects[0].scale == 12000 &&
                std::abs(found.objects[0].position.longitude + .05) < 1e-6 && std::abs(*found.objects[0].bearingTrue - 90) < .1,
                "Lost the facts of a light");
    }
    {
        FeatureStore writer(path / "features.sqlite", FeatureStore::Mode::readWrite, {.shards = 4});
        writer.replace("local", "1", "1", cell("LOCAL", 12000, {light("own", "local light", -.06)}));
    }
    const auto engine = open();
    const auto& queries = engine->queries();
    auto found = value(queries.findObjects(light5), "Search");
    require(found.objects.size() == 4 && found.objects[0].feature.name == "local light" && found.objects[0].distanceMeters < 1,
            "The own database counts too");
    auto lights = light5;
    lights.kinds = api::objectKinds(api::ObjectCategory::lights);
    auto task = value(engine->queries().findObjectsAsync(lights), "Submit light search");
    lights.kinds.clear();
    task.operation.wait().value();
    const auto answer = value(task.result(), "Read light search");
    require(answer->objects.size() == found.objects.size() && !answer->incomplete, "Async category search");
    const auto fuel = api::objectKinds(api::ObjectCategory::fuel);
    require(fuel.size() == 2 && fuel.front().attribute == "categoryOfSmallCraftFacility" &&
            fuel.front().values == std::vector<std::string>{"13"} && fuel.back().objectClass == "osea:FuelLocation",
            "Fuel must cover charted facilities and community data");
    auto one = light5;
    one.limit = 1;
    require(value(queries.findObjects(one), "Search").more, "Lost that there is more");
    one = light5;
    one.name = "shar li";
    require(value(queries.findObjects(one), "Search").objects.size() == 1, "Cannot find a name in the packs");

    const auto fails = [&](api::ObjectRequest request, api::ErrorCode code, std::stop_token stop = {}) {
        const auto result = queries.findObjects(request, stop);
        return !result && result.error().code == code;
    };
    auto bad = light5;
    bad.limit = 0;
    require(fails(bad, api::ErrorCode::invalidArgument), "Accepted no results");
    bad = light5;
    bad.kinds.clear();
    require(fails(bad, api::ErrorCode::invalidArgument), "Accepted no question");
    bad = light5;
    bad.radiusMeters = -1;
    require(fails(bad, api::ErrorCode::invalidArgument), "Accepted a negative radius");
    bad.radiusMeters = std::numeric_limits<double>::infinity();
    require(fails(bad, api::ErrorCode::invalidArgument), "Accepted an infinite radius");
    std::stop_source stop;
    stop.request_stop();
    require(fails(light5, api::ErrorCode::cancelled, stop.get_token()), "A cancelled search has an answer");

    // One damaged pack must not hide the others.
    std::filesystem::resize_file(packs / "noaa-east" / "v1" / "features.sqlite", 100);
    found = value(open()->queries().findObjects(light5), "Search");
    require(found.incomplete && found.objects.size() == 3, "A damaged pack hides the rest");

    options.storage.cacheDirectory = path / "empty";
    const auto none = open()->queries().findObjects(light5);
    require(!none && none.error().code == api::ErrorCode::unavailable, "No charts are not the same as no lights");

    // Many charts of one light must not hide the next one.
    options.storage.cacheDirectory = path / "many";
    std::filesystem::create_directories(path / "many" / "packs");
    {
        FeatureStore writer(path / "many" / "features.sqlite", FeatureStore::Mode::readWrite, {.shards = 4});
        for (int i = 0; i < 40; ++i) {
            auto s57 = light("own", "Everywhere", 0);
            // As the import leaves a light in feet with a group.
            s57.sourceAttributes = {{"SIGGRP", std::string("(2)")}};
            s57.attributes.emplace_back("height", 50.);
            auto chart = cell("N" + std::to_string(i), 12000 + i, {std::move(s57)});
            if (!i) chart.features.push_back(light("next", "Next", .1));
            chart.metadata.elevationUnits = "ft";
            writer.replace("many", std::to_string(i), "1", chart);
        }
    }
    auto two = light5;
    two.limit = 2;
    found = value(open()->queries().findObjects(two), "Search");
    require(found.objects.size() == 2 && found.objects[1].feature.name == "Next" && !found.more, "Copies of one light hide the next one");
    require(found.objects[0].light == "Fl(2)R 4s 15.2m", "Wrong light: " + found.objects[0].light);
}

// What people read about an object, from the codes of an S-57 chart in feet.
void testWords(const std::filesystem::path& path, bool inland) {
    std::filesystem::create_directories(path / "packs");
    {
        auto buoy = feature("buoy", "LateralBuoy", "", OGRPoint(0, 0),
                            {{"buoyShape", std::string("2")}, {"colour", std::vector<std::string>{"4"}},
                             {"categoryOfLateralMark", std::string("1")}});
        buoy.sourceType = "BOYLAT";
        buoy.sourceAttributes = {{"OBJNAM", std::string("Harbor Buoy 7")}, {"BOYSHP", std::string("2")}};
        auto light = feature("light", "LightAllAround", "Pier light", OGRPoint(.001, 0),
                             {{"rhythmOfLight.lightCharacteristic", std::string("2")}, {"colour", std::vector<std::string>{"3"}},
                              {"rhythmOfLight.signalPeriod", 4.}, {"height", 50.}});
        light.sourceAttributes = {{"SIGGRP", std::string("(2)")}};
        auto chart = cell("WORDS", 12000,
                          {buoy, light,
                           feature("rock", "UnderwaterAwashRock", "Old rock", OGRPoint(.002, 0),
                                   {{"valueOfSounding", 6.}, {"qualityOfVerticalMeasurement", std::string("6")}}),
                           feature("area", "DepthArea", "Basin", rectangle(-.1, -.1, .1, .1),
                                   {{"depthRangeMinimumValue", 18.}, {"depthRangeMaximumValue", 30.}}),
                           feature("bridge", "SpanFixed", "Old bridge", OGRPoint(.003, 0),
                                   {{"verticalClearanceFixed.verticalClearanceValue", 65.}})});
        chart.metadata.depthUnits = chart.metadata.elevationUnits = "ft";
        chart.metadata.depthDatum = "12";
        chart.metadata.elevationDatum = "16";
        if (inland) chart.metadata.sourceAttributes.emplace_back("DSID_PRSP", std::int64_t{10});
        FeatureStore writer(path / "features.sqlite", FeatureStore::Mode::readWrite, {.shards = 1});
        writer.replace("test", "words", "1", chart);
    }
    api::EngineOptions options;
    options.network.offline = true;
    options.storage.cacheDirectory = path;
    options.storage.packDirectory = path / "packs";
    const auto engine = value(api::Engine::create(options), "Engine");
    const auto read = [&](std::string type) {
        const api::ObjectRequest request{.name = {}, .kinds = {{type, {}, {}}}, .near = {0, 0}, .radiusMeters = {}, .limit = 1};
        const auto found = value(engine->queries().findObjects(request), type);
        require(found.objects.size() == 1, "Cannot find " + type);
        return value(engine->queries().feature(found.objects[0].feature.id), type);
    };
    const auto buoy = read("LateralBuoy");
    require(buoy.name == "Harbor Buoy 7" && buoy.light.empty() && buoy.depths.empty(), "Wrong name: " + buoy.name);
    for (const auto* words : {"buoy shape: Can", "colour: Green", "category of lateral mark: Port-Hand Lateral Mark"})
        require(buoy.description.find(words) != std::string::npos, "Not in words: " + buoy.description);
    const auto light = read("LightAllAround");
    require(light.name == "Pier light" && light.light == "Fl(2)R 4s 15.2m", "Wrong light: " + light.light);

    const auto rock = read("UnderwaterAwashRock").depths;
    require(rock.size() == 1 && rock[0].kind == api::DepthKind::leastDepth && rock[0].value == 6. &&
                rock[0].units == "ft" && rock[0].datum == "12", "Wrong least depth");
    const auto area = read("DepthArea").depths;
    require(area.size() == 1 && area[0].kind == api::DepthKind::area && area[0].value == 18. &&
                area[0].upperValue == 30. && area[0].units == "ft", "Wrong depth area");
    const auto bridge = read("SpanFixed").depths;
    require(bridge.size() == 1 && bridge[0].kind == api::DepthKind::verticalClearance && bridge[0].value == 65. &&
                bridge[0].datum == (inland ? "" : "16"), "Wrong clearance");
}

} // namespace

int main() {
    auto directory = (std::filesystem::temp_directory_path() / "object-queries-XXXXXX").string();
    if (!mkdtemp(directory.data())) return 1;
    int code = 0;
    try {
        const std::filesystem::path root(directory);
        for (const unsigned shards : {1U, 4U}) {
            FeatureStore store(root / (std::to_string(shards) + ".sqlite"), FeatureStore::Mode::readWrite, {.shards = shards});
            writeCoast(store);
            testNearest(store);
            testNames(store);
            testThreads(store);
        }
        testAreas(root / "areas.sqlite");
        testRepeats(root / "repeats.sqlite");
        testNeighbors(root / "neighbors.sqlite");
        testUnits(root / "units.sqlite");
        testMerge();
        testPacks(root / "engine");
        testWords(root / "words", false);
        testWords(root / "inland-words", true);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        code = 1;
    }
    std::filesystem::remove_all(directory);
    return code;
}
