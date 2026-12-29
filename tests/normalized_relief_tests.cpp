/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/dataset_generation.hpp"
#include "charts/feature_store.hpp"
#include "terrain/chart_surface.hpp"
#include "terrain/lake_outlines.hpp"
#include "terrain/packed_depth.hpp"
#include "sqlite/sqlite.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "charts/inventory_store.hpp"
#include "charts/pack_roots.hpp"
#include "terrain/terrain.hpp"
#include "terrain/terrain_store.hpp"
#include "cache/cache_file.hpp"

#include <gdal_priv.h>
#include <ogrsf_frmts.h>

#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

using namespace chart;
namespace fs = std::filesystem;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class Workspace {
public:
    Workspace() {
        auto name = (fs::temp_directory_path() / "normalized-relief-XXXXXX").string();
        if (!mkdtemp(name.data())) throw std::runtime_error("Cannot create normalized relief test workspace");
        path = name;
    }
    ~Workspace() { std::error_code ignored; fs::remove_all(path, ignored); }
    fs::path path;
};

ChartFeature feature(std::string type, std::string id, const char* wkt, std::vector<FeatureAttribute> attributes = {}) {
    OGRGeometry* raw{};
    require(OGRGeometryFactory::createFromWkt(wkt, nullptr, &raw) == OGRERR_NONE, "bad fixture WKT");
    const OGRGeometryUniquePtr shape(raw);
    ChartFeature feature;
    feature.type = type;
    feature.sourceType = std::move(type);
    feature.sourceId = std::move(id);
    feature.attributes = attributes;
    feature.sourceAttributes = std::move(attributes);
    OGREnvelope bounds;
    shape->getEnvelope(&bounds);
    feature.bounds = FeatureBounds{bounds.MinX, bounds.MinY, bounds.MaxX, bounds.MaxY};
    feature.geometry.resize(shape->WkbSize());
    require(shape->exportToWkb(wkbNDR, feature.geometry.data(), wkbVariantIso) == OGRERR_NONE, "bad fixture WKB");
    return feature;
}

void testLakeOutlines() {
    const auto sample = [](double lon, double lat, int z, int elevation) {
        const auto p = toProjected({lon,lat});
        const double x = (.5 + p.x/worldWidth)*(1<<z), y = (.5 - p.y/worldWidth)*(1<<z);
        auto tile = std::make_shared<HeightTile>();
        tile->id = {z, static_cast<int>(x), static_cast<int>(y)};
        tile->elevations.fill(elevation);
        tile->classification.fill(TerrainSurface::land);
        tile->provenance.source = "GEBCO";
        return std::pair{tile, HeightTile::sampleIndex(std::lround((x-tile->id.x)*HeightTile::intervals),
                                                       std::lround((y-tile->id.y)*HeightTile::intervals))};
    };
    for (int z : {6,7,8,9,10,11,12,14,18}) {
        const auto [tile,i] = sample(-87.1,43.2,z,96);
        const auto wet = applyLakeOutlines(tile);
        require(wet->classification[i] == TerrainSurface::water && wet->reliefElevation(i) == -80 &&
                wet->displayElevation(i) == 96 && tile->classification[i] == TerrainSurface::land,
                "Lake Michigan lost its reference across an overview or detail transition");
    }
    const auto [overlap,o] = sample(-83.7146,43.6131,18,150);
    require(lakeOverlayPossible(overlap->id) && applyLakeOutlines(overlap)->shorePlane(o) == 176,
            "An overlapping outline erased the Lake Huron reference");
    LakeConstraints drying{};
    drying[o] = LakeConstraint::blocked;
    auto coarse = sample(-87.1,43.2,10,96);
    drying[coarse.second] = LakeConstraint::blocked;
    require(applyChartDepths({},coarse.first,{},nullptr,&drying)->classification[coarse.second] == TerrainSurface::land,
            "The installed terrain path discarded an active drying constraint");
    const auto [alaska,a] = sample(-158.90625,60.24,3,30);
    require(applyLakeOutlines(alaska)->classification[a] == TerrainSurface::water,
            "The western halo of column zero wrapped across the date line");
    const auto bank = sample(-87.60,41.90,10,178).first;
    const auto shore = applyLakeOutlines(bank);
    bool crossing{};
    for (int y=0;y<HeightTile::intervals;++y) for (int x=0;x<HeightTile::intervals;++x) {
        const auto j = HeightTile::sampleIndex(x,y);
        if (shore->classification[j] == shore->classification[j+1]) continue;
        require(shore->reliefElevation(j) == 2 && shore->reliefElevation(j+1) == 2,
                "A flat Chicago shoreline gained a lake-height cliff");
        crossing = true;
    }
    require(crossing,"Chicago fixture does not cross the shoreline");
    const auto [tile,i] = sample(-87.2,47.8,14,-55);
    tile->classification.fill(TerrainSurface::water);
    tile->shorePlanes.resize(tile->elevations.size(),183.2f);
    tile->shorePlanes[i] = 0;
    const auto repaired = applyLakeOutlines(tile);
    require(repaired->reliefElevation(i) == repaired->reliefElevation(i+1) &&
            std::abs(repaired->reliefElevation(i) + 238.2) < 1e-4,
            "A missing grid reference raised a spike in Lake Superior");

    auto parent = sample(-87.2,47.8,12,-2).first;
    parent->contributions.push_back({.source="GEBCO",.generation="2026",.datum="MSL"});
    parent->contributions.push_back({.source="Copernicus GLO-30 Public",.generation="2021",.datum="EGM2008"});
    parent->sampleSources.resize(parent->elevations.size());
    constexpr auto index = HeightTile::sampleIndex;
    parent->sampleSources[index(0,0)] = 1;
    parent->elevations[index(0,0)] = 181;
    LandSupport support;
    const auto id = parent->id;
    const auto child = refinePackedTerrain(*parent,{13,id.x*2,id.y*2},&support);
    require(child->sampleSource(index(1,0)) == 0 && support[index(1,0)] && !support[index(2,0)] &&
            !support[index(1,1)], "Mixed surface and bed lost the interpolation weights");

    const auto [small,j] = sample(-89.42,43.099,15,259);
    small->classification[j+1] = TerrainSurface::drying;
    small->elevations[j+2] = HeightTile::noData;
    std::array<LakeConstraint,HeightTile::side*HeightTile::side> mask{};
    mask[j+3] = LakeConstraint::blocked;
    const auto mendota = applyLakeOutlines(small,{},&mask);
    require(mendota->classification[j] == TerrainSurface::water && mendota->shorePlane(j) == 0 &&
            mendota->elevations == small->elevations && mendota->classification[j+1] == TerrainSurface::drying &&
            mendota->classification[j+2] == TerrainSurface::land && mendota->classification[j+3] == TerrainSurface::land,
            "Lake Mendota lost its outline or overwrote a barrier, drying area, gap or elevation");
    const auto [island,k] = sample(-88.84,48.0,15,140);
    require(applyLakeOutlines(island)->classification[k] == TerrainSurface::land, "Isle Royale flooded");
    const auto harbor = sample(-74.04,40.692,14,10).first;
    require(applyLakeOutlines(harbor) == harbor, "A tidal tile changed");
}

void testLiveDepths(const fs::path& root, bool inland) {
    fs::create_directories(root);
    const auto database = root / "features.sqlite";
    const auto inventoryPath = root / "depth-inventory.sqlite";
    InventoryStore inventory(inventoryPath);
    FeatureStore store(database);
    store.bindInventory(inventoryPath);
    ChartDataset data;
    data.metadata.cell = "US5DEPTH";
    data.metadata.producer = "550";
    data.metadata.horizontalCrs = "EPSG:4326";
    data.metadata.depthDatum = "12";
    data.metadata.depthUnits = "m";
    data.metadata.usageBand = 5;
    constexpr auto box = "POLYGON ((-.01 -.01,.01 -.01,.01 .01,-.01 .01,-.01 -.01))";
    data.features = {
        feature("M_COVR", "coverage", box, {{"CATCOV", 1.}}),
        feature("DEPARE", "range", box, {{"DRVAL1", 2.}, {"DRVAL2", 12.}}),
        feature("SOUNDG", "spots", "MULTIPOINT Z ((0 0 7),(.001 0 9))"),
        feature("SOUNDG", "discard", "POINT Z (.002 0 4)", {{"QUASOU", std::int64_t{2}}}),
        feature("DEPCNT", "contour", "LINESTRING (.002 -.00003,.002 .00003)", {{"VALDCO", 11.}}),
        feature("UNSARE", "unknown", "POLYGON ((0 -.0015,.002 -.0015,.002 -.0005,0 -.0005,0 -.0015))"),
        feature("LNDARE", "island", "POLYGON ((.0005 0,.0008 0,.0008 -.0004,.0005 -.0004,.0005 0))")
    };
    const auto makeCell = [&](char digest) {
        const DatasetVersionRef version{"US5DEPTH.000", {}, std::string(64, digest)};
        store.stage(version, data);
        auto cell = std::make_shared<Chart>();
        cell->name = data.metadata.cell;
        cell->atlas = std::make_shared<SymbolAtlas>();
        cell->bounds = {-1200, -1200, 1200, 1200};
        cell->generation = std::make_shared<DatasetGeneration>(root, version, database);
        return ChartSurface::Owner(cell);
    };
    const std::array charts{makeCell('a')};
    const ChartSurface surface(charts);
    auto base = std::make_shared<HeightTile>();
    base->id = {16, 32768, 32768};
    base->elevations.fill(-25);
    base->classification.fill(TerrainSurface::water);
    base->provenance.source = "GEBCO";
    base->contributions.push_back({.source = "GEBCO", .generation = "2026", .datum = "MSL",
                                   .sampleCount = HeightTile::side * HeightTile::side});
    constexpr auto index = HeightTile::sampleIndex;
    std::stop_source cancelled;
    cancelled.request_stop();
    require(!surface.apply(base, cancelled.get_token()), "cancelled ENC depth read was published");
    {
        constexpr std::size_t mib = 1U << 20;
        auto resources = std::make_shared<ResourceManager>(ResourceBudgets{.cpuBytes = 8 * mib, .temporaryBytes = mib});
        const ChartSurface limited(charts, resources);
        auto held = resources->tryReserve(ResourceKind::decodedChart, 7 * mib, Priority::visibleChart);
        require(held.has_value(), "could not occupy the ENC relief budget");
        bool retry = false;
        try {
            (void)limited.apply(base);
        } catch (const ResourcePressure&) {
            retry = true;
        }
        held.reset();
        require(retry && limited.apply(base)->elevations[index(0, 0)] == -7,
                "temporary memory pressure permanently suppressed ENC soundings");
    }
    const auto tile = surface.apply(base);
    require(tile && tile != base && base->elevations[index(0, 0)] == -25 && tile->elevations[index(0, 0)] == -7,
            "an all-water tile lost its encoded sounding or modified the persistent DEM");
    require(tile->elevations[index(12, 0)] == -11, "quality screening or contour depth failed");
    require(tile->elevations[index(6, 6)] == -25 && tile->elevations[index(4, 1)] == -25 &&
            tile->elevations[index(32, 32)] == -25, "land, unsurveyed or unobserved water acquired an estimate");
    require(tile->sampleSource(index(0, 0)) == 1 && tile->sampleSource(index(6, 6)) == 0 &&
            tile->contributions[1].generation == charts.front()->generation->version().fingerprint &&
            tile->contributions[0].sampleCount + tile->contributions[1].sampleCount == tile->elevations.size() &&
            tile->maximumError > 0, "missing depth attribution or geometric error");
    auto west = std::make_shared<HeightTile>(*base);
    --west->id.x;
    const auto neighbor = surface.apply(west);
    for (int y = -1; y <= 33; ++y) for (int x = -1; x <= 1; ++x) {
        require(neighbor->elevations[index(32 + x, y)] == tile->elevations[index(x, y)],
                "ENC depth changed across a CDLOD halo");
    }
    // 3D resolves active chart features without loading vector meshes.
    const auto notes = "Plane of Reference of this chart (Low Water Datum) 176.0 meters/577.5 feet. "
                       "Referred to mean water level at Rimouski, Quebec, International Great Lakes Datum (1985).";
    require(chartLowWaterPlane(notes)==176 && !chartLowWaterPlane("(Low Water Datum) 176.0 meters"),
            "Michigan low-water reference not distinguished from unverified heights");
    constexpr auto igld = " Referred to mean water level at Rimouski, Quebec, International Great Lakes Datum (1985).";
    const auto plane = [&](std::string value) { return chartLowWaterPlane("(Low Water Datum) " + value + igld); };
    require(plane("176m/ 577.5ft.")==176 && plane("176 m./ 577.5 ft.")==176 &&
            plane("243.44ft/74.2m.")==74.2 && plane("601.1 ft.")==601.1*.3048 &&
            !plane("Lake Superior 183.2 meters/601.1 feet; Lake Michigan 176.0 meters/577.5 feet.") &&
            !plane("Depths are referred to the sloping surface at 176.3 meters."),
            "Ambiguous or abbreviated NOAA low-water references misinterpreted");
    ChartDataset pacific;
    pacific.metadata = data.metadata;
    pacific.metadata.cell = "B3WEST";
    pacific.metadata.usageBand = 3;
    pacific.metadata.depthDatum = "MSL";
    constexpr auto coast = "POLYGON ((-180 -.01,-179.99 -.01,-179.99 .01,-180 .01,-180 -.01))";
    pacific.features = {
        feature("osea:DataCoverage", "coverage", coast),
        feature("osea:DepthArea", "water", coast, {{"osea:datum",std::string("MSL")},
                {"DRVAL1",1.},{"DRVAL2",20.}}),
        feature("osea:Sounding", "spot", "POINT Z (-179.999 0 9)", {{"osea:datum",std::string("MSL")}})
    };
    store.stage({"B3WEST.osea",{},std::string(64,'c')},pacific);
    auto harbor = pacific;
    harbor.metadata.cell = "B5WEST";
    harbor.metadata.usageBand = 5;
    constexpr auto inlet = "POLYGON ((-179.998 -.002,-179.995 -.002,-179.995 .002,-179.998 .002,-179.998 -.002))";
    harbor.features = {
        feature("osea:DataCoverage", "inlet", inlet),
        feature("osea:LandArea", "pier", "GEOMETRYCOLLECTION (POLYGON ((-179.9963 -.0004,-179.9961 -.0004,"
                "-179.9961 .0004,-179.9963 .0004,-179.9963 -.0004)))"),
        feature("osea:DepthArea", "channel", inlet, {{"osea:datum",std::string("MSL")},
                {"DRVAL1",1.},{"DRVAL2",20.}}),
        // The shoal and deeper sounding share a grid point at all three close zooms.
        feature("osea:Sounding", "shoal", "MULTIPOINT Z ((-179.997062 0 2.35),(-179.99708 0 13),(-179.99690 0 14))",
                {{"osea:datum",std::string("MSL")}})
    };
    store.stage({"B5WEST.osea",{},std::string(64,'d')},harbor);
    {
        auto db = sqlite::open((root/"chart-inventory.sqlite").string().c_str(),SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE);
        sqlite::execute(db.get(),"CREATE TABLE head(collection,identity,active);"
            "CREATE TABLE revision(id,source,member,fingerprint,band);"
            "INSERT INTO head VALUES('installed','US5DEPTH',1),('installed','openseamap:B3WEST',2),"
            "('installed','openseamap:B5WEST',3)");
        sqlite::Statement insert(db.get(),"INSERT INTO revision VALUES(1,'US5DEPTH.000','',?,5)");
        insert.bind(1,std::string(64,'a'));
        insert.run();
        sqlite::Statement second(db.get(),"INSERT INTO revision VALUES(2,'B3WEST.osea','',?,3)");
        second.bind(1,std::string(64,'c'));
        second.run();
        sqlite::Statement third(db.get(),"INSERT INTO revision VALUES(3,'B5WEST.osea','',?,5)");
        third.bind(1,std::string(64,'d'));
        third.run();
    }
    exportChartDepths(root,root/"depth-index");
    const auto packed=root/"depths.sqlite";
    fs::rename(root/"depth-index",packed);
    {
        auto packs = std::make_shared<pack_roots_detail::Registry>();
        PackScope scope(packs);
        packs->roots.push_back(root);
        ++packs->generation;
        const ChartSurface active(charts);
        require(active.depthIndex(base->id) == packed && active.depthIndex({16,100,100}).empty() &&
                active.depthIndex({10,512,512}).empty() && surface.depthIndex(base->id).empty(),
                "World terrain must use the covering vector generation only at depth levels");
        const auto region = root.parent_path().filename().string();
        packs->roots.push_back(root.parent_path().parent_path()/(region+"-3d")/"another-revision");
        ++packs->generation;
        // Visible heights still fit above the optional-work cutoff, but a
        // second, whole-cell feature cache cannot be admitted there.
        constexpr std::size_t mib = 1U << 20;
        auto resources = std::make_shared<ResourceManager>(ResourceBudgets{
            .cpuBytes = 96 * mib, .temporaryBytes = 32 * mib});
        const ChartSurface paired(charts, resources);
        require(paired.depthIndex(base->id).empty(),
                "World fallback replayed chart observations outside the paired relief footprint");
        auto held = resources->tryReserve(ResourceKind::decodedChart, 54 * mib, Priority::visibleChart);
        require(held.has_value(), "could not pin visible charts");
        WorkerPool workers(1, resources);
        workers.submit(Priority::visibleRelief, [&] {
            auto height = resources->tryReserve(ResourceKind::relief, sizeof(HeightTile));
            require(height.has_value(), "visible height tile did not fit");
            auto parent = *base;
            parent.id = {12, 2048, 2048};
            parent.contributions.front().source = "NOAA Coastal Relief Models";
            LandSupport support;
            const auto detail = refinePackedTerrain(parent, base->id, &support);
            LakeConstraints constraints{};
            const auto masked = paired.apply(detail, {}, true, &constraints, root);
            const auto refined = applyChartDepths(packed, masked, {}, &support, &constraints);
            require(refined && refined->elevations[index(0, 0)] == -7 && refined->elevations[index(12, 0)] == -11,
                    "resident charts blocked the pack's indexed sounding or contour");
        }).get();
        held.reset();
        const auto other = root.parent_path() / "different-revision";
        require(paired.apply(base, {}, true, nullptr, other)->elevations[index(0, 0)] == -7,
                "another revision's index suppressed live ENC observations");
    }
    const auto replay=applyChartDepths(packed,base);
    auto edge = std::make_shared<HeightTile>(*base);
    edge->id.x = 0;
    const auto pacificBed = applyChartDepths(packed,edge);
    require(pacificBed->elevations[index(6,0)] == -9 && pacificBed->contributions.back().datum == "MSL",
            "An OSEA sounding vanished when the search window crossed the date line");
    require(replay->elevations[index(0,0)]==-7 && replay->elevations[index(12,0)]==-11 &&
            replay->elevations[index(6,6)]==-25 && replay->elevations[index(4,1)]==-25,
            "Packed depth replay lost a sounding, contour or barrier");
    // At the shore the nearest regional knot can be land even though the
    // chart resolves a channel between knots. A survey sampled directly at
    // this zoom must still win over a chart estimate.
    auto shore = std::make_shared<HeightTile>(*base);
    shore->id = {12,2048,2048};
    shore->elevations.fill(3);
    shore->classification.fill(TerrainSurface::land);
    shore->contributions.front().source = "Copernicus GLO-30 Public";
    const auto coastGrid = refinePackedTerrain(*shore,base->id);
    const auto channel = applyChartDepths(packed,coastGrid);
    require(channel->elevations[index(0,0)] == -7 && channel->elevations[index(12,0)] == -11 &&
            channel->classification[index(0,0)] == TerrainSurface::water &&
            channel->elevations[index(4,1)] == 3 && channel->elevations[index(6,6)] == 3 &&
            channel->classification[index(6,6)] == TerrainSurface::land && channel->shorePlanes.empty(),
            "Coarse shoreline land hid packed water or flooded a barrier");
    require(surface.apply(coastGrid, {}, false) == coastGrid,
            "A world fallback acquired a tidal depth instead of just the visible chart mask");
    require(surface.apply(coastGrid)->elevations[index(0,0)] == -7,
            "Coarse shoreline land hid the active sounding");

    auto relief = std::make_shared<HeightTile>(*base);
    for (auto provider : {"NOAA Coastal Relief Models", "Other regional survey"}) {
        relief->id = base->id;
        relief->contributions.front().source = provider;
        require(applyChartDepths(packed,relief)==relief && surface.apply(relief)==relief,
                "Detailed regional observations lost priority");
        relief->id = shore->id;
        const auto subdivided = refinePackedTerrain(*relief,base->id);
        const auto active = surface.apply(subdivided);
        const auto overlay = applyChartDepths(packed,subdivided);
        require(overlay->classification[index(4,1)] == TerrainSurface::land &&
                overlay->elevations[index(4,1)] == 0 && active->elevations[index(4,1)] == 0 &&
                overlay->elevations[index(6,6)] == -25 && active->elevations[index(6,6)] == -25,
                "A submerged charted island or pier disappeared, or unsurveyed water became land");
        require(active->elevations[index(0,0)] == -7 && overlay->elevations[index(12,0)] == -11 &&
                overlay->elevations[index(32,32)] == -25 && applyChartDepths(packed,active)==active,
                "Subdivided coastal triangles hid observations or lost priority to a range midpoint");
    }

    relief->id.x = 0;
    const auto pacificGrid = refinePackedTerrain(*relief,edge->id);
    require(applyChartDepths(packed,pacificGrid)->elevations[index(6,0)] == -9,
            "A subdivided regional grid hid an OSEA sounding");
    require(ChartSurface::depthZoom >= 18, "The finest charted grid cannot be selected");
    for (auto id : {edge->id, TerrainTileId{17,1,65536}, TerrainTileId{18,2,131072}}) {
        const auto harborBed = applyChartDepths(packed,refinePackedTerrain(*relief,id));
        const auto column = [id](int x) { return (x << (id.zoom - 16)) % HeightTile::intervals; };
        const auto i = index(column(17),0);
        require(std::abs(harborBed->displayElevation(i) + 2.35) < 1e-6 &&
                harborBed->contributions.at(harborBed->sampleSource(i)).generation == std::string(64,'d') &&
                harborBed->displayElevation(index(column(18),0)) == -14,
                "Zooming lost the B5 shoal, averaged it into deeper water or spread it to the next sounding");
        if (id.zoom == 18) {
            // The pier starts 0.216 intervals east of knot 22 on this tile.
            require(harborBed->classification[index(22,0)] == TerrainSurface::water &&
                    harborBed->classification[index(23,0)] == TerrainSurface::land &&
                    harborBed->shoreDistance(index(22,0)) == 9 && harborBed->shoreDistance(index(23,0)) == 31,
                    "The fine grid lost the charted pier edge between samples");
        }
    }
    {
        auto db = sqlite::open(packed.string().c_str(),SQLITE_OPEN_READWRITE);
        sqlite::execute(db.get(),"DELETE FROM shapes WHERE datum IN (SELECT id FROM datums WHERE name!='') AND cell IN "
                        "(SELECT id FROM cells WHERE name='openseamap:B5WEST')");
        const auto landOnly = applyChartDepths(packed,pacificGrid);
        require(landOnly->classification[index(22,0)] == TerrainSurface::land &&
                landOnly->displayElevation(index(22,0)) == 0 && landOnly->displayElevation(index(17,0)) == -9,
                "A B5 land-only overlay lost a pier or hid the lower band's nearby sounding");

        // A tile with the right land/water samples already needs the same
        // edge as its neighbour, even when the chart changes no heights.
        sqlite::execute(db.get(),"DELETE FROM shapes WHERE cell IN "
                        "(SELECT id FROM cells WHERE name='openseamap:B3WEST')");
        auto matching = std::make_shared<HeightTile>(*refinePackedTerrain(*relief,{18,2,131072}));
        const auto original = applyChartDepths(packed,matching);
        matching->classification = original->classification;
        matching->elevations = original->elevations;
        const auto outlined = applyChartDepths(packed,matching);
        require(outlined->elevations == matching->elevations && outlined->contributions == matching->contributions &&
                outlined->shoreDistance(index(22,0)) == 9 && outlined->shoreDistance(index(23,0)) == 31,
                "A matching terrain tile dropped the charted shoreline or changed its source");
    }

    auto slopes = std::make_shared<HeightTile>(*base);
    slopes->elevations[index(31,32)] = -4;
    slopes->elevations[index(32,32)] = -9;
    slopes->classification[index(0,0)] = TerrainSurface::drying;
    const auto preserved = applyChartDepths(packed,slopes);
    require(preserved->elevations[index(31,32)] == -4 && preserved->elevations[index(32,32)] == -9 &&
            preserved->sampleSource(index(31,32)) == 0 && preserved->elevations[index(0,0)] == -25 &&
            replay->elevations[index(32,32)] == -7,
            "A range midpoint flattened compatible seabed detail or replaced drying ground");
    {
        auto db=sqlite::open(packed.string().c_str(),SQLITE_OPEN_READWRITE);
        // Change the input chart itself. The index never stores a second depth value.
        auto canal = data;
        canal.features[1] = feature("DEPARE","range",box,{{"DRVAL1",2.},{"DRVAL2",18.2}});
        store.stage({"canal.000",{},std::string(64,'e')},canal);
        auto structure = canal;
        structure.features[5] = feature("DEPARE","wall",
            "POLYGON ((0 -.0015,.002 -.0015,.002 -.0005,0 -.0005,0 -.0015))",{{"DRVAL2",0.}});
        store.stage({"structure.000",{},std::string(64,'f')},structure);
        const auto select = [&](const char* source, char digest) {
            sqlite::Statement update(db.get(),"UPDATE cells SET source=?,fingerprint=? WHERE name='US5DEPTH'");
            update.bind(1,source);
            update.bind(2,std::string(64,digest));
            update.run();
        };
        select("canal.000",'e');
        sqlite::execute(db.get(),"UPDATE cells SET plane=NULL,datum='S57:24';"
                                 "UPDATE datums SET name='S57:24' WHERE name='S57:12'");
        auto pool = std::make_shared<HeightTile>(*base);
        pool->contributions.front().source = "Copernicus GLO-30 Public";
        pool->classification.fill(TerrainSurface::land);
        pool->elevations.fill(111);
        pool->setDisplayElevation(index(6,0), 115.25);
        const auto relative = applyChartDepths(packed,pool);
        require(relative->displayElevation(index(0,0)) == 104 &&
                relative->displayElevation(index(6,0)) == 106.25 &&
                relative->shorePlane(index(6,0)) == 115.25 &&
                relative->classification[index(32,32)] == TerrainSurface::water &&
                relative->displayElevation(index(32,32)) <= 104 &&
                relative->classification[index(4,1)] == TerrainSurface::land &&
                relative->displayElevation(index(6,6)) == 111 &&
                relative->classification[index(6,6)] == TerrainSurface::water &&
                relative->sampleSource(index(6,6)) == 0 &&
                relative->contributions.back().datum == "S57:24" &&
                relative->provenance.datumStatus == TerrainDatumStatus::approximate,
                "A local lake or canal lost its relative bed, island, wide depth area or water level");
        require(applyChartDepths(packed,base) == base && applyChartDepths(packed,relative) == relative,
                "Local depths were subtracted from bathymetry or applied a second time");
        select("structure.000",'f');
        sqlite::execute(db.get(),"UPDATE shapes SET kind=(SELECT id FROM kinds WHERE name='DEPARE') "
                                 "WHERE kind=(SELECT id FROM kinds WHERE name='UNSARE')");
        const auto wall = applyChartDepths(packed,pool);
        require(wall->classification[index(1,6)] == TerrainSurface::land &&
                wall->displayElevation(index(1,6)) == 111 && wall->shoreDistance(index(1,6)) > 0 &&
                wall->shorePlane(index(1,6)) == 111,
                "A zero-bounded inland structure lost its waterline or acquired an invented depth");
        select("canal.000",'e');
        sqlite::execute(db.get(),"UPDATE shapes SET kind=(SELECT id FROM kinds WHERE name='UNSARE') "
                                 "WHERE ordinal=5 AND cell IN (SELECT id FROM cells WHERE name='US5DEPTH')");
        pool->id = {15,16384,16384};
        require(std::abs(applyChartDepths(packed,pool)->displayElevation(index(27,27)) - 100.9) < 1e-6,
                "Sparse inland water outside sounding support lost its bounded depth range");
        select("US5DEPTH.000",'a');
        sqlite::execute(db.get(),"UPDATE cells SET plane=176,datum='S57:25';"
                                 "UPDATE datums SET name='S57:25' WHERE name='S57:24'");
    }
    auto lake=std::make_shared<HeightTile>(*base);
    lake->elevations.fill(176);
    lake->classification.fill(TerrainSurface::land);
    lake->contributions.front().source="Copernicus GLO-30 Public";
    lake->id = {12,2048,2048};
    lake->elevations[index(1,0)] = 160;
    const auto detail = refinePackedTerrain(*lake,base->id);
    require(detail && detail->elevations[index(8,0)] == 168 &&
            detail->contributions.front().sampleCount == detail->elevations.size(),
            "The fine grid lost its regional terrain between parent knots");
    const auto bed=applyChartDepths(packed,detail);
    require(bed->elevations[index(0,0)]==169 && bed->classification[index(0,0)]==TerrainSurface::water &&
            bed->elevations[index(4,1)]==176 && bed->classification[index(4,1)]==TerrainSurface::land &&
            bed->elevations[index(6,6)]==detail->elevations[index(6,6)] && bed->contributions.back().datum=="S57:25" &&
            bed->classification[index(6,6)]==TerrainSurface::water && bed->shorePlane(index(6,6))==176 &&
            bed->sampleSource(index(6,6))==detail->sampleSource(index(6,6)),
            "Inland bathymetry was referenced to ocean zero or crossed unsurveyed water");
    // A compatible bed inside a [2,12] range keeps its own height and
    // source. Its water color still needs the same reference as the shore.
    auto existing = std::make_shared<HeightTile>(*detail);
    const auto offshore = index(32,32);
    existing->classification[offshore] = TerrainSurface::water;
    existing->setDisplayElevation(offshore, 169);
    const auto kept = applyChartDepths(packed,existing);
    require(kept->displayElevation(offshore) == 169 && kept->sampleSource(offshore) == 0 &&
            kept->shoreDistance(offshore) == 0 && kept->shorePlane(offshore) == 176 &&
            kept->shoreDistance(index(2,1)) > 0 && kept->shorePlane(index(2,1)) == 176,
            "An unchanged lake bed lost the water reference away from shore");
    require(!applyChartDepths(packed,lake,cancelled.get_token()),"Cancelled depth result published");
    {
        auto db = sqlite::open(packed.string().c_str(),SQLITE_OPEN_READWRITE);
        const auto rename = [&](const char* sql) {
            sqlite::execute(db.get(),sql);
            const auto adjusted = applyChartDepths(packed,detail);
            require(adjusted->classification[index(0,0)]==TerrainSurface::water,
                    "Reviewed Great Lakes reference failed to produce water");
            return adjusted->elevations[index(0,0)];
        };
        require(rename("UPDATE cells SET name='US4NY1JH' WHERE name='US5DEPTH'")==67,
                "Oswego inherited Lake Michigan's plane");
        require(rename("UPDATE cells SET name='US2GRLBA' WHERE name='US4NY1JH'")==176,
                "Duluth lost the Lake Superior plane");
        require(rename("UPDATE cells SET name='US4MN1DF',plane=NULL WHERE name='US2GRLBA'")==176,
                "A single-lake cell lost its reviewed low-water reference");
        sqlite::execute(db.get(),"UPDATE cells SET name='US4MI1EL' WHERE name='US4MN1DF'");
        const auto river = applyChartDepths(packed,detail);
        require(river->reliefElevation(index(0,0)) == -7 &&
                river->contributions.back().source.starts_with("Chart relative relief ") &&
                river->displayElevation(index(6,6)) == detail->displayElevation(index(6,6)) &&
                applyChartDepths(packed,river)->elevations == river->elevations &&
                river->classification[index(0,0)] == TerrainSurface::water &&
                river->classification[index(4,1)] == TerrainSurface::land &&
                river->classification[index(6,6)] == TerrainSurface::water &&
                river->shorePlane(index(0,0)) == 176 && river->shorePlane(index(8,0)) == 168,
                "An unresolved river lost its wet mask or inherited a flat lake reference");
        // A river can be above sea level while the nearest contributing
        // sample is a negative global bed. Resolve a narrow chart range
        // locally, including the adjacent island, only on the mixed grid.
        auto reach = std::make_shared<HeightTile>(*detail);
        reach->contributions.front().source = "GEBCO";
        reach->contributions.push_back({.source="Copernicus GLO-30 Public",.generation="2021",.datum="EGM2008"});
        reach->interpolatedSources = 2;
        reach->classification.fill(TerrainSurface::water);
        reach->elevations.fill(17);
        LandSupport mixed{};
        mixed.fill(true);
        const auto channel = applyChartDepths(packed,reach,{},&mixed);
        require(channel->reliefElevation(offshore) == -11 && channel->shorePlane(offshore) == 17 &&
                channel->classification[index(4,1)] == TerrainSurface::land &&
                channel->displayElevation(index(6,6)) == 17 &&
                applyChartDepths(packed,reach)->displayElevation(offshore) == 17,
                "Mixed channel lost a contour or changed unmixed or unsurveyed water");
        // Replay opens its own read-only connection. Commit the fixture without points and contours.
        sqlite::execute(db.get(),"CREATE TEMP TABLE observations AS SELECT * FROM shapes WHERE kind IN (5,6);"
                                 "DELETE FROM shapes WHERE kind IN (5,6)");
        require(applyChartDepths(packed,reach,{},&mixed)->reliefElevation(offshore) == -7,
                "Mixed channel dropped its bounded depth area between observations");
        sqlite::execute(db.get(),"INSERT INTO shapes SELECT * FROM observations; DROP TABLE observations");
        auto broad = data;
        broad.features[1] = feature("DEPARE", "deep", box, {{"DRVAL1",50.},{"DRVAL2",200.}});
        broad.features[5] = feature("M_SDAT", "different", "POLYGON ((0 -.0015,.002 -.0015,.002 -.0005,0 -.0005,0 -.0015))",
                                    {{"VERDAT",3.}});
        store.stage({"broad.000",{},std::string(64,'9')},broad);
        sqlite::Statement replace(db.get(),"UPDATE cells SET source='broad.000', fingerprint=?, plane=176 "
                                           "WHERE name='US4MI1EL'");
        replace.bind(1,std::string(64,'9'));
        replace.run();
        for (int zoom : {15,16,17,18}) {
            const auto half = 1 << (zoom-1);
            auto fine = std::make_shared<HeightTile>(*refinePackedTerrain(*lake,{zoom,half,half}));
            fine->classification[index(26,2)] = TerrainSurface::drying;
            fine->elevations[index(27,2)] = HeightTile::noData;
            const auto deep = applyChartDepths(packed,fine);
            require(deep->classification[index(25,2)] == TerrainSurface::water &&
                    deep->shorePlane(index(25,2)) == 176 &&
                    deep->displayElevation(index(25,2)) == fine->displayElevation(index(25,2)) &&
                    deep->sampleSource(index(25,2)) == fine->sampleSource(index(25,2)) &&
                    deep->classification[index(26,2)] == TerrainSurface::drying &&
                    deep->classification[index(27,2)] == TerrainSurface::land,
                    "A broad lake depth band became land or changed drying, missing or unobserved elevations");
            if (zoom == 16)
                require(deep->classification[index(6,6)] == TerrainSurface::land &&
                        deep->displayElevation(index(6,6)) == fine->displayElevation(index(6,6)) &&
                        deep->shorePlane(index(6,6)) == 176 &&
                        std::abs(deep->reliefElevation(index(6,6))) <= 16,
                        "A local exclusion flooded or projected 176 m above the surrounding lake");
        }
        {
            // An installed world model stores bed heights even where the
            // finer Copernicus model stores only the lake surface.
            auto packs = std::make_shared<pack_roots_detail::Registry>();
            PackScope scope(packs);
            auto world = root/"world-3d"/"fixture";
            auto dir = world/terrainStoreCacheDirectory;
            fs::create_directories(dir);
            {
                TerrainStore model(dir/"pack.sqlite3");
                std::ofstream runs(dir/"runs.txt");
                auto grid = *lake;
                grid.provenance = {"GEBCO","2026","MSL",1000,-1,TerrainDatumStatus::approximate};
                grid.contributions.front() = {.source="GEBCO",.generation="world",.datum="MSL",
                    .sampleCount=HeightTile::side*HeightTile::side};
                grid.elevations.fill(105);
                for (int z=0;z<=9;++z) {
                    grid.id = {z,(1<<z)/2,(1<<z)/2};
                    require(model.write("bbn-pack-v5",grid),"Missing test world terrain");
                    runs << z << ' ' << grid.id.y << ' ' << grid.id.x << ' ' << grid.id.x << '\n';
                }
            }
            packs->roots.push_back(world);
            ++packs->generation;
            const auto model = applyChartDepths(packed,detail);
            const auto i = index(25,2);
            require(model->classification[i] == TerrainSurface::water && model->displayElevation(i) == 105 &&
                    model->shorePlane(i) == 176 && model->contributions.at(model->sampleSource(i)).source == "GEBCO" &&
                    model->classification[index(6,6)] == TerrainSurface::land,
                    "A surface DEM hid a compatible lake bed or the bed displaced a datum exclusion");
            sqlite::execute(db.get(),"UPDATE cells SET plane=120 WHERE name='US4MI1EL'");
            const auto rejected = applyChartDepths(packed,detail);
            require(rejected->displayElevation(i) == detail->displayElevation(i) &&
                    rejected->classification[i] == TerrainSurface::water,
                    "A world depth outside the charted range displaced the regional surface");
        }
        sqlite::execute(db.get(),"UPDATE cells SET datum='S57:13',plane=NULL WHERE name='US4MI1EL';"
                                 "UPDATE datums SET name='S57:13' WHERE name='S57:25'");
        const auto lowWater = applyChartDepths(packed,detail);
        if (!inland) require(lowWater == detail, "A coastal low-water datum acquired inland relief");
        else require(lowWater->classification[index(25,2)] == TerrainSurface::water &&
                lowWater->classification[index(6,6)] == TerrainSurface::land &&
                lowWater->elevations == detail->elevations && lowWater->contributions == detail->contributions,
                "An unresolved low-water reference changed the bed or lost the chart water outline");
        auto adjacent = broad;
        adjacent.features[6] = feature("LNDARE","mainland",box);
        adjacent.features.push_back(feature("LAKARE","satellite",
            "POLYGON ((0 0,.002 0,.002 -.003,0 -.003,0 0),(.001 -.0018,.001 -.0023,.0014 -.0023,.0014 -.0018,.001 -.0018))"));
        adjacent.features.push_back(feature("RIVERS","axis","LINESTRING (.003 0,.003 -.004)"));
        store.stage({"adjacent.000",{},std::string(64,'8')},adjacent);
        sqlite::execute(db.get(),"UPDATE cells SET source='adjacent.000', fingerprint=replace(fingerprint,'9','8'),"
                                 "datum='S57:25',plane=183.2 WHERE name='US4MI1EL';"
                                 "UPDATE datums SET name='S57:25' WHERE name='S57:13'");
        const auto outline = applyChartDepths(packed,detail);
        require(outline->classification[index(3,12)] == TerrainSurface::water &&
                outline->displayElevation(index(3,12)) == detail->displayElevation(index(3,12)) &&
                outline->classification[index(7,12)] == TerrainSurface::land &&
                outline->classification[index(17,12)] == TerrainSurface::land &&
                outline->classification[index(6,6)] == TerrainSurface::land,
                "A lake on mainland inherited the wrong level, lost an island or crossed an exclusion");
        // A later coastal cell has coverage and a small island, but no
        // information about the rest of the lake.
        sqlite::execute(db.get(),R"sql(
            INSERT INTO cells VALUES(100,'coast',printf('%.*c',64,'a'),6,'S57:12',0,'US5DEPTH.000','');
            INSERT INTO datums VALUES(100,'S57:12');
            INSERT INTO shapes SELECT 1000,100,id,0,100 FROM kinds WHERE name='M_COVR';
            INSERT INTO shapes SELECT 1001,100,id,6,100 FROM kinds WHERE name='LNDARE';
            INSERT INTO bounds VALUES(1000,-.01,.01,-.01,.01);
            INSERT INTO bounds VALUES(1001,.0005,.0008,-.0004,0);
        )sql");
        const auto overlap = applyChartDepths(packed,detail);
        require(outline->classification[index(4,1)] == TerrainSurface::water &&
                overlap->classification[index(4,1)] == TerrainSurface::land &&
                overlap->classification[index(3,12)] == TerrainSurface::water &&
                overlap->shorePlane(index(3,12)) == outline->shorePlane(index(3,12)),
                "Overlapping coverage erased a lake or failed to restore an explicit island");
    }
    data.features.push_back(feature("M_SDAT", "local", box, {{"VERDAT", 3.}}));
    const std::array replaced{makeCell('b')};
    const ChartSurface replacement(replaced, {}, &surface);
    require(replacement.differs(surface, base->id) && replacement.apply(base) == base,
            "depths survived a switch to an incompatible datum");
    base->contributions.front().source = "NOAA CRM";
    require(surface.apply(base) == base, "an ENC estimate displaced detailed coastal terrain");
}

void testInlandGeography(const fs::path& root) {
    fs::create_directories(root);
    const auto inventoryPath = root/"chart-inventory.sqlite";
    InventoryStore inventory(inventoryPath);
    FeatureStore store(root/"features.sqlite");
    store.bindInventory(inventoryPath);
    ChartDataset data;
    data.metadata.cell = "b5_0_0";
    data.metadata.usageBand = 5;
    data.metadata.horizontalCrs = "EPSG:4326";
    // The background also covers open sea. The named lake extends
    // across an island, which the actual wet surface cuts out.
    data.features = {
        feature("osea:UnsurveyedArea", "mask", "GEOMETRYCOLLECTION (POLYGON ((-.01 -.01,.01 -.01,"
                ".01 .01,-.01 .01,-.01 -.01),(.0003 -.0003,.0003 -.0006,.0006 -.0006,.0006 -.0003,.0003 -.0003)))"),
        feature("osea:Lake", "lake", "GEOMETRYCOLLECTION (POLYGON ((0 0,.0008 0,.0008 -.002,0 -.002,0 0)))"),
        feature("osea:River", "river", "POLYGON ((.001 0,.0012 0,.0012 -.002,.001 -.002,.001 0))"),
        feature("osea:Canal", "axis", "LINESTRING (.0013 0,.0013 -.002)")};
    const DatasetVersionRef version{"geography.pack","b5_0_0.osea",std::string(64,'b')};
    store.stage(version,data);
    InventoryRevision revision;
    revision.identity = "openseamap:" + data.metadata.cell;
    revision.standard = oseaProduct;
    revision.cell.provider = ChartProvider::openseamap;
    revision.cell.source = root/version.source;
    revision.cell.member = version.member;
    revision.cell.fingerprint = version.fingerprint;
    revision.cell.cell = data.metadata.cell;
    revision.cell.usageBand = 5;
    revision.cell.coverage.push_back({-.01,-.01,.00131,.01});
    require(inventory.activate("installed",revision,{}),"Failed to activate the inland geography");
    // The finer cell ends between grid columns 30 and 31. Its island
    // must stay dry even though the coarse lake spans the entire tile.
    data.metadata.cell = "b4_0_0";
    data.metadata.usageBand = 4;
    data.features = {
        feature("osea:UnsurveyedArea","wet","POLYGON ((0 0,.002 0,.002 -.002,0 -.002,0 0))"),
        feature("osea:Lake","whole","POLYGON ((0 0,.002 0,.002 -.002,0 -.002,0 0))")};
    const DatasetVersionRef coarse{"geography.pack","b4_0_0.osea",std::string(64,'c')};
    store.stage(coarse,data);
    revision.identity = "openseamap:" + data.metadata.cell;
    revision.cell.member = coarse.member;
    revision.cell.fingerprint = coarse.fingerprint;
    revision.cell.cell = data.metadata.cell;
    revision.cell.usageBand = 4;
    revision.cell.coverage = {{-.01,-.01,.01,.01}};
    require(inventory.activate("installed",revision,{}),"Failed to activate coarse geography");
    exportChartDepths(root,root/"depths.sqlite");
    auto tile = std::make_shared<HeightTile>();
    tile->id = {18,131072,131072};
    tile->elevations.fill(73);
    tile->classification.fill(TerrainSurface::land);
    tile->contributions.push_back({.source="Copernicus GLO-30 Public",.generation="2021",.datum="EGM2008"});
    constexpr auto index = HeightTile::sampleIndex;
    tile->classification[index(3,8)] = TerrainSurface::drying;
    const auto wet = applyChartDepths(root/"depths.sqlite",tile);
    require(wet->classification[index(4,8)] == TerrainSurface::water &&
            wet->classification[index(25,8)] == TerrainSurface::water &&
            wet->shorePlane(index(4,8)) == 73 && wet->elevations == tile->elevations &&
            wet->contributions == tile->contributions,
            "Geography-only lake or river lost its water mask or acquired a depth");
    require(wet->classification[index(3,8)] == TerrainSurface::drying &&
            wet->classification[index(10,10)] == TerrainSurface::land &&
            wet->classification[index(30,8)] == TerrainSurface::land &&
            wet->classification[index(31,8)] == TerrainSurface::water,
            "A partial fine cell submerged an island or removed water outside its coverage");
}

void testOccludedSoundings(const fs::path& path) {
    const auto coverage = feature("DEPARE", "water", "POLYGON ((0 0,200 0,200 200,0 200,0 0))").geometry;
    const auto island = feature("LNDARE", "barrier", "POLYGON ((103 60,106 60,106 140,103 140,103 60))").geometry;
    const std::array areas{harbor::ChartedWaterArea{coverage, 0, 10, false}};
    std::vector<harbor::ChartedWaterSample> samples;
    // The nearest eight soundings to (100,100) are behind a narrow island.
    // The ninth is visible. At (104,100) the island itself must stay empty.
    for (int i = 0; i < 8; ++i) samples.push_back({110.0 + i, 100, 9, true});
    samples.push_back({70, 100, 7, true});
    require(harbor::writeChartedWaterRaster(path, 2.0, coverage, island, {}, areas, samples),
            "could not prepare the depth visibility fixture");
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> raster(
        static_cast<GDALDataset*>(GDALOpen(path.c_str(), GA_ReadOnly)), &GDALClose);
    float depths[3]{};
    require(raster && raster->GetRasterBand(1)->RasterIO(GF_Read, 50, 50, 3, 1, depths, 3, 1,
            GDT_Float32, 0, 0, nullptr) == CE_None, "could not read the depth visibility fixture");
    require(depths[0] == -7.0F, "an occluded sounding hid the nearest eligible depth");
    require(depths[2] == raster->GetRasterBand(1)->GetNoDataValue(), "an island acquired a charted water depth");

    // The same depth area resumes beyond a submerged ridge. Soundings
    // from its far side must not leak through the shallow band.
    using Polygon = harbor::WaterPolygon;
    const Bounds bounds{0,0,200,200};
    const std::array polygons{
        Polygon{Polygon::Kind::coverage,bounds,{coverage,{},{}}},
        Polygon{Polygon::Kind::depth,bounds,{coverage,0,10}},
        Polygon{Polygon::Kind::depth,{103,60,106,140},{island,0,2}}};
    std::ranges::sort(samples,{},&harbor::ChartedWaterSample::x);
    std::optional<double> near, far;
    harbor::sampleChartedWater({98,66,166,134},2,polygons,samples,
        [&](std::size_t i, harbor::ChartedWaterDepth depth) {
            if (i == HeightTile::sampleIndex(0,16)) near = depth.observation;
            if (i == HeightTile::sampleIndex(5,16)) far = depth.observation;
        },{});
    require(near && std::abs(*near - 7) < 1e-6 && far == 9, "Water interpolation crossed a charted shoal");
}

void testBankInterpolation() {
    const auto water = feature("DEPARE", "water", "POLYGON ((0 0,400 0,400 400,0 400,0 0))").geometry;
    using Polygon = harbor::WaterPolygon;
    const Bounds bounds{0,0,400,400};
    const std::array polygons{
        Polygon{Polygon::Kind::coverage,bounds,{water,{},{}}},
        Polygon{Polygon::Kind::depth,bounds,{water,0,12}}};
    // An irregularly sampled bank rises 15 cm per metre toward the west
    // and 5 cm per metre toward the south. It is 4 m deep at (100,100).
    const std::array samples{
        harbor::ChartedWaterSample{96,96,3.2,true}, harbor::ChartedWaterSample{96,104,3.6,true},
        harbor::ChartedWaterSample{112,92,5.4,true}, harbor::ChartedWaterSample{112,108,6.2,true}};
    std::optional<double> center, beyond;
    harbor::sampleChartedWater({98,66,166,134},2,polygons,samples,
        [&](std::size_t i, harbor::ChartedWaterDepth depth) {
            if (i == HeightTile::sampleIndex(0,16)) center = depth.observation;
            if (i == HeightTile::sampleIndex(16,16)) beyond = depth.observation;
            require(!depth.observation || (*depth.observation >= 3.2 && *depth.observation <= 6.2),
                    "Slope extrapolation invented an obstruction or a channel");
        },{});
    require(center && std::abs(*center - 4) < .04 && beyond && *beyond <= 6.2,
            "Unevenly spaced soundings flattened the sloping bank");

    // The same remote observation must remain visible when the grid
    // interval halves, but not beyond the physical search radius.
    const double step = worldWidth / (HeightTile::intervals * (1 << 18));
    const std::array remote{harbor::ChartedWaterSample{280,100,5,true}};
    std::optional<double> near, far;
    harbor::sampleChartedWater({100 - 17 * step,100 - 17 * step,100 + 17 * step,100 + 17 * step},step,
        polygons,remote,[&](std::size_t i, harbor::ChartedWaterDepth depth) {
            if (i == HeightTile::sampleIndex(16,16)) near = depth.observation;
            if (i == HeightTile::sampleIndex(0,16)) far = depth.observation;
        },{});
    require(near && std::abs(*near - 5) < 1e-6 && !far, "Fine grid changed observation support");
    const auto lakeSample = [&](double deep) {
        auto bands = polygons;
        bands[1].area.deep = deep;
        std::optional<double> result;
        harbor::sampleChartedWater({100 - 17 * step,100 - 17 * step,100 + 17 * step,100 + 17 * step},step,
            bands,remote,[&](std::size_t i, harbor::ChartedWaterDepth depth) {
                if (i == HeightTile::sampleIndex(0,16)) result = depth.observation;
            },{},harbor::WaterSearch::lake);
        return result;
    };
    require(lakeSample(12) == 5 && !lakeSample(10),
            "A sparse lake sounding was lost in a broad band or displaced a narrow band");
}

void testRasterScanlines(const fs::path& directory) {
    const auto coverage = feature("DEPARE", "water", "POLYGON ((0 0,200 0,200 200,0 200,0 0))").geometry;
    const std::array areas{harbor::ChartedWaterArea{coverage, 2, 8, false}};
    const auto chart = [&](const fs::path& path, bool dense) {
        OGRLinearRing ring;
        // With 2 m spacing the center scanlines bracket this subpixel shoreline.
        // Its top edge sits exactly on a scanline. Both versions must burn identically.
        ring.addPoint(10, 57);
        if (dense) {
            for (int i = 1; i < 800; ++i) ring.addPoint(10.0 + 0.2 * i, 57.0 + 0.45 * std::sin(i));
        }
        ring.addPoint(170, 57);
        ring.addPoint(170, 100);
        ring.addPoint(10, 100);
        ring.closeRings();
        OGRPolygon island;
        island.addRing(&ring);
        std::vector<std::uint8_t> geometry(island.WkbSize());
        require(static_cast<const OGRGeometry&>(island).exportToWkb(wkbNDR, geometry.data(), wkbVariantIso) == OGRERR_NONE, "bad test island");
        require(harbor::writeChartedWaterRaster(path, 2, coverage, geometry, {}, areas, {}), "scanline raster failed");
        return readWholeFile(path, 1U << 20);
    };
    require(chart(directory / "dense.tif", true) == chart(directory / "sparse.tif", false),
            "subpixel shoreline vertices changed the depth grid");
}

void testSmallSpatialQuery(const fs::path& database) {
    ChartDataset dataset;
    dataset.metadata.cell = "SPATIAL";
    dataset.features.push_back(feature("COALNE", "wrapped", "LINESTRING (178 10,-178 10)"));
    dataset.features.push_back(feature("COALNE", "nearby", "POINT (179.75 10)"));
    for (unsigned i = 0; i < 300; ++i) {
        dataset.features.push_back(feature("COALNE", std::to_string(i), "POINT (-71 42)"));
    }
    const DatasetVersionRef version{"spatial.000", {}, std::string(64, 'f')};
    const auto inventoryPath = database.parent_path() / "small-spatial-inventory.sqlite";
    InventoryStore inventory(inventoryPath);
    FeatureStore store(database);
    store.bindInventory(inventoryPath);
    store.stage(version, dataset);
    const auto hits = [&](FeatureQueryExtent extent) {
        std::vector<std::string> ids;
        const std::array types{std::string_view{"COALNE"}};
        require(store.visitVersionSpatialRecords(version, extent, types,
            [&](std::size_t, const ChartFeature& record) { ids.push_back(record.sourceId); }),
            "spatial candidate selection was incomplete");
        return ids;
    };
    // The wrapped line's stored envelope misses this tile. Keeping it as a
    // candidate must also leave an ordinary query near Greenwich empty.
    require(hits({179.5, 9, 179.9, 11}) == std::vector<std::string>{"wrapped", "nearby"},
            "R-tree selection missed a wrapped line or lost source order");
    require(hits({-.1, 9, .1, 11}).empty(), "a wrapped envelope became a Greenwich intersection");
    require(hits({-72, 41, -70, 43}).size() == 300, "dense version selection lost records");
}

} // namespace

int main() {
    try {
        Workspace root;
        testLakeOutlines();
        testLiveDepths(root.path/"noaa-lakes-rivers"/"revision",true);
        testLiveDepths(root.path/"noaa-east"/"revision",false);
        testInlandGeography(root.path/"osea-fixture"/"revision");
        testOccludedSoundings(root.path / "occluded.tif");
        testBankInterpolation();
        testRasterScanlines(root.path);
        testSmallSpatialQuery(root.path / "small-spatial.sqlite");
        std::cout << "Normalized relief tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
