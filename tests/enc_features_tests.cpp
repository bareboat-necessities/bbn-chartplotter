/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "facade/runtime/background_loader.hpp"
#include "charts/chart_plan.hpp"
#include "charts/charts.hpp"
#include "charts/inventory_store.hpp"
#include "charts/inland_overview.hpp"
#include "charts/supporting_text.hpp"
#include "enc/basic_enc/symbols.hpp"
#include "enc/catalogue_mark_spool.hpp"
#include "enc/coverage_spool.hpp"
#include "enc/enc.hpp"
#include "enc/feature_model.hpp"
#include "enc/feature_model_codec.hpp"
#include "enc/feature_model_gdal.hpp"
#include "enc/s57_slices.hpp"
#include "portrayal/area_geometry_cache.hpp"
#include "portrayal/chart1_patterns.hpp"
#include "portrayal/chart_projection.hpp"
#include "portrayal/enc.hpp"
#include "portrayal/native_enc/detail.hpp"
#include "portrayal/point_fields.hpp"
#include "portrayal/portrayal.hpp"
#include "portrayal/portrayal_bundle.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "cache/cache_lock.hpp"
#include "core/tile_vertices.hpp"
#include "iso8211_record.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <future>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numeric>
#include <ranges>
#include <set>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <gdal_priv.h>
#include <ogrsf_frmts.h>
#include <SDL.h>
#include <sqlite3.h>
#include <sys/resource.h>
#include <sys/stat.h>

// Tests of S-101 charts, in s101_chart_tests.cpp.
void testS101Charts(const std::filesystem::path& scratch);

namespace {

using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;
using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;
using NumericFields = std::initializer_list<std::pair<const char*, double>>;
using StringListFields = std::initializer_list<std::pair<const char*, const char* const*>>;

void require(bool result, const char* message) {
    if (!result) {
        throw std::runtime_error(message);
    }
}

OGRLayer& createLayer(GDALDataset& dataset, OGRSpatialReference& srs, const char* name,
                      OGRwkbGeometryType type,
                      std::initializer_list<std::pair<const char*, OGRFieldType>> fields) {
    auto* layer = dataset.CreateLayer(name, &srs, type);
    require(layer != nullptr, "Cannot create fixture layer");
    for (const auto& [fieldName, fieldType] : fields) {
        OGRFieldDefn field(fieldName, fieldType);
        require(layer->CreateField(&field) == OGRERR_NONE, "Cannot create fixture field");
    }
    return *layer;
}

void addFeature(OGRLayer& layer, const OGRGeometry* geometry, NumericFields fields) {
    Feature feature(OGRFeature::CreateFeature(layer.GetLayerDefn()), &OGRFeature::DestroyFeature);
    if (geometry) {
        require(feature->SetGeometry(geometry) == OGRERR_NONE, "Cannot set fixture geometry");
    }
    for (const auto& [name, value] : fields) {
        feature->SetField(name, value);
    }
    require(layer.CreateFeature(feature.get()) == OGRERR_NONE, "Cannot write fixture feature");
}

void addPoint(OGRLayer& layer, double x, double north, NumericFields fields) {
    const OGRPoint point(x, north);
    addFeature(layer, &point, fields);
}

void testInlandProfile(const std::filesystem::path& workspace) {
    auto* driver = GetGDALDriverManager()->GetDriverByName("Memory");
    require(driver != nullptr, "GDAL Memory driver unavailable");
    const Dataset fixture(driver->Create("", 0, 0, 0, GDT_Unknown, nullptr), &GDALClose);
    require(fixture != nullptr, "Cannot create inland ENC fixture");
    OGRSpatialReference srs;
    srs.SetWellKnownGeogCS("WGS84");
    auto& header = createLayer(*fixture, srs, "DSID", wkbNone,
        {{"DSID_PRSP", OFTInteger}, {"DSID_PRED", OFTString}, {"DSID_INTU", OFTInteger}, {"DSPM_CSCL", OFTInteger}});
    Feature metadata(OGRFeature::CreateFeature(header.GetLayerDefn()), &OGRFeature::DestroyFeature);
    metadata->SetField("DSID_PRSP", 10);
    metadata->SetField("DSID_PRED", "2.4");
    metadata->SetField("DSID_INTU", 7);
    metadata->SetField("DSPM_CSCL", 45'000);
    require(header.CreateFeature(metadata.get()) == OGRERR_NONE, "Cannot create inland product header");
    auto& bridge = createLayer(*fixture, srs, "bridge", wkbLineString,
        {{"OBJL", OFTInteger}, {"PRIM", OFTInteger}, {"verdat", OFTInteger}, {"VERCLR", OFTReal}});
    OGRLineString span;
    span.addPoint(-80, 40);
    span.addPoint(-80, 40.01);
    addFeature(bridge, &span, {{"OBJL", 17011}, {"PRIM", 2}, {"verdat", 31}, {"VERCLR", 12}});
    auto& lock = createLayer(*fixture, srs, "lokbsn", wkbPoint,
        {{"OBJL", OFTInteger}, {"PRIM", OFTInteger}, {"horclw", OFTReal}});
    addPoint(lock, -80, 40, {{"OBJL", 17016}, {"PRIM", 1}, {"horclw", 10.5}});
    auto& unknown = createLayer(*fixture, srs, "Generic", wkbPoint, {{"OBJL", OFTInteger}, {"PRIM", OFTInteger}});
    addPoint(unknown, -80.1, 40, {{"OBJL", 17067}, {"PRIM", 1}});
    addPoint(unknown, -80.2, 40, {{"OBJL", 17199}, {"PRIM", 1}});

    auto& notices = createLayer(*fixture, srs, "notmrk", wkbPoint,
        {{"OBJL", OFTInteger}, {"PRIM", OFTInteger}, {"fnctnm", OFTInteger}, {"SCAMIN", OFTInteger}});
    addPoint(notices, -80.05, 40, {{"OBJL", 17050}, {"PRIM", 1}, {"fnctnm", 1}, {"SCAMIN", 22000}});
    auto& distances = createLayer(*fixture, srs, "dismar", wkbPoint,
        {{"OBJL", OFTInteger}, {"PRIM", OFTInteger}, {"wtwdis", OFTReal}, {"SCAMIN", OFTInteger}});
    addPoint(distances, -80.06, 40, {{"OBJL", 17004}, {"PRIM", 1}, {"wtwdis", 10.2}, {"SCAMIN", 8000}});
    auto& axis = createLayer(*fixture, srs, "wtwaxs", wkbLineString,
        {{"OBJL", OFTInteger}, {"PRIM", OFTInteger}, {"OBJNAM", OFTString}, {"SCAMIN", OFTInteger}});
    Feature route(OGRFeature::CreateFeature(axis.GetLayerDefn()), &OGRFeature::DestroyFeature);
    route->SetField("OBJL", 17051);
    route->SetField("PRIM", 2);
    route->SetField("OBJNAM", "Example River");
    route->SetField("SCAMIN", 22000);
    require(route->SetGeometry(&span) == OGRERR_NONE && axis.CreateFeature(route.get()) == OGRERR_NONE,
            "Cannot create inland waterway axis");

    require(chart::inlandWaterways(*fixture) == chart::CoveragePaths{{{-80, 40}, {-80, 40.01}}},
            "The overview must follow the waterway axis and omit the bridge and marks");
    axis.ResetReading();
    auto dataset = chart::readChartDataset(*fixture, "INLAND.000", chart::EncStandard::s57, {});
    require(chart::inlandEncProfileVersion(dataset.metadata) == "2.4" && dataset.metadata.usageBand == 7 &&
                dataset.metadata.compilationScale == 45'000,
            "Identify Inland ENC by its DSID profile and preserve inland usage and scale");
    require(dataset.features.size() == 7, "Inland features were dropped");
    const auto& spanRecord = dataset.features[0];
    require(spanRecord.type == "Bridge" && spanRecord.sourceType == "bridge" &&
                chart::portrayalAcronym(spanRecord, dataset.metadata.standard) == "BRIDGE" &&
                chart::featureAttribute(spanRecord.sourceAttributes, "verdat") &&
                chart::featureAttribute(spanRecord.attributes, "verticalDatum") &&
                chart::featureAttribute(spanRecord.attributes, "verticalClearanceFixed.verticalClearanceValue"),
            "Bridge geometry fallback must preserve its inland type, datum, and clearance");
    require(dataset.features[1].type == "LockBasin" &&
                chart::featureAttribute(dataset.features[1].attributes, "horizontalClearanceWidth"),
            "Identify lock geometry and preserve horizontal clearance width");
    require(dataset.features[2].type == "WaterwayGauge" && dataset.features[2].sourceType == "Generic" &&
                dataset.features[3].type == "InlandEncObject:17199" &&
                chart::portrayalAcronym(dataset.features[2], dataset.metadata.standard).empty() &&
                chart::portrayalAcronym(dataset.features[3], dataset.metadata.standard).empty() &&
                !dataset.features[3].geometry.empty() && chart::featureAttribute(dataset.features[3].sourceAttributes, "OBJL"),
            "Identify known Generic objects and preserve unsupported types by their original codes");

    require(dataset.features[6].type == "WaterwayAxis", "Classify Inland ENC waterway axis");
    dataset.features[6].type = "InlandEncObject:17051"; // Previously indexed cells use this placeholder.
    chart::EncCellLayout layout;
    chart::EncSceneConsumer consumer;
    unsigned emittedBand{};
    consumer.begin = [&](auto, double metresPerMm, unsigned band) {
        require(metresPerMm == 45, "Use the Inland ENC compilation scale for geometry");
        emittedBand = band;
    };
    bool notice{}, chainage{}, riverName{};
    consumer.point = [&](chart::EncPoint point) {
        const auto field = [&](chart::Field name) { return chart::get(point, name); };
        if (point.acronym == "NOTMRK") notice = field("fnctnm") == "1" && field("SCAMIN") == "22000";
        if (point.acronym == "DISMAR") chainage = field("wtwdis") == "10.2" && field("SCAMIN") == "8000";
        if (point.acronym == "NEWOBJ" && field("ENC_PLACE_CLASS") == "WTWAXS") {
            riverName = field("ENC_PLACE_NAME") == "Example River" && std::stod(std::string(field("SCAMIN"))) == 22000;
        }
    };
    consumer.sounding = [](chart::Sounding) {};
    const auto scene = chart::read_enc_streamed("INLAND.000", &layout, nullptr, {},
                                                 chart::chartRecords(dataset), workspace, consumer);
    require(scene.inland && notice && chainage && riverName,
            "Stream inland notices and chainage and label a previously indexed waterway axis at its encoded scale");
    require(emittedBand == 5 && layout.usage_band == 5 && dataset.metadata.usageBand == 7,
            "Stream a valid mesh display band while leaving the Inland ENC's own usage in the semantic model");
}

void testAnchorBerthName(const std::filesystem::path& workspace) {
    using namespace chart;
    ChartDataset dataset;
    dataset.metadata.cell = "BERTH";
    dataset.metadata.standard = EncStandard::s57;
    dataset.metadata.compilationScale = 12'000;
    dataset.metadata.usageBand = 5;
    OGRLinearRing ring;
    ring.addPoint(-71.01, 42.32);
    ring.addPoint(-71.00, 42.32);
    ring.addPoint(-71.00, 42.33);
    ring.closeRings();
    OGRPolygon polygon;
    polygon.addRing(&ring);
    auto& berth = dataset.features.emplace_back();
    berth.type = "AnchorBerth";
    berth.sourceType = "ACHBRT";
    berth.sourceId = "berth";
    berth.bounds = FeatureBounds{-71.01, 42.32, -71.00, 42.33};
    berth.geometry.resize(polygon.WkbSize());
    require(static_cast<const OGRGeometry&>(polygon).exportToWkb(wkbNDR, berth.geometry.data(), wkbVariantIso) ==
            OGRERR_NONE, "Cannot encode anchor berth");
    berth.sourceAttributes = {{"OBJNAM", std::string("Spectacle Island")}, {"PRIM", std::int64_t{3}}};
    berth.attributes.emplace_back("featureName.name", std::string("Spectacle Island"));
    auto catalogue = std::make_shared<PreparedCatalogue>();
    catalogue->rules.emplace("S100Scripting", R"(
        function CreateScaledDecimal(value, scale) return {Value = value, Scale = scale} end
        return {}
    )");
    catalogue->rules.emplace("SNDFRM04", "return {}");
    catalogue->rules.emplace("AnchorBerth", R"(
        function AnchorBerth(feature, portrayal, context)
            portrayal:AddTextInstruction('Nr Spectacle Island', 29, 24, 26220, 15)
        end
    )");
    Chart1Patterns patterns;
    patterns.geometry_portrayal = std::make_shared<S101GeometryPortrayal>(catalogue, PortrayalSettings{});
    EncCellLayout layout;
    EncSceneConsumer consumer;
    consumer.triangles = [](std::span<const ChartVertex>) {};
    consumer.lines = [](std::span<const ChartVertex>) {};
    consumer.sounding = [](Sounding) {};
    bool found = false;
    consumer.point = [&](EncPoint point) {
        for (const auto& [key, value] : point.attributes) {
            if (key == "SYMINS" && value.starts_with("TX('Nr Spectacle Island',")) found = true;
        }
    };
    read_enc_streamed("BERTH.000", &layout, &patterns, {}, chartRecords(dataset), workspace, consumer);
    require(found, "Anchor berth lost its catalogue label during polygon placement");
}

void testCommunityPlaceName(const std::filesystem::path& workspace) {
    chart::ChartDataset dataset;
    dataset.metadata.cell = "ISLAND";
    dataset.metadata.standard = chart::EncStandard::s101;
    dataset.metadata.compilationScale = 22'000;
    dataset.metadata.usageBand = 5;
    OGRLinearRing ring;
    ring.addPoint(24.95, 60.12);
    ring.addPoint(24.99, 60.12);
    ring.addPoint(24.99, 60.15);
    ring.closeRings();
    OGRPolygon island;
    island.addRing(&ring);
    chart::ChartFeature area;
    area.type = "LandArea";
    area.sourceType = "osea:LandArea";
    area.sourceId = "r1/LandArea";
    area.scaleMinimum = 119'999;
    area.bounds = chart::FeatureBounds{24.95, 60.12, 24.99, 60.15};
    area.geometry.resize(island.WkbSize());
    require(static_cast<const OGRGeometry&>(island).exportToWkb(wkbNDR, area.geometry.data(), wkbVariantIso) == OGRERR_NONE,
            "Cannot encode OSEA island");
    area.attributes.emplace_back("featureName.name", std::string("Vallisaari"));
    dataset.features.push_back(area); // Neighbouring fragment without ownership.
    area.sourceAttributes.emplace_back("osea:anchor", std::vector<std::int64_t>{249800000, 601300000});
    dataset.features.push_back(area);
    const auto add = [&](std::string type, std::string name, const OGRGeometry& shape) {
        auto feature = area;
        feature.type = type;
        feature.sourceType = "osea:" + type;
        feature.sourceId = "r2/" + type;
        feature.attributes.clear();
        feature.attributes.emplace_back("featureName.name", name);
        feature.geometry.resize(shape.WkbSize());
        require(shape.exportToWkb(wkbNDR, feature.geometry.data(), wkbVariantIso) == OGRERR_NONE, "OSEA shape");
        dataset.features.push_back(feature);
    };
    add("IslandGroup", "Illes Pitiüses", island);
    add("MooringArea", "Visitor moorings", island);
    add("AirportAirfield", "Airport", island);
    add("FortifiedStructure", "Castell", island);
    add("LandRegion", "Platja", island);
    add("Lake", "Estany", OGRPoint(24.98, 60.13));
    add("LockBasin", "Écluse", OGRPoint(24.98, 60.13));
    add("FogSignal", "", island);
    add("WindTurbine", "", island);
    OGRLineString axis;
    axis.addPoint(24.95, 60.12);
    axis.addPoint(24.99, 60.12);
    add("WindTurbine", "", axis);
    dataset.features.back().sourceType = "osea:boundary";
    dataset.features.back().sourceId = "r2/WindTurbine/boundary";
    add("SeaAreaNamedWaterArea", "Canal", axis);
    add("Lake", "Lake axis", axis);
    dataset.features.back().scaleMinimum = 19'999;
    add("UnsurveyedArea", "", island);
    dataset.features.back().scaleMinimum = 0;
    const auto water = dataset.features.size();
    for (const auto type : {"Lake", "River", "Canal", "DockArea", "LockBasin"}) add(type, "", island);
    const auto lastWaterOverlay = dataset.features.size();
    for (const auto type : {"InshoreTrafficZone", "TwoWayRoutePart", "RecommendedTrafficLanePart"}) {
        add(type, "", axis);
        dataset.features.back().scaleMinimum = 10'000'000;
    }
    add("Fairway", "Maasgeul", OGRPoint(24.98, 60.13));
    add("Fairway", "Maasgeul", axis);
    add("SpecialPurposeGeneralBeacon", "", island);
    dataset.features.back().sourceAttributes.emplace_back("man_made", std::string("lighthouse"));
    dataset.features.back().scaleMinimum = 5'000'000;
    add("SpecialPurposeGeneralBuoy", "", axis);
    add("Lake", "Estany", axis);
    dataset.features.back().sourceType = "osea:boundary";
    dataset.features.back().sourceId = "r2/Lake/boundary";
    dataset.features.back().scaleMinimum = 19'999;
    add("Crane", "Crane", axis);
    add("Building", "", island);
    const auto building = dataset.features.size();
    add("Building", "", axis);
    dataset.features.back().sourceType = "osea:boundary";
    dataset.features.back().sourceId = "r2/Building/boundary";
    for (const auto id : {"w1/Bridge", "w2/Bridge"}) {
        add("Bridge", "De Ruijterkade", axis);
        dataset.features.back().sourceId = id;
        dataset.features.back().scaleMinimum = 7999;
    }
    add("Road", "", axis);
    dataset.features.back().attributes.emplace_back("categoryOfRoad", std::int64_t{6});
    dataset.features.back().scaleMinimum = 11'999;
    add("Road", "", axis);
    dataset.features.back().sourceId = "w3/Road";
    dataset.features.back().attributes.emplace_back("categoryOfRoad", std::int64_t{2});
    dataset.features.back().scaleMinimum = 29'999;

    chart::EncCellLayout layout;
    chart::EncSceneConsumer consumer;
    std::size_t localRoad{}, majorRoad{}, lakeEdge{}, footprint{};
    std::size_t waterVertices{}, pointEquipment{};
    std::set<unsigned> routes;
    std::vector<unsigned> fairwayScales;
    const auto checkMarine = [&](const chart::ChartVertex& v) {
        if (v.source_record == water) {
            require(v.color == chart::paletteToken(chart::communityWaterPaletteIndex),
                    "Community water lost the Partially Unsurveyed token");
            ++waterVertices;
        }
        require(v.source_record <= water || v.source_record > lastWaterOverlay,
                "Thematic water painted over the community water surface");
        if (v.max_scale == 10'000'000.F) routes.insert(v.source_record);
    };
    consumer.lines = [&](std::span<const chart::ChartVertex> vertices) {
        std::ranges::for_each(vertices, checkMarine);
        localRoad += std::ranges::count(vertices, 11'999.F, &chart::ChartVertex::max_scale);
        lakeEdge += std::ranges::count(vertices, 19'999.F, &chart::ChartVertex::max_scale);
        require(std::ranges::none_of(vertices, [&](const auto& v) { return v.source_record == building + 1; }),
                "The inspection-only building boundary was drawn");
    };
    consumer.triangles = [&](std::span<const chart::ChartVertex> vertices) {
        std::ranges::for_each(vertices, checkMarine);
        majorRoad += std::ranges::count(vertices, 29'999.F, &chart::ChartVertex::max_scale);
        footprint += std::ranges::count(vertices, building, &chart::ChartVertex::source_record);
        for (const auto& v : vertices) {
            if (v.max_scale == 29'999.F) require(v.source_record == dataset.features.size(), "Road pick ID shifted");
        }
    };
    unsigned names{}, cranes{}, fogSignals{}, lockMarks{}, turbines{};
    std::vector<unsigned> crossingScales;
    std::set<std::string> coastalNames;
    consumer.point = [&](chart::EncPoint point) {
        const auto field = [&](chart::Field name) { return std::string(chart::get(point, name)); };
        if (point.acronym == "CRANES" && field("PRIM") == "1") ++cranes;
        if ((point.acronym == "BCNSPP" || point.acronym == "BOYSPP") && field("PRIM") == "1") ++pointEquipment;
        if (point.acronym == "BCNSPP") {
            require(field("PORTRAYAL_LIGHTHOUSE") == "1", "Beacon lost its lighthouse site tag");
        }
        require(point.acronym != "FAIRWY", "A fairway label point reached the surface rule");
        if (point.acronym == "FOGSIG" && field("PRIM") == "1") ++fogSignals;
        if (point.acronym == "LNDMRK" && field("PRIM") == "1") ++turbines;
        if (field("ENC_PLACE_CLASS") == "LOKBSN" && field("SYMINS") == "SY(POSGEN04,0)") ++lockMarks;
        const auto name = field("ENC_PLACE_NAME");
        if (name.empty()) return;
        if (name == "Maasgeul") {
            fairwayScales.push_back(static_cast<unsigned>(std::stod(field("SCAMIN"))));
            return;
        }
        if (name == "De Ruijterkade") {
            crossingScales.push_back(static_cast<unsigned>(std::stod(field("SCAMIN"))));
            return;
        }
        if (name != "Vallisaari") {
            require(coastalNames.insert(name).second, "Duplicate community label");
            return;
        }
        ++names;
        require(field("ENC_PLACE_CLASS") == "LNDARE" && std::stod(field("SCAMIN")) == 119999,
                "Community geography inherited the local caption scale");
    };
    consumer.sounding = [](chart::Sounding) {};
    chart::read_enc_streamed("ISLAND.osea", &layout, nullptr, {}, chart::chartRecords(dataset), workspace, consumer);
    require(names == 1, "Only the owning fragment should label the island");
    require(waterVertices == 3 && routes.size() == 3, "Missing OSEA surface or route axis");
    require(pointEquipment == 2, "Equipment on an OSM way lost its anchor");
    std::ranges::sort(fairwayScales);
    require(fairwayScales == std::vector<unsigned>{1, 119999}, "Coincident fairway labels lost spacing");
    require(lakeEdge == 2, "Draw the real lake boundary once and leave its axis label-only");
    require(footprint == 3, "The building footprint lost its fill or pick ID");
    require(turbines == 1, "A turbine footprint and its boundary must produce one point symbol");
    std::ranges::sort(crossingScales);
    require(crossingScales == std::vector<unsigned>{1, 7999}, "Coincident bridge names compete for the same label");
    require(localRoad == 2 && majorRoad == 6, "Street and major road lost their line type or visibility scale");
    require(cranes == 1 && fogSignals == 1 && lockMarks == 1 && coastalNames == std::set<std::string>{
        "Illes Pitiüses", "Visitor moorings", "Airport", "Castell", "Platja", "Estany", "Lake axis", "Canal", "Écluse"},
        "Community landmarks or water names were lost during portrayal");
}

void writeS57Feature(GDALDataset& dataset, const char* name, const OGRGeometry* geometry,
                     NumericFields fields, int edgeId = 0, StringListFields lists = {}) {
    auto* layer = dataset.GetLayerByName(name);
    require(layer != nullptr, "No S-57 fixture layer");
    Feature feature(OGRFeature::CreateFeature(layer->GetLayerDefn()), &OGRFeature::DestroyFeature);
    for (const auto& [field, value] : fields) feature->SetField(field, value);
    for (const auto& [field, value] : lists) feature->SetField(field, value);
    if (geometry) require(feature->SetGeometry(geometry) == OGRERR_NONE, "Cannot set S-57 fixture geometry");
    if (edgeId) {
        for (const auto& [field, value] : std::initializer_list<std::pair<const char*, int>>{
            {"NAME_RCNM", 130}, {"NAME_RCID", edgeId}, {"ORNT", 1}, {"USAG", 1}, {"MASK", 2},
        }) {
            feature->SetField(field, 1, &value);
        }
    }
    require(layer->CreateFeature(feature.get()) == OGRERR_NONE, "Cannot write S-57 fixture record");
}

void writeS57Node(GDALDataset& dataset, int id, const OGRPoint& point) {
    writeS57Feature(dataset, "ConnectedNode", &point, {{"RCNM", 120}, {"RCID", id}, {"RVER", 1}, {"RUIN", 1}});
}

void writeS57Edge(GDALDataset& dataset, int id, int firstNode, int lastNode, const OGRLineString& edge) {
    writeS57Feature(dataset, "Edge", &edge, {
        {"RCNM", 130}, {"RCID", id}, {"RVER", 1}, {"RUIN", 1},
        {"NAME_RCNM_0", 120}, {"NAME_RCID_0", firstNode}, {"ORNT_0", 255}, {"USAG_0", 255},
        {"TOPI_0", 1}, {"MASK_0", 255}, {"NAME_RCNM_1", 120}, {"NAME_RCID_1", lastNode},
        {"ORNT_1", 255}, {"USAG_1", 255}, {"TOPI_1", 2}, {"MASK_1", 255},
    });
}

struct ScratchDirectory {
    std::filesystem::path path;

    explicit ScratchDirectory(std::string_view prefix) {
        auto name = (std::filesystem::temp_directory_path() / (std::string(prefix) + "-XXXXXX")).string();
        require(mkdtemp(name.data()) != nullptr, "Cannot create ENC fixture directory");
        path = std::move(name);
    }
    ~ScratchDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

struct FixtureEvents {
    FixtureEvents() { require(SDL_InitSubSystem(SDL_INIT_EVENTS) == 0, "Cannot initialize ENC fixture events"); }
    ~FixtureEvents() { SDL_QuitSubSystem(SDL_INIT_EVENTS); }
};

void testS57SliceUpdates() {
    const ScratchDirectory scratch("s57-slice-updates");
    const auto base = scratch.path / "DELETED.000";
    auto update = base;
    update.replace_extension(".001");
    const auto descriptor = iso8211Record('L');
    std::string areaKey(12, '\0');
    areaKey[0] = 100;
    areaKey[1] = 7;
    areaKey[5] = 3;
    areaKey[7] = 46;
    areaKey[8] = 1; // S-57 M_COVR object class 302.
    areaKey[9] = 1;
    areaKey[11] = 1;
    std::string pointers;
    for (const unsigned char id : {1, 2, 3}) {
        std::string pointer(8, '\0');
        pointer[0] = static_cast<char>(130);
        pointer[1] = static_cast<char>(id);
        pointers += pointer;
    }
    const auto geometry = iso8211Record('D', {{"FRID", areaKey}, {"FSPT", pointers}});
    {
        std::ofstream input(base, std::ios::binary);
        input.exceptions(std::ios::failbit | std::ios::badbit);
        input << descriptor << geometry;
        for (const unsigned char id : {1, 2, 3}) {
            std::string edgeKey(8, '\0');
            edgeKey[0] = static_cast<char>(130);
            edgeKey[1] = static_cast<char>(id);
            edgeKey[5] = 1;
            edgeKey[7] = 1;
            input << iso8211Record('D', {{"VRID", edgeKey}, {"SG2D", std::string(1500, '\0')}});
        }
    }
    areaKey[9] = 2;
    areaKey[11] = 2;
    const auto deletion = iso8211Record('D', {{"FRID", areaKey}});
    {
        std::ofstream input(update, std::ios::binary);
        input.exceptions(std::ios::failbit | std::ios::badbit);
        input << descriptor << deletion;
    }
    const auto contents = [](const std::filesystem::path& path) {
        std::ifstream input(path, std::ios::binary);
        require(static_cast<bool>(input), "Cannot read S-57 fixture slice");
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    const auto checkDeletion = [&](const std::filesystem::path& slice) {
        auto updateSlice = slice;
        updateSlice.replace_extension(".001");
        require(contents(slice) == descriptor + geometry && contents(updateSlice) == descriptor + deletion,
                "A deleted S-57 root must preserve update validation without its geometry closure");
    };
    constexpr auto budget = 24 * 1024;
    bool checked = false;
    chart::visitS57Slices(base, scratch.path, budget, {}, [&](const auto& slice, const auto& selected) {
        if (selected(100, 7)) {
            checkDeletion(slice);
            checked = true;
        }
    });
    require(checked, "The deleted S-57 root was skipped during update validation");
    bool checkedCoverage = false;
    chart::visitS57InventorySlices(base, scratch.path, budget, {}, [&](const auto& slice, auto pass) {
        if (pass == chart::S57InventoryPass::coverage) {
            checkDeletion(slice);
            checkedCoverage = true;
        }
        return false;
    });
    require(checkedCoverage, "The deleted S-57 coverage root was skipped during update validation");
}

void testEmptyS57ReuseRecord() {
    const ScratchDirectory scratch("s57-empty-reuse");
    const auto base = scratch.path / "REUSE.000";
    {
        std::ofstream input(base, std::ios::binary);
        input << iso8211Record('L') << iso8211Record('R') << 'x';
    }
    std::stop_source stop;
    // A future parsing regression must fail this test without growing the
    // temporary SQLite file indefinitely.
    const std::jthread watchdog([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        stop.request_stop();
    });
    try {
        chart::visitS57Slices(base, scratch.path, 64 * 1024, stop.get_token(), [](const auto&, const auto&) {});
    } catch (const std::runtime_error& error) {
        require(std::string_view(error.what()).starts_with("Invalid ISO 8211"),
                "A zero-length S-57 reuse record did not fail promptly");
        return;
    }
    throw std::runtime_error("An invalid S-57 reuse record was accepted");
}

void testInlandLineScale() {
    auto* driver = GetGDALDriverManager()->GetDriverByName("Memory");
    require(driver != nullptr, "GDAL Memory driver unavailable");
    const Dataset fixture(driver->Create("", 0, 0, 0, GDT_Unknown, nullptr), &GDALClose);
    require(fixture != nullptr, "Cannot create inland line scale fixture");
    OGRSpatialReference srs;
    srs.SetWellKnownGeogCS("WGS84");
    auto& contour = createLayer(*fixture, srs, "DEPCNT", wkbLineString,
        {{"PRIM", OFTInteger}, {"VALDCO", OFTReal}});
    OGRLineString line;
    line.addPoint(-80, 40);
    line.addPoint(-79.99, 40);
    addFeature(contour, &line, {{"PRIM", 2}, {"VALDCO", 10}});
    auto dataset = chart::readChartDataset(*fixture, "INLAND.000", chart::EncStandard::s57, {});
    dataset.metadata.sourceAttributes = {{"DSID_PRSP", std::int64_t{10}}, {"DSID_PRED", std::string("2.4")}};
    const chart::Chart1Patterns patterns;
    chart::PortrayalSettings settings;
    settings.safety_contour = 10;
    const auto width = [&] {
        const ScratchDirectory scratch("inland-line-scale");
        std::vector<chart::ChartVertex> vertices;
        chart::EncCellLayout layout;
        chart::EncSceneConsumer consumer;
        consumer.triangles = [&](auto batch) { vertices.insert(vertices.end(), batch.begin(), batch.end()); };
        consumer.point = [](chart::EncPoint) {};
        consumer.sounding = [](chart::Sounding) {};
        const auto scene = chart::read_enc_streamed("INLAND.000", &layout, &patterns, settings,
                                                   chart::chartRecords(dataset), scratch.path, consumer);
        require(scene.compilation_scale == dataset.metadata.compilationScale &&
                    layout.metres_per_mm * 1000 == dataset.metadata.compilationScale,
                "Adjusting the line scale must preserve the chart's declared compilation scale");
        require(vertices.size() == 6, "The fixture must emit a single stroked contour segment");
        return std::hypot(vertices[0].x - vertices[1].x, vertices[0].y - vertices[1].y);
    };

    dataset.metadata.compilationScale = 14'000;
    const auto detailed = width();
    dataset.metadata.compilationScale = 1'000'000;
    require(std::abs(width() - detailed) < 0.01 && std::abs(detailed - 8.96) < 0.01,
            "A coarse Inland ENC compilation scale must not enlarge the painted stroke");
    dataset.metadata.sourceAttributes.clear();
    require(std::abs(width() - 640) < 0.01, "Marine ENC strokes must retain their existing scale");
}

void testViewportSafety(chart::ChartSources sources, const std::filesystem::path& secondCell, chart::Bounds bounds,
                        chart::WorkerPool& workers, bool benchmark) {
    const FixtureEvents events;
    std::filesystem::copy_file(sources.localInputs.front(), secondCell);
    sources.localInputs.push_back(secondCell);
    sources.resources = std::make_shared<chart::ResourceManager>();
    // This fixture gates the sole worker. Cache warming has its own test.
    chart::BackgroundLoader loader(workers, sources, true, false, 16, /*warmCachedMeshes=*/false);
    const auto await = [&](const auto& predicate) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            if (auto update = loader.take(); update && predicate(*update)) return;
            SDL_Event event{};
            SDL_WaitEventTimeout(&event, 100);
        }
        throw std::runtime_error("Viewport safety fixture did not reach the expected state");
    };
    auto view = chart::noaaViewport({bounds.center(), 10}, {800, 600});
    loader.requestViewport(view);
    std::set<std::string> resident;
    await([&](const chart::LoadUpdate& update) {
        for (const auto& chart : update.charts) resident.insert(chart.id());
        return resident.size() == 2;
    });
    // The same camera must reselect when the source switches change, even
    // with both cells already resident. No safety generation is needed.
    auto providers = sources.selectedProviders();
    providers.set(chart::ChartProvider::local, false);
    loader.requestViewport(view, providers);
    await([](const chart::LoadUpdate& update) {
        return update.desired && update.desired->charts.empty() && update.desired->unavailable.empty();
    });
    providers.set(chart::ChartProvider::local, true);
    loader.requestViewport(view, providers);
    await([&](const chart::LoadUpdate& update) {
        return update.desired && update.desired->charts.size() == resident.size() &&
            std::ranges::all_of(update.desired->charts, [&](const auto& id) { return resident.contains(id); });
    });
    std::size_t frameChecks{};
    const auto request = [&](std::uint64_t revision, double contour) {
        chart::SafetyConfiguration configuration{revision, sources.portrayal};
        configuration.portrayal.safety_depth = 7;
        configuration.portrayal.safety_contour = contour;
        loader.requestSafety(configuration, view);
    };
    const auto receive = [&](std::uint64_t revision, double contour, std::string_view phase) {
        const auto start = std::chrono::steady_clock::now();
        await([&](const chart::LoadUpdate& update) {
            if (!update.safety || update.safety->requested.revision != revision) return false;
            const auto& status = *update.safety;
            if (status.state == chart::SafetyPreparationState::failed) {
                const auto failure = !status.error.empty() ? status.error : status.unavailable.begin()->second;
                throw std::runtime_error("Viewport safety fixture failed: " + failure);
            }
            if (status.state == chart::SafetyPreparationState::pending) {
                ++frameChecks;
                require(std::ranges::none_of(update.charts, [&](const auto& chart) {
                    return chart.portrayalRevision == revision;
                }), "A pending profile sent replacement charts to the viewer");
                return false;
            }
            require(status.effective.revision == revision && status.prepared == 2 && update.charts.size() == 2 &&
                    update.retiredCells.size() == 2 && update.desired && view.meshViewport &&
                    update.desired->meshViewport == view.meshViewport->required && update.desired->quilt == view.quilt &&
                    std::ranges::all_of(update.charts, [&](const auto& chart) {
                        return chart.portrayalRevision == revision && resident.contains(chart.id()) &&
                               chart.safetyPortrayal == chart::CellSafetyPortrayal{7, contour, 10};
                    }), "The viewer did not receive one consistent replacement of both visible charts");
            if (benchmark) {
                struct rusage process{};
                getrusage(RUSAGE_SELF, &process);
                const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
                std::cout << "safety " << phase << " prepare_ms=" << status.elapsed.count()
                          << " handoff_ms=" << elapsed.count()
                          << " peak_managed_cpu_bytes=" << sources.resources->snapshot().peakCpuBytes
                          << " peak_rss_kib=" << process.ru_maxrss << '\n';
            }
            return true;
        });
    };
    request(1, 8);
    receive(1, 8, "cold");
    request(2, 9);
    receive(2, 9, "alternate");
    request(3, 8);
    receive(3, 8, "warm");
    if (benchmark) std::cout << "safety pending_updates=" << frameChecks << '\n';
    if (!benchmark) {
        const auto interrupt = [&](std::uint64_t revision, double contour, const auto& change) {
            std::promise<void> entered, release;
            auto gate = release.get_future();
            auto blocked = workers.submit(chart::Priority::visibleChart, [&] {
                entered.set_value();
                gate.wait();
            });
            entered.get_future().wait();
            try {
                request(revision, contour);
                await([&](const chart::LoadUpdate& update) {
                    return update.safety && update.safety->requested.revision == revision &&
                           update.safety->state == chart::SafetyPreparationState::pending;
                });
                change();
            } catch (...) {
                release.set_value();
                blocked.get();
                throw;
            }
            release.set_value();
            blocked.get();
        };
        interrupt(4, 6, [&] {
            loader.requestViewport(chart::noaaViewport({bounds.center(), 12}, {800, 600}));
            view = chart::noaaViewport({bounds.center(), 10, 30, 20}, {800, 600});
            request(5, 7);
        });
        receive(5, 7, "superseding");

        chart::SafetyConfiguration invalid{6, sources.portrayal};
        invalid.portrayal.two_shades = false;
        invalid.portrayal.shallow_contour = 20;
        invalid.portrayal.safety_contour = 7;
        loader.requestSafety(invalid, view);
        await([](const chart::LoadUpdate& update) {
            if (!update.safety || update.safety->requested.revision != 6 ||
                update.safety->state == chart::SafetyPreparationState::pending) return false;
            const auto& status = *update.safety;
            require(status.state == chart::SafetyPreparationState::failed && status.effective.revision == 5 &&
                    !status.error.empty() && update.charts.empty() && update.retiredCells.empty(),
                    "A failed viewer preparation replaced the last effective safety profile");
            return true;
        });
        request(7, 8);
        receive(7, 8, "recovery after failure");
        interrupt(8, 7.5, [&] {
            auto choice = std::make_shared<chart::ChartQuilt>();
            choice->reference = *resident.begin();
            view.quilt = std::move(choice);
            loader.requestViewport(view);
        });
        receive(8, 7.5, "piano change without a superseding safety revision");
    }
}

void cacheNoaaFixture(const std::filesystem::path& base, const std::filesystem::path& directory,
                     const std::string& cell, std::string_view supportingText = {}) {
    auto* archive = CPLCreateZip((directory / (cell + ".zip")).c_str(), nullptr);
    require(archive != nullptr, "Cannot create a NOAA ZIP fixture");
    std::ifstream input(base, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    bool written = !bytes.empty() &&
        CPLCreateFileInZip(archive, (cell + ".000").c_str(), nullptr) == CE_None &&
        CPLWriteFileInZip(archive, bytes.data(), static_cast<int>(bytes.size())) == CE_None &&
        CPLCloseFileInZip(archive) == CE_None;
    if (written && !supportingText.empty()) {
        written = CPLCreateFileInZip(archive, (cell + ".TXT").c_str(), nullptr) == CE_None &&
            CPLWriteFileInZip(archive, supportingText.data(), static_cast<int>(supportingText.size())) == CE_None &&
            CPLCloseFileInZip(archive) == CE_None;
    }
    require(CPLCloseZip(archive) == CE_None && written, "Cannot write the NOAA ZIP fixture");
}

void testInlandOverviewRefresh() {
    namespace fs = std::filesystem;
    using namespace chart;
    const ScratchDirectory scratch("inland-overview");
    const auto directory = scratch.path / "providers/usace/packages";
    fs::create_directories(directory);
    const auto base = scratch.path / "U37TEST1.000";
    auto* driver = GetGDALDriverManager()->GetDriverByName("S57");
    require(driver != nullptr, "GDAL S-57 driver unavailable");
    {
        const Dataset dataset(driver->Create(base.c_str(), 0, 0, 0, GDT_Unknown, nullptr), &GDALClose);
        require(dataset != nullptr, "Cannot create USACE overview fixture");
        writeS57Node(*dataset, 1, OGRPoint(-80, 40));
        writeS57Node(*dataset, 2, OGRPoint(-79.98, 40));
        OGRLineString edge;
        edge.addPoint(-79.99, 40.005);
        writeS57Edge(*dataset, 1, 1, 2, edge);
        writeS57Feature(*dataset, "RECTRC", nullptr,
            {{"RCID", 1}, {"PRIM", 2}, {"GRUP", 2}, {"OBJL", 109}, {"RVER", 1},
             {"FIDN", 1}, {"FIDS", 1}, {"AGEN", 540}}, 1);
    }
    InlandOverview overview;
    ChartProviderSelection providers{0};
    providers.set(ChartProvider::usace, true);
    ChartQuilt quilt;
    ResourceManager resources;
    const auto scan = [&](bool force = false) {
        return overview.refresh(scratch.path, providers, &quilt, force, {}, &resources).paths;
    };
    require(scan(true) == CoveragePaths{}, "An empty cache must not draw speculative lines");
    cacheNoaaFixture(base, directory, "U37TEST1");
    auto busy = resources.tryReserve(ResourceKind::preparation, resources.snapshot().budget.temporaryBytes);
    const auto blocked = overview.refresh(scratch.path, providers, &quilt, false, {}, &resources);
    require(busy && blocked.paths == CoveragePaths{} && blocked.deferred && !blocked.more,
            "Retry a blocked overview later without spinning or declaring it ready");
    busy.reset();
    const auto paths = scan();
    require(paths && paths->size() == 1 && paths->front().size() == 3 &&
            std::abs(paths->front()[1].latitude - 40.005) < 1e-6,
            "A stationary camera should see the bend from a newly arrived USACE package");
    require(!scan(), "Unchanged archives should not trigger another upload");
    quilt.hidden.insert("usace:U37TEST1");
    require(scan(true) == CoveragePaths{}, "Hidden charts should not contribute to the overview");
    quilt.hidden.clear();
    require(scan(true) == paths, "Showing a chart should restore its lines");
    fs::remove(directory / "U37TEST1.zip");
    require(scan() == CoveragePaths{}, "Removing a package should retire the old lines");
}

void testExplicitPreparationChecksDownloadAlias(const std::filesystem::path& base, chart::WorkerPool& workers) {
    namespace fs = std::filesystem;
    const ScratchDirectory scratch("updated-download-alias");
    const auto directory = scratch.path / "noaa";
    const std::string cell = "US5TEST1";
    const auto archive = directory / (cell + ".zip");
    fs::create_directories(directory);
    cacheNoaaFixture(base, directory, cell);

    chart::ChartSources sources;
    sources.cacheDirectory = scratch.path;
    sources.offline = true;
    chart::ChartLoader loader(workers);
    const auto prepare = [&](bool explicitSweep) {
        sources.meshRequest.verifyFrames = explicitSweep;
        bool finished = false;
        loader.warmCached(sources, {}, std::span(&cell, 1), [&](const auto& id, std::exception_ptr failure) {
            if (failure) std::rethrow_exception(failure);
            finished = (id == cell);
        }, {});
        require(finished, "Cannot prepare the downloaded alias fixture");
    };
    prepare(true);
    chart::InventoryStore inventory(scratch.path / "chart-inventory.sqlite");
    const auto installedFingerprint = [&] {
        const auto installed = inventory.active("installed", cell, /*includeCoverage=*/false);
        require(installed && !installed->generationManifest.empty(), "No installed NOAA generation");
        return installed->cell.fingerprint;
    };
    const auto original = installedFingerprint();
    {
        chart::ChartMeshRequest request;
        const chart::Bounds world{-chart::worldWidth, -chart::worldWidth, chart::worldWidth, chart::worldWidth};
        request.viewport = chart::ChartPageRequest{world, world, 1};
        const auto hit = loader.readPreparedPage(sources, cell, request, {});
        require(hit && !hit->tiles.empty() && loader.isCurrentGeneration(*hit),
                "Zoom prediction did not reuse the active prepared NOAA mesh");
        std::stop_source stopped;
        stopped.request_stop();
        require(!loader.readPreparedPage(sources, cell, request, stopped.get_token()),
                "A cancelled prediction delivered geometry");
        auto mesh = scratch.path / inventory.active("installed", cell, false)->generationManifest;
        mesh.replace_extension(".mesh");
        require(fs::remove(mesh), "Cannot remove the scratch portrayal");
        require(!loader.readPreparedPage(sources, cell, request, {}) && !fs::exists(mesh) &&
                installedFingerprint() == original,
                "A speculative cache miss must not rebuild or republish the chart");
        prepare(false);
        require(fs::is_regular_file(mesh), "Normal preparation should still repair a missing mesh");
    }
    fs::remove(archive);
    cacheNoaaFixture(base, directory, cell, "Revised supporting text");
    prepare(false);
    require(installedFingerprint() == original, "A background sweep replaced the active NOAA generation");
    prepare(true);
    require(installedFingerprint() != original, "Explicit preparation ignored the changed raw NOAA archive");
}

void testMixedProviderOverview(const std::filesystem::path& base, chart::WorkerPool& workers) {
    const ScratchDirectory cache("mixed-provider-overview");
    const auto noaa = cache.path / "noaa";
    std::filesystem::create_directories(noaa);
    std::ofstream(noaa / "catalog-v1.txt") << "NOAA-ENC-COVERAGE-1 1\nUS1TEST1 -1 -1 1 1\n";
    cacheNoaaFixture(base, noaa, "US1TEST1");
    chart::ChartSources sources;
    sources.cacheDirectory = cache.path;
    sources.area = chart::ChartArea{-10, -15, 10, 15};
    sources.areaView = chart::ChartViewport{*sources.area, 1};
    sources.providers = {chart::ChartProvider::usace};
    sources.providerCatalogue = std::make_shared<chart::ProviderCatalogue>();
    sources.offline = true;
    std::vector<std::string> cells;
    chart::streamCharts(sources, [&](chart::Chart entry) { cells.emplace_back(entry.id()); }, {}, {}, &workers);
    require(cells == std::vector<std::string>{"US1TEST1"},
            "Suppressing inland charts on an overview must preserve cached NOAA selection");
}

void testPinnedProviderSwitch(const std::filesystem::path& base, chart::WorkerPool& workers) {
    using namespace chart;
    const FixtureEvents events;
    const ScratchDirectory cache("pinned-provider");
    std::filesystem::create_directories(cache.path / "noaa");
    cacheNoaaFixture(base, cache.path / "noaa", "US5TEST1");
    ChartSources sources;
    sources.cacheDirectory = cache.path;
    sources.offline = true;
    sources.noaaCells = {"US5TEST1"};
    BackgroundLoader loader(workers, sources, true, true, 16, /*warmCachedMeshes=*/false);
    const auto await = [&](const auto& ready) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            if (auto update = loader.take(); update && ready(*update)) return;
            SDL_Event event{};
            SDL_WaitEventTimeout(&event, 10);
        }
        throw std::runtime_error("Timed out switching the pinned NOAA provider");
    };
    await([](const LoadUpdate& update) { return !update.charts.empty(); });
    auto selection = sources.selectedProviders();
    const ChartViewport view{{-10, -15, 10, 15}, 1};
    // There is no publisher catalogue. Only the pin can restore this chart.
    for (const bool show : {false, true}) {
        selection.set(ChartProvider::noaa, show);
        loader.requestViewport(view, selection);
        await([&](const LoadUpdate& update) {
            if (!update.desired) return false;
            const auto expected = show ? sources.noaaCells : std::vector<std::string>{};
            require(update.desired->charts == expected && update.desired->pinned == expected,
                    "A provider switch lost or exposed a pinned chart");
            return true;
        });
    }
}

void testLocalChartInsideCache(const std::filesystem::path& base, chart::WorkerPool& workers) {
    namespace fs = std::filesystem;
    // Extracted archives are local charts that live inside the cache.
    const ScratchDirectory scratch("local-inside-cache");
    chart::ChartSources sources;
    sources.cacheDirectory = scratch.path / "cache";
    const auto input = sources.cacheDirectory / "source_cache" / "archives" / "fixture" / "data" / "INSIDE.000";
    fs::create_directories(input.parent_path());
    fs::copy_file(base, input);
    sources.localInputs = {input};
    sources.offline = true;
    const auto load = [&](const fs::path& cache, const fs::path& chart) {
        sources.cacheDirectory = cache;
        sources.localInputs = {chart};
        chart::ChartLoader loader(workers);
        std::optional<chart::Chart> loaded;
        loader.stream(sources, [&](chart::Chart chart) { loaded = std::move(chart); }, {}, {});
        require(loaded && loaded->generation, "Could not load a local chart stored inside the cache");
        require(loader.isCurrentGeneration(*loaded), "A local chart inside the cache lost its installed generation");
        return chart::InventoryStore(cache / "chart-inventory.sqlite").installedGenerations().size();
    };
    const auto original = sources.cacheDirectory;
    require(load(original, input) == 1, "Could not install a local chart stored inside the cache");
    // A copy of the cache keeps the chart's key, and its installed generation.
    const auto copy = scratch.path / "copy";
    fs::copy(original, copy, fs::copy_options::recursive);
    const auto copied = copy / input.lexically_relative(original);
    require(load(copy, copied) == 1, "A copied cache installed its local chart again");
    // The original chart is now outside the copy, and a chart of its own.
    require(load(copy, input) == 2, "A local chart outside the copy took the copied chart's generation");
}

void testExplicitSafetyDefaultsReuseMesh(const std::filesystem::path& base, chart::WorkerPool& workers) {
    namespace fs = std::filesystem;
    for (const auto& [name, depth, contour, twoShades] :
         {std::tuple{"ordinary.000", 30, 30, false}, std::tuple{"AA4C1XMS.000", 8, 10, false}}) {
        const ScratchDirectory scratch("default-safety-mesh");
        const auto input = scratch.path / name;
        fs::copy_file(base, input);
        chart::ChartSources sources;
        sources.cacheDirectory = scratch.path / "cache";
        sources.localInputs = {input};
        sources.offline = true;
        sources.meshRequest.verifyFrames = true;
        chart::ChartLoader loader(workers);
        const auto load = [&](double expectedDepth) {
            bool delivered = false;
            loader.stream(sources, [&](chart::Chart loaded) {
                require(loaded.safetyPortrayal && loaded.safetyPortrayal->depth == expectedDepth &&
                            loaded.safetyPortrayal->requestedContour == contour,
                        "A reused mesh must report the exact requested safety settings");
                delivered = true;
            }, {}, {});
            require(delivered, "Could not load the default safety fixture");
        };
        const auto meshes = [&] {
            std::vector<fs::path> found;
            for (const auto& entry : fs::recursive_directory_iterator(sources.cacheDirectory / "dataset-generations")) {
                if (entry.path().extension() == ".mesh") found.push_back(entry.path());
            }
            return found;
        };

        load(depth);
        const auto initial = meshes();
        require(initial.size() == 1, "Could not prepare the initial default safety mesh");
        const auto mesh = initial.front();
        const auto witness = scratch.path / "initial-mesh";
        fs::create_hard_link(mesh, witness);
        sources.portrayal.two_shades = twoShades;
        load(depth);
        require(meshes().size() == 1 && fs::equivalent(mesh, witness),
                "Explicit default depth shades must reuse the prepared mesh");
        sources.portrayal.safety_depth = depth;
        sources.portrayal.safety_contour = contour;
        load(depth);
        require(meshes().size() == 1 && fs::equivalent(mesh, witness),
                "Explicit default safety settings must reuse the prepared mesh");

        // The compact key combines the canonical profile with the member
        // selector. Switching back to implicit defaults must reuse the file.
        const auto selector = chart::encSourcesFingerprint({}, {});
        const auto digest = chart::encSourcesFingerprint({}, {}, chart::BasicSymbols::get().configuration() + ":" + selector);
        require(mesh.filename() == digest + ".mesh" && mesh.parent_path().filename() == "m",
                "The mesh filename lost the canonical configuration or archive selector");
        sources.portrayal = {};
        load(depth);
        require(meshes().size() == 1 && fs::equivalent(mesh, witness),
                "Switching to implicit defaults must reuse the same compact mesh");

        sources.portrayal.two_shades = !twoShades;
        load(depth);
        require(meshes().size() == 2 && fs::equivalent(mesh, witness),
                "An actual change in the depth shade count must prepare a distinct portrayal");

        sources.portrayal = {};
        sources.portrayal.safety_depth = depth + 1;
        load(depth + 1);
        require(meshes().size() == 3, "A different safety depth must prepare a distinct portrayal");
    }
}

void testCachedRemoteBypassesDownload(const std::filesystem::path& base, chart::WorkerPool& workers) {
    const ScratchDirectory scratch("cached-remote-first");
    const auto noaa = scratch.path / "noaa";
    std::filesystem::create_directories(noaa);
    cacheNoaaFixture(base, noaa, "US5CACH1");

    chart::ChartSources sources;
    sources.cacheDirectory = scratch.path;
    sources.noaaCells = {"US5CACH1"};
    sources.offline = true;
    sources.downloadJobs = 1;
    chart::ChartLoader loader(workers);
    bool installed = false;
    loader.stream(sources, [&](chart::Chart entry) { installed = entry.generation && !entry.tiles.empty(); }, {}, {});
    require(installed, "Cannot prepare the initial cached ENC fixture");

    sources.offline = false;
    sources.refreshCachedCells = false;
    sources.noaaCells = {"US5COLD1", "US5CACH1"};
    // Keep the sole downloader busy without an external HTTP dependency.
    const chart::CacheLock blockedDownload(noaa / "US5COLD1.zip.lock", {});
    const auto attempt = [&] {
        std::stop_source stop;
        std::condition_variable_any changed;
        std::mutex mutex;
        std::jthread deadline([&](std::stop_token finished) {
            std::unique_lock lock(mutex);
            changed.wait_for(lock, finished, std::chrono::seconds(3), [] { return false; });
            if (!finished.stop_requested()) stop.request_stop();
        });
        std::string first;
        loader.stream(sources, [&](chart::Chart entry) {
            first = entry.id();
            stop.request_stop();
        }, {}, stop.get_token());
        deadline.request_stop();
        require(first == "US5CACH1", "An installed ENC waited behind a blocked cold download");
    };
    attempt();
    std::filesystem::remove(noaa / "US5CACH1.zip");
    attempt();
}

void testIdlePreparesCachedEnc(const std::filesystem::path& base, chart::Bounds bounds, chart::WorkerPool& workers) {
    using namespace chart;
    namespace fs = std::filesystem;
    const FixtureEvents events;
    const ScratchDirectory scratch("idle-enc-cache");
    const auto cache = scratch.path / "cache";
    const auto noaa = cache / "noaa";
    fs::create_directories(noaa);

    const auto remoteBase = scratch.path / "US5DIST1.000";
    {
        auto* driver = GetGDALDriverManager()->GetDriverByName("S57");
        require(driver != nullptr, "GDAL S-57 driver unavailable");
        const Dataset fixture(driver->Create(remoteBase.c_str(), 0, 0, 0, GDT_Unknown, nullptr), &GDALClose);
        require(fixture != nullptr, "Cannot create the distant ENC fixture");
        writeS57Node(*fixture, 1, OGRPoint(100, -25));
        writeS57Node(*fixture, 2, OGRPoint(100.02, -25));
        OGRLineString edge;
        edge.addPoint(100.01, -24.995);
        writeS57Edge(*fixture, 1, 1, 2, edge);
        writeS57Feature(*fixture, "DEPCNT", nullptr, {
            {"RCID", 1}, {"PRIM", 2}, {"GRUP", 2}, {"OBJL", 43}, {"RVER", 1},
            {"FIDN", 1}, {"FIDS", 1}, {"AGEN", 540}, {"VALDCO", 10},
        }, 1);
    }
    std::ofstream(noaa / "catalog-v1.txt") << "NOAA-ENC-COVERAGE-1 2\n"
        "US5NEAR1 -0.1 -0.1 0.1 0.1\n"
        "US5DIST1 99.9 -25.1 100.1 -24.9\n";
    cacheNoaaFixture(base, noaa, "US5NEAR1");
    cacheNoaaFixture(remoteBase, noaa, "US5DIST1");
    cacheNoaaFixture(remoteBase, noaa, "US5CACH1");

    ChartSources sources;
    sources.cacheDirectory = cache;
    sources.offline = true;
    sources.prefetchNm = 0;
    sources.resources = std::make_shared<ResourceManager>();
    InventoryStore store(cache / "chart-inventory.sqlite");
    const auto preparedMesh = [&](std::string_view cell) -> fs::path {
        const auto revision = store.active("installed", cell, /*includeCoverage=*/false);
        if (!revision || revision->generationManifest.empty()) return {};
        auto mesh = cache / revision->generationManifest;
        mesh.replace_extension(".mesh");
        return fs::is_regular_file(mesh) ? mesh : fs::path{};
    };
    const auto await = [&](BackgroundLoader& loader, std::string_view visible, const auto& idle,
                           const char* timeout) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        bool rendered = false;
        const auto takeCharts = [&] {
            if (auto update = loader.take()) {
                require(update->error.empty(), update->error.c_str());
                for (const auto& chart : update->charts) {
                    require(chart.id() == visible && !chart.tiles.empty(), "Idle preparation handed off a nonvisible ENC");
                    rendered = true;
                }
            }
        };
        while (std::chrono::steady_clock::now() < deadline) {
            takeCharts();
            if (const bool settled = idle(); rendered && settled) {
                takeCharts(); // Catch any final handoff staged before the worker became idle.
                return;
            }
            SDL_Event event{};
            SDL_WaitEventTimeout(&event, 10);
        }
        throw std::runtime_error(timeout);
    };
    {
        BackgroundLoader loader(workers, sources, true, false, 16);
        const auto request = [&](int offset) {
            auto center = bounds.center();
            center.x += offset * 30;
            loader.requestViewport(noaaViewport({center, 5}, {800, 600}));
            return std::chrono::steady_clock::now();
        };
        int movement = 0;
        auto lastMove = request(movement);
        await(loader, "US5NEAR1", [&] {
            const auto elapsed = std::chrono::steady_clock::now() - lastMove;
            const bool distantReady = !preparedMesh("US5DIST1").empty();
            const bool uncataloguedReady = !preparedMesh("US5CACH1").empty();
            if (movement < 4 || elapsed < std::chrono::milliseconds(650)) {
                require(!distantReady && !uncataloguedReady, "A single worker warmed offscreen meshes during navigation");
                if (movement < 4 && elapsed >= std::chrono::milliseconds(180)) lastMove = request(++movement);
                return false;
            }
            return distantReady && uncataloguedReady && loader.activity() == Activity::idle;
        }, "Idle loading did not persist both distant and uncatalogued cached NOAA meshes");
    }
    const auto distantMesh = preparedMesh("US5DIST1");
    const auto witness = scratch.path / "first-distant.mesh";
    fs::create_hard_link(distantMesh, witness);
    {
        BackgroundLoader loader(workers, sources, true, false, 16);
        const auto remoteView = noaaViewport({mercator(100.01, -24.997), 5}, {800, 600});
        loader.requestViewport(remoteView);
        await(loader, "US5DIST1", [&] {
            return loader.activity() == Activity::idle;
        }, "Reopening the distant view did not load the previously prepared ENC");
    }
    require(fs::equivalent(distantMesh, witness), "Reopening the distant view rebuilt its prepared mesh");

    {
        cacheNoaaFixture(remoteBase, noaa, "US5PINN1");
        auto pinnedSources = sources;
        pinnedSources.noaaCells = {"US5PINN1"};
        std::optional<CacheLock> held(std::in_place, noaa / "US5PINN1.zip.lock", std::stop_token{});
        BackgroundLoader loader(workers, pinnedSources, true, true, 16, /*warmCachedMeshes=*/false);
        loader.requestViewport(noaaViewport({bounds.center(), 5}, {800, 600}));
        await(loader, "US5NEAR1", [&] { return loader.activity() == Activity::background; },
              "A blocked pinned ENC kept the visible chart from completing");
        auto center = bounds.center();
        center.x += 30;
        loader.requestViewport(noaaViewport({center, 5}, {800, 600}));
        held.reset();

        const auto quiet = std::chrono::steady_clock::now() + std::chrono::milliseconds(650);
        const auto deadline = quiet + std::chrono::seconds(4);
        while (preparedMesh("US5PINN1").empty() && std::chrono::steady_clock::now() < deadline) {
            SDL_Event event{};
            SDL_WaitEventTimeout(&event, 10);
        }
        require(!preparedMesh("US5PINN1").empty(), "The pinned ENC did not prepare after the camera settled");
        require(std::chrono::steady_clock::now() >= quiet, "The offscreen pinned ENC was prepared during navigation");
    }

    WorkerPool concurrent(2, sources.resources);
    if (concurrent.size() < 2) return;
    cacheNoaaFixture(remoteBase, noaa, "US5AWAIT");
    std::optional<CacheLock> held(std::in_place, noaa / "US5AWAIT.zip.lock", std::stop_token{});
    BackgroundLoader loader(concurrent, sources, true, false, 16);
    loader.requestViewport(noaaViewport({bounds.center(), 5}, {800, 600}));
    await(loader, "US5NEAR1", [&] {
        return loader.activity() == Activity::background && concurrent.snapshot().running > 0;
    }, "The independent cached ENC sweep did not start");
    loader.requestViewport(noaaViewport({mercator(100.01, -24.997), 5}, {800, 600}));
    await(loader, "US5DIST1", [] { return true; }, "A blocked background cache job stalled a prepared distant view");
    require(fs::equivalent(distantMesh, witness), "The cached mesh changed after the in-session jump");
    // The obsolete job must leave the pool even with its lock still held.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(750);
    while (concurrent.snapshot().running && std::chrono::steady_clock::now() < deadline) SDL_Delay(5);
    require(!concurrent.snapshot().running, "A viewport change left cached work blocked in the pool");
    held.reset();
    const auto resumed = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (preparedMesh("US5AWAIT").empty()) {
        require(std::chrono::steady_clock::now() < resumed, "Interrupted cached preparation did not resume");
        SDL_Delay(20);
    }
}

void testGeometryScale(bool safetyBenchmark = false) {
    struct TempCell {
        const std::filesystem::path path = std::string(CPLGenerateTempFilename("feature-scale")) + ".000";
        ~TempCell() { VSIUnlink(path.c_str()); }
    } cell;
    constexpr int denominator = 23'000;
    {
        auto* driver = GetGDALDriverManager()->GetDriverByName("S57");
        require(driver != nullptr, "GDAL S-57 driver unavailable");
        const char* options[]{"S57_CSCL=14000", nullptr};
        const Dataset dataset(driver->Create(cell.path.c_str(), 0, 0, 0, GDT_Unknown, options), &GDALClose);
        require(dataset != nullptr, "Cannot create S-57 scale cell");
        writeS57Node(*dataset, 1, OGRPoint(0.0, 0.0));
        writeS57Node(*dataset, 2, OGRPoint(0.02, 0.0));
        // Make the small budget split the record stream and put some RCIDs
        // in the opposite order from their binary file positions.
        for (int id = 40; id > 2; --id) writeS57Node(*dataset, id, OGRPoint(0.0, 0.0));
        OGRLineString edge;
        edge.addPoint(0.01, 0.005);
        writeS57Edge(*dataset, 1, 1, 2, edge);
        edge.empty();
        edge.addPoint(0.02, 0.0);
        edge.addPoint(0.02, 0.02);
        edge.addPoint(0.0, 0.02);
        writeS57Edge(*dataset, 2, 1, 1, edge);
        writeS57Feature(*dataset, "DEPCNT", nullptr,
            {{"RCID", 1}, {"PRIM", 2}, {"GRUP", 2}, {"OBJL", 43}, {"RVER", 1},
             {"FIDN", 1}, {"FIDS", 1}, {"AGEN", 540}, {"VALDCO", 10}, {"SCAMIN", denominator}}, 1);
        writeS57Feature(*dataset, "BUAARE", nullptr,
            {{"RCID", 2}, {"PRIM", 3}, {"GRUP", 2}, {"OBJL", 13}, {"RVER", 1},
             {"FIDN", 2}, {"FIDS", 1}, {"AGEN", 540}, {"SCAMIN", denominator}}, 2);
        const char* const qualifiers[]{"1", "", "4", nullptr};
        const char* const surfaces[]{"4", "1", "17", nullptr};
        writeS57Feature(*dataset, "SBDARE", nullptr,
            {{"RCID", 3}, {"PRIM", 3}, {"GRUP", 2}, {"OBJL", 121}, {"RVER", 1},
             {"FIDN", 3}, {"FIDS", 1}, {"AGEN", 540}, {"SCAMIN", denominator}}, 2,
            {{"NATQUA", qualifiers}, {"NATSUR", surfaces}});
        writeS57Feature(*dataset, "LNDARE", nullptr,
            {{"RCID", 4}, {"PRIM", 3}, {"GRUP", 2}, {"OBJL", 71}, {"RVER", 1},
             {"FIDN", 4}, {"FIDS", 1}, {"AGEN", 540}, {"SCAMIN", denominator}}, 2);
    }

    const auto model = chart::readChartDataset(cell.path);
    const auto sliceWorkspace = std::filesystem::absolute(cell.path).parent_path();
    auto previousSliceCount = std::numeric_limits<std::size_t>::max();
    for (const auto budget : {40 * 1024, 256 * 1024}) {
        std::size_t sliceCount = 0;
        chart::visitS57Slices(cell.path, sliceWorkspace, budget, {},
                             [&](const auto&, const auto&) { ++sliceCount; });
        require(sliceCount < previousSliceCount, "S-57 ordinal fixture must exercise different slice groupings");
        previousSliceCount = sliceCount;
        const auto paged = chart::spoolS57ChartDataset(cell.path, sliceWorkspace, budget);
        require(paged.metadata.cell == model.metadata.cell && paged.metadata.edition == model.metadata.edition &&
                paged.metadata.update == model.metadata.update &&
                paged.metadata.compilationScale == model.metadata.compilationScale,
                "Bounded S-57 preparation changed the dataset metadata");
        std::size_t next = 0;
        paged.replay([&](const chart::ChartFeature& actual) {
            const auto& expected = model.features.at(next++);
            const auto linkKey = [](const chart::FeatureLink& link) {
                return std::tie(link.kind, link.targetLayer, link.targetId, link.association, link.role);
            };
            require(actual.kind == expected.kind && actual.sourceId == expected.sourceId &&
                    actual.sourceType == expected.sourceType && actual.type == expected.type &&
                    actual.conversion == expected.conversion && actual.geometry == expected.geometry &&
                    chart::feature_model_codec::encode(actual) == chart::feature_model_codec::encode(expected) &&
                    std::ranges::equal(actual.links, expected.links, {}, linkKey, linkKey),
                    "Bounded S-57 preparation changed a source record or its ordinal");
        });
        require(next == model.features.size(), "Bounded S-57 preparation changed the record count");
        const auto checkFeatureOrdinals = [&](const chart::ChartRecordSource& records) {
            std::size_t index = 0;
            records.replayKind(chart::RecordKind::feature, [&](const chart::ChartFeature& feature, std::size_t ordinal) {
                while (model.features.at(index).kind != chart::RecordKind::feature) ++index;
                const auto& expected = model.features.at(index++);
                require(ordinal == index && feature.kind == expected.kind && feature.sourceId == expected.sourceId &&
                        feature.geometry == expected.geometry, "Filtered replay changed the original feature ordinal");
            });
            require(std::ranges::none_of(std::span(model.features).subspan(index), [](const auto& record) {
                return record.kind == chart::RecordKind::feature;
            }), "Filtered replay omitted a feature");
        };
        checkFeatureOrdinals(paged);
        checkFeatureOrdinals(chart::chartRecords(model));
    }
    chart::ResourceManager inventoryBudget({.temporaryBytes = 3 * 1024 * 1024});
    const std::array inputs{cell.path};
    const auto inventory = chart::discoverLocalChartInventory(inputs, {}, {}, &inventoryBudget);
    require(inventory.errors.empty() && inventory.cells.size() == 1 &&
            inventory.cells.front().cell == model.metadata.cell && !inventory.cells.front().coverage.empty(),
            "Bounded local discovery must recover the feature extent when the cell has no coverage features");
    const auto seabed = std::ranges::find(model.features, "SBDARE", &chart::ChartFeature::sourceType);
    require(seabed != model.features.end(), "S-57 seabed feature did not reach the feature model");
    const auto* sourceQualifiers = chart::featureAttribute(seabed->sourceAttributes, "NATQUA");
    const auto* qualifiers = chart::featureAttribute(seabed->attributes, "natureOfSurfaceQualifyingTerms");
    const auto* surfaces = chart::featureAttribute(seabed->attributes, "natureOfSurface");
    require(sourceQualifiers && *sourceQualifiers == chart::AttributeValue(std::string("1,,4")) &&
            qualifiers && *qualifiers == *sourceQualifiers &&
            surfaces && *surfaces == chart::AttributeValue(std::vector<std::int64_t>{4, 1, 17}),
            "S-57 ingestion shifted the positional seabed qualifiers used for fS M bkSh");

    const auto scene = chart::read_enc(cell.path, nullptr, nullptr, {});
    for (const auto* vertices : {&scene.lines, &scene.triangles}) {
        require(!vertices->empty() && std::ranges::all_of(*vertices, [](const auto& vertex) {
            return vertex.max_scale == denominator;
        }), "S-57 general geometry lost its feature scale denominator");
    }
    const auto firstStructure = std::ranges::find(scene.triangles, chart::rgba(141, 100, 46), &chart::ChartVertex::color);
    require(firstStructure != scene.triangles.begin() && firstStructure != scene.triangles.end() &&
            std::ranges::all_of(scene.triangles.begin(), firstStructure, [](const auto& vertex) {
                return vertex.color == chart::rgba(191, 190, 143);
            }) && std::ranges::none_of(firstStructure, scene.triangles.end(), [](const auto& vertex) {
                return vertex.color == chart::rgba(191, 190, 143);
            }), "Land and structure triangles changed paint order");

    const auto chart_data = chart::compileEnc(cell.path);
    const auto tiles = chart::chartTiles(chart_data);
    const std::array<const chart::ChartTiles*, 1> active{&tiles};
    std::size_t scale_rejections{};
    std::size_t visible{};
    const auto view = chart::View{chart_data.bounds.center(), denominator * (0.0254 / 96.0) * 1.1};
    chart::forEachVisibleTile(active, chart::ViewFootprint(view, {1000, 1000}),
        [&](std::size_t, const chart::Tile& tile, double) { visible += tile.order != chart::coverageTileOrder; },
        &scale_rejections);
    require(visible == 0 && scale_rejections > 0, "General geometry remained visible beyond its SCAMIN");

    const auto root = std::filesystem::absolute(cell.path.string() + ".cache");
    struct TempCache {
        const std::filesystem::path path;
        ~TempCache() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } cache{root};
    const auto workspace = root / "streamed-portrayal";
    std::filesystem::create_directories(workspace);
    const auto records = chart::spoolChartDataset(cell.path, workspace);
    std::vector<chart::ChartVertex> streamedTriangles;
    std::vector<chart::ChartVertex> streamedLines;
    const auto streamed = chart::read_enc_streamed(cell.path, nullptr, nullptr, {}, records, workspace,
        {
            .triangles = [&](std::span<const chart::ChartVertex> batch) {
                streamedTriangles.insert(streamedTriangles.end(), batch.begin(), batch.end());
            },
            .lines = [&](std::span<const chart::ChartVertex> batch) {
                streamedLines.insert(streamedLines.end(), batch.begin(), batch.end());
            },
            .point = [](chart::EncPoint) {},
            .sounding = [](chart::Sounding) {},
        });
    const auto vertexFields = [](const chart::ChartVertex& vertex) {
        return std::tuple(vertex.x, vertex.y, vertex.color, vertex.layer, vertex.max_scale);
    };
    require(streamed.origin == scene.origin && streamed.compilation_scale == scene.compilation_scale &&
            streamed.triangles.empty() && streamed.lines.empty() &&
            std::ranges::equal(streamedTriangles, scene.triangles, {}, vertexFields, vertexFields) &&
            std::ranges::equal(streamedLines, scene.lines, {}, vertexFields, vertexFields),
            "Streaming ENC portrayal changed the source paint order or scale");
    const auto cancelledWorkspace = root / "cancelled-portrayal";
    std::filesystem::create_directories(cancelledWorkspace);
    std::stop_source stopPortrayal;
    bool stoppedAtCallback = false;
    try {
        static_cast<void>(chart::read_enc_streamed(cell.path, nullptr, nullptr, {}, records, cancelledWorkspace,
            {
                .beginLines = [&] { stopPortrayal.request_stop(); },
                .point = [](chart::EncPoint) {},
                .sounding = [](chart::Sounding) {},
            }, stopPortrayal.get_token()));
    } catch (const std::runtime_error& error) {
        stoppedAtCallback = stopPortrayal.stop_requested() &&
            std::string_view(error.what()) == "ENC portrayal canceled";
    }
    require(stoppedAtCallback, "A final streamed portrayal callback may request cancellation");
    std::filesystem::create_directories(root / "storage");
    std::filesystem::create_directory_symlink("storage", root / "cache-link");
    chart::ChartSources sources;
    sources.cacheDirectory = (root / "cache-link").lexically_relative(std::filesystem::current_path());
    sources.localInputs.push_back(cell.path);
    sources.offline = true;
    chart::WorkerPool workers(1);
    testMixedProviderOverview(cell.path, workers);
    testPinnedProviderSwitch(cell.path, workers);
    testExplicitSafetyDefaultsReuseMesh(cell.path, workers);
    testLocalChartInsideCache(cell.path, workers);
    testCachedRemoteBypassesDownload(cell.path, workers);
    testExplicitPreparationChecksDownloadAlias(cell.path, workers);
    testIdlePreparesCachedEnc(cell.path, chart_data.bounds, workers);
    std::size_t charts{};
    chart::streamCharts(sources, [&](chart::Chart) { ++charts; }, {}, {}, &workers);
    require(charts == 1, "A symlinked cache root prevented chart publication");
    const auto basicMesh = chart::encSourcesFingerprint({}, {},
        chart::BasicSymbols::get().configuration() + ":" + chart::encSourcesFingerprint({}, {})) + ".mesh";
    const auto prepared = std::ranges::count_if(
        std::filesystem::recursive_directory_iterator(root / "storage" / "dataset-generations"),
        [&](const auto& entry) { return entry.path().filename() == basicMesh; });
    require(prepared == 1, "The relative cache root lost the published portrayal configuration");

    sources.meshRequest.residentLimit = 1;
    std::string limitReason;
    sources.resourceLimited = [&](std::string_view source, std::string_view reason) {
        if (std::filesystem::equivalent(std::filesystem::path(source), cell.path)) limitReason = reason;
    };
    bool limited = false;
    try {
        chart::streamCharts(sources, [&](chart::Chart) { ++charts; }, {}, {}, &workers);
    } catch (const std::runtime_error&) {
        limited = true;
    }
    require(limited && charts == 1 && limitReason.find("residency budget") != std::string::npos,
            "A cached chart over budget must report resource-limited coverage");
    sources.meshRequest = {};
    chart::streamCharts(sources, [&](chart::Chart) { ++charts; }, {}, {}, &workers);
    require(charts == 2, "Raising available residency must allow the same cached chart to load");

    chart::ChartLoader loader(workers);
    sources.meshRequest.viewport = chart::ChartPageRequest{chart_data.bounds, chart_data.bounds};
    const auto loadPortrayal = [&] {
        std::optional<chart::Chart> loaded;
        loader.stream(sources, [&](chart::Chart chart) { loaded = std::move(chart); }, {}, {});
        require(loaded && loaded->portrayalRevision == sources.portrayalRevision,
                "The chart loader returned a stale safety revision");
        return std::move(*loaded);
    };
    const auto hasSafetyContour = [](const chart::Chart& chart) {
        return std::ranges::any_of(chart.tiles, [](const chart::Tile& tile) {
            return tile.layer == chart::ChartLayer::contours && std::ranges::any_of(tile.vertices.range(0, tile.vertices.size()), [](const auto& vertex) {
                return vertex.rgba == chart::color(25, 46, 56);
            });
        });
    };
    const auto initial = loadPortrayal();
    sources.portrayal.safety_contour = 8;
    ++sources.portrayalRevision;
    const auto changed = loadPortrayal();
    require(!hasSafetyContour(initial) && hasSafetyContour(changed) &&
            initial.encSource.fingerprint == changed.encSource.fingerprint &&
            initial.safetyPortrayal == chart::CellSafetyPortrayal{30, 30, std::nullopt} &&
            changed.safetyPortrayal == chart::CellSafetyPortrayal{30, 8, 10} && loader.isCurrentGeneration(changed),
            "Editing a contour should reportray the existing ENC generation");
    const auto staticAreas = [](const chart::Tile& tile) { return tile.layer == chart::ChartLayer::areas; };
    const auto vertexValues = [](const chart::Vertex& vertex) {
        return std::tie(vertex.x, vertex.y, vertex.offsetX, vertex.offsetY, vertex.rgba, vertex.u, vertex.v,
                        vertex.offsetScale);
    };
    const auto equalTile = [&](const chart::Tile& left, const chart::Tile& right) {
        return left.origin == right.origin && left.bounds == right.bounds && left.order == right.order &&
               std::ranges::equal(left.vertices.range(0, left.vertices.size()),
                                  right.vertices.range(0, right.vertices.size()), {}, vertexValues, vertexValues);
    };
    require(std::ranges::any_of(initial.tiles, staticAreas) && std::ranges::equal(
                initial.tiles | std::views::filter(staticAreas), changed.tiles | std::views::filter(staticAreas), equalTile),
            "Changing the safety profile altered unaffected land or structure geometry");
    const auto warm = loadPortrayal();
    require(warm.safetyPortrayal == changed.safetyPortrayal,
            "Reopening a profile must preserve its requested and selected contour");
    sources.portrayal.safety_contour.reset();
    ++sources.portrayalRevision;
    require(!hasSafetyContour(loadPortrayal()), "Switching back should reuse the original contour portrayal");
    // A TXT-only local edit must produce a new complete source generation.
    // An inspector retaining the previous chart continues to see its notes.
    const ScratchDirectory notes("enc-text-generation");
    const auto textCell = notes.path / "CELL.000";
    const auto textPath = notes.path / "NOTICE.TXT";
    std::filesystem::copy_file(cell.path, textCell);
    { std::ofstream output(textPath); output << "Original chart notice\n"; }
    chart::ChartSources textSources;
    textSources.localInputs = {textCell};
    textSources.cacheDirectory = notes.path / "cache";
    textSources.offline = true;
    chart::ChartLoader textLoader(workers);
    const auto textChart = [&] {
        std::optional<chart::Chart> loaded;
        textLoader.stream(textSources, [&](chart::Chart value) { loaded = std::move(value); }, {}, {});
        require(loaded && loaded->generation, "Cannot stage the loose TXT source generation");
        return std::move(*loaded);
    };
    const auto oldText = textChart();
    { std::ofstream output(textPath); output << "Replacement chart notice\n"; }
    const auto newText = textChart();
    std::filesystem::remove(textPath);
    chart::ChartFeature reference;
    reference.sourceAttributes.push_back({"TXTDSC", std::string("NOTICE.TXT")});
    const auto previousNotes = chart::readSupportingText(*oldText.generation, model.metadata, reference);
    const auto currentNotes = chart::readSupportingText(*newText.generation, model.metadata, reference);
    require(oldText.encSource.fingerprint != newText.encSource.fingerprint &&
            previousNotes.documents[0].text == "Original chart notice\n" &&
            currentNotes.documents[0].text == "Replacement chart notice\n",
            "Loose TXT refresh mixed generation contents or failed after deleting the original");

    sources.cacheDirectory = root / "viewport-cache";
    sources.portrayalRevision = 0;
    testViewportSafety(sources, root / "second.000", chart_data.bounds, workers, safetyBenchmark);
}

constexpr std::size_t MiB = 1024 * 1024;
constexpr int contoursPerZone = 32;
constexpr int interiorPoints = 96;
constexpr double zoneSpacing = 0.08;

void writeLargeS57Cell(const std::filesystem::path& path, int zonesPerSide) {
    auto* driver = GetGDALDriverManager()->GetDriverByName("S57");
    require(driver != nullptr, "GDAL S-57 driver unavailable");
    const char* const options[]{"S57_CSCL=14000", nullptr};
    const Dataset dataset(driver->Create(path.c_str(), 0, 0, 0, GDT_Unknown, options), &GDALClose);
    require(dataset != nullptr, "Cannot create oversized S-57 fixture");
    int record = 0;
    for (int row = 0; row < zonesPerSide; ++row) {
        for (int column = 0; column < zonesPerSide; ++column) {
            const double west = 1.0 + column * zoneSpacing;
            for (int contour = 0; contour < contoursPerZone; ++contour) {
                const double latitude = 1.0 + row * zoneSpacing + contour * 0.00018;
                const int id = ++record;
                const int start = id * 2 - 1;
                const int end = id * 2;
                writeS57Node(*dataset, start, OGRPoint(west, latitude));
                writeS57Node(*dataset, end, OGRPoint(west + 0.01, latitude));
                OGRLineString edge;
                for (int point = 1; point <= interiorPoints; ++point) {
                    edge.addPoint(west + 0.01 * point / (interiorPoints + 1),
                                  latitude + 0.00004 * (point % 2));
                }
                writeS57Edge(*dataset, id, start, end, edge);
                writeS57Feature(*dataset, "DEPCNT", nullptr,
                    {{"RCID", id}, {"PRIM", 2}, {"GRUP", 2}, {"OBJL", 43}, {"RVER", 1},
                     {"FIDN", id}, {"FIDS", 1}, {"AGEN", 540}, {"VALDCO", 7}}, id);
            }
        }
    }
}

chart::Bounds zoneBounds(int row, int column) {
    const double west = 1.0 + column * zoneSpacing;
    const double south = 1.0 + row * zoneSpacing;
    const auto lower = chart::mercator(west - 0.001, south - 0.001);
    const auto upper = chart::mercator(west + 0.011, south + 0.007);
    return {lower.x, lower.y, upper.x, upper.y};
}

void testCoincidentMotifBatches(const std::filesystem::path& scratch) {
    chart::CatalogueMarkSpool marks(scratch, {});
    constexpr std::size_t motifCount = 512;
    const auto appendLight = [&](const char* name) {
        marks.append(chart::EncPoint{12, 34, "LIGHTS", {{"OBJNAM", name}}});
    };
    appendLight("One");
    for (std::size_t i = 0; i < motifCount; ++i) {
        if (i == motifCount / 2) appendLight("Two");
        auto motif = chart::EncPoint{12, 34, "NEWOBJ", {}, chart::EncMotif{"RCKLDG01P", 4, 0, {}}};
        motif.source_record = static_cast<std::uint32_t>(i + 1);
        marks.append(std::move(motif));
    }
    appendLight("Three");
    constexpr std::size_t distinctLights = 300;
    for (std::size_t i = 0; i < distinctLights; ++i) {
        marks.append(chart::EncPoint{static_cast<float>(20 + i), 34, "LIGHTS", {{"OBJNAM", "Distinct"}}});
    }

    std::vector<std::uint64_t> motifOrder;
    std::size_t totalLights = 0;
    std::size_t ordinaryBatches = 0;
    marks.forEachBatch(14'000, [&](chart::EncScene& batch) {
        require(batch.points.size() < motifCount, "Coincident fill motifs must be split into bounded batches");
        std::size_t lights = 0;
        for (const auto& point : batch.points) {
            if (point.motif) {
                require(point.motif->glyph == "RCKLDG01P", "Cold motif staging lost its symbol");
                require(point.source_record == motifOrder.size() + 1,
                        "Cold motif staging lost the originating ENC record");
                motifOrder.push_back(point.sourceOrder);
            } else {
                require(point.acronym == "LIGHTS", "Cold motif staging changed a coincident mark");
                if (point.x == 12) ++lights;
                ++totalLights;
            }
        }
        require(lights == 0 || lights == 3, "Coincident ordinary marks must share one portrayal batch");
        ordinaryBatches += !batch.points.empty() && !batch.points.front().motif;
    }, {});
    require(motifOrder.size() == motifCount && std::ranges::is_sorted(motifOrder) &&
                std::adjacent_find(motifOrder.begin(), motifOrder.end()) == motifOrder.end() &&
                totalLights == distinctLights + 3,
            "Cold motif staging changed pick order or dropped a coincident mark");
    require(ordinaryBatches > 1 && ordinaryBatches < 10,
            "Distinct ENC anchor groups should share bounded portrayal batches");
}

void testAreaGeometryLockRejectsFifo() {
    const ScratchDirectory workspace("area-geometry-lock");
    const auto path = workspace.path / "areas.sqlite.lock";
    require(::mkfifo(path.c_str(), 0600) == 0, "Cannot create FIFO cache lock fixture");
    // Hold both ends open so the old blocking open fails the assertion promptly.
    const std::fstream endpoints(path, std::ios::in | std::ios::out);
    require(endpoints.is_open(), "Cannot open both ends of the FIFO fixture");
    std::error_code failure;
    try {
        const chart::CacheLock lock(path, {});
    } catch (const std::system_error& error) {
        failure = error.code();
    }
    require(failure == std::errc::invalid_argument, "An ENC area geometry cache lock must be a regular file");
}

void testNonblockingCacheLockReportsContention() {
    const ScratchDirectory workspace("nonblocking-cache-lock");
    const auto path = workspace.path / "areas.sqlite.lock";
    std::optional<chart::CacheLock> holder(std::in_place, path, std::stop_token{});
    std::promise<void> dispatch;
    auto started = dispatch.get_future();
    auto attempt = std::async(std::launch::async, [&] {
        dispatch.set_value();
        try {
            const chart::CacheLock lock(path, {}, LOCK_EX | LOCK_NB);
        } catch (const std::system_error& failure) {
            return failure.code();
        }
        return std::error_code{};
    });
    started.wait();
    // Release the holder even when the candidate has regressed to blocking.
    const bool reported = attempt.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    holder.reset();
    const auto failure = attempt.get();
    require(reported && failure == std::errc::operation_would_block,
            "An explicitly nonblocking cache lock must report contention while another holder owns it");
    const chart::CacheLock acquired(path, {}, LOCK_EX | LOCK_NB);
}

void testNoEmptyGeometryDatabase() {
    const ScratchDirectory workspace("no-empty-geometry");
    const auto path = workspace.path / "areas.sqlite";
    chart::AreaGeometryCache cache(path, {});
    require(!cache.replay({}, {}, 0, [](auto) {}), "New geometry unexpectedly had triangles");
    cache.commit();
    require(!cache.hits() && !cache.writes() && !std::filesystem::exists(path),
            "Empty geometry created a persistent database");
}

void testAreaGeometryInterruptedCreation() {
    const ScratchDirectory workspace("area-geometry-interrupted");
    const auto path = workspace.path / "areas.sqlite";
    const chart::AreaGeometryCache::Digest digest{};
    std::array<chart::ChartVertex, 3> triangle{};
    triangle[1].x = 1;
    triangle[2].y = 1;
    {
        chart::AreaGeometryCache cache(path, {});
        cache.append(digest, {}, 0, 0, triangle);
        cache.complete(digest, {}, 0, 1);
        // Simulate cancellation before the first commit.
    }
    {
        chart::AreaGeometryCache cache(path, {});
        require(!cache.replay(digest, {}, 0, [](auto) {}), "Uncommitted triangles must not survive cancellation");
        cache.append(digest, {}, 0, 0, triangle);
        cache.complete(digest, {}, 0, 1);
        cache.commit();
    }
    chart::AreaGeometryCache reopened(path, {});
    require(reopened.replay(digest, {}, 0, [](auto points) {
        require(points.size() == 3 && points[1][0] == 1 && points[2][1] == 1, "Changed triangle after retry");
    }), "The retried geometry cache must be reusable");
}

void testAreaGeometryCacheRejectsOrphanTriangles() {
    // An unsynchronized commit cut by a power loss can keep triangles whose
    // area row was lost. Storing that area again must discard the sidecar.
    const ScratchDirectory workspace("area-geometry-orphans");
    const auto path = workspace.path / "areas.sqlite";
    const chart::AreaGeometryCache::Digest digest{};
    std::array<chart::ChartVertex, 3> triangle{};
    triangle[1].x = 1;
    triangle[2].y = 1;
    {
        chart::AreaGeometryCache cache(path, {});
        cache.append(digest, {}, 0, 0, triangle);
        cache.complete(digest, {}, 0, 1);
        cache.commit();
    }
    {
        sqlite3* handle{};
        const auto status = sqlite3_open(path.c_str(), &handle);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(handle, sqlite3_close);
        require(status == SQLITE_OK && sqlite3_exec(db.get(), "DELETE FROM areas;", nullptr, nullptr, nullptr) == SQLITE_OK,
                "Cannot create an orphan geometry cache fixture");
    }
    chart::AreaGeometryCache cache(path, {});
    require(!cache.replay(digest, {}, 0, [](auto) {}), "Orphan triangles must not replay");
    bool corrupt = false;
    try {
        cache.append(digest, {}, 0, 0, triangle);
    } catch (const chart::AreaGeometryCache::Error& error) {
        corrupt = error.corrupt;
    }
    require(corrupt, "Orphan triangles must make the geometry cache disposable");
}

void testAreaGeometryCacheRejectsIncompatibleSchema() {
    const ScratchDirectory workspace("area-geometry-schema");
    const auto path = workspace.path / "areas.sqlite";
    {
        sqlite3* handle{};
        const auto status = sqlite3_open(path.c_str(), &handle);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(handle, sqlite3_close);
        require(status == SQLITE_OK &&
                sqlite3_exec(db.get(), "CREATE TABLE areas (digest BLOB, old_format INTEGER);",
                             nullptr, nullptr, nullptr) == SQLITE_OK,
                "Cannot create an incompatible geometry cache fixture");
    }
    bool incompatible = false;
    try {
        const chart::AreaGeometryCache cache(path, {});
    } catch (const chart::AreaGeometryCache::Error& error) {
        incompatible = error.corrupt;
    }
    require(incompatible, "An obsolete geometry schema must be recognized as a disposable cache");
}

void testDisconnectedAreaCuts() {
    // Like a shoreline with projecting piers, each left half has both a
    // detached piece and a still-complex mainland. Eleven cuts are enough
    // to exceed the split limit if unpacking each multipolygon is counted.
    const ScratchDirectory workspace("disconnected-cuts");
    const chart::Projection project(0, 0);
    OGRLinearRing ring, projected;
    const auto add = [&](double x, double y) {
        ring.addPoint(project.unwrapped_longitude(x), project.latitude(y));
        projected.addPoint(x, y);
    };
    add(0, 0);
    add(4096, 0);
    add(4096, .2);
    for (double cut = 2048; cut >= 2; cut /= 2) {
        add(cut * 1.25, .2);
        add(cut * 1.25, .8);
        add(cut * .75, .8);
        add(cut * .75, .6);
        add(cut * 1.125, .6);
        add(cut * 1.125, .2);
    }
    for (int i = 600; i > 0; --i) add(i / 640., .2 + .05 * (i % 2));
    add(0, .2);
    add(0, 0);
    OGRPolygon polygon;
    require(polygon.addRing(&ring) == OGRERR_NONE, "Cannot build disconnected cuts fixture");
    chart::ChartDataset dataset;
    dataset.metadata.cell = "CUTS";
    dataset.metadata.compilationScale = 14'000;
    dataset.metadata.usageBand = 5;
    auto& land = dataset.features.emplace_back();
    land.sourceId = "land";
    land.sourceType = "LNDARE";
    land.type = "LandArea";
    land.sourceAttributes = {{"PRIM", std::int64_t{3}}, {"GRUP", std::int64_t{2}}};
    land.geometry.resize(polygon.WkbSize());
    require(static_cast<const OGRGeometry&>(polygon).exportToWkb(wkbNDR, land.geometry.data(), wkbVariantIso)
                == OGRERR_NONE, "Cannot encode disconnected cuts fixture");

    chart::EncCellLayout layout;
    layout.origin = chart::EncOrigin{0, 0};
    chart::EncSceneConsumer consumer;
    consumer.point = [](chart::EncPoint) {};
    consumer.sounding = [](chart::Sounding) {};
    double area = 0;
    consumer.triangles = [&](std::span<const chart::ChartVertex> vertices) {
        require(vertices.size() % 3 == 0, "Incomplete land fill");
        for (std::size_t i = 0; i < vertices.size(); i += 3) {
            const auto& a = vertices[i];
            const auto& b = vertices[i + 1];
            const auto& c = vertices[i + 2];
            area += std::abs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) / 2;
        }
    };
    chart::AreaGeometryCache geometry(workspace.path / "cuts.sqlite", {});
    chart::read_enc_streamed("CUTS.000", &layout, nullptr, {}, chart::chartRecords(dataset),
                             workspace.path, consumer, {}, &geometry);
    require(geometry.writes() == 1 && std::abs(area - projected.get_Area()) <= projected.get_Area() * 1e-6,
            "Disconnected clips changed the fill or forced a whole-polygon fallback");
}

// The areas of a cell reuse one scratch file, which is not truncated. A small
// area must not read what a larger one left behind it.
void testSharedAreaSpill() {
    const ScratchDirectory workspace("shared-area-spill");
    chart::ChartDataset dataset;
    dataset.metadata.cell = "SPILL";
    dataset.metadata.compilationScale = 14'000;
    dataset.metadata.usageBand = 5;
    constexpr double spacing = 0.01;
    double west = 12;
    for (const int holes : {24, 14, 18}) {
        OGRPolygon polygon;
        const auto addSquare = [&](double x, double y, double width) {
            OGRLinearRing ring;
            ring.addPoint(x, y);
            ring.addPoint(x + width, y);
            ring.addPoint(x + width, y + width);
            ring.addPoint(x, y + width);
            ring.closeRings();
            require(polygon.addRing(&ring) == OGRERR_NONE, "Cannot build a spilled polygon fixture");
        };
        addSquare(west, 54, spacing * holes);
        for (int row = 0; row < holes; ++row)
            for (int column = 0; column < holes; ++column)
                addSquare(west + spacing * (column + 0.25), 54 + spacing * (row + 0.25), spacing / 2);
        auto& land = dataset.features.emplace_back();
        land.bounds = chart::FeatureBounds{west, 54, west + spacing * holes, 54 + spacing * holes};
        west += spacing * (holes + 1);
        land.sourceId = "land-" + std::to_string(holes);
        land.sourceType = "LNDARE";
        land.type = "LandArea";
        land.sourceAttributes = {{"PRIM", std::int64_t{3}}, {"GRUP", std::int64_t{2}}};
        land.geometry.resize(polygon.WkbSize());
        require(static_cast<const OGRGeometry&>(polygon).exportToWkb(wkbNDR, land.geometry.data(), wkbVariantIso)
                    == OGRERR_NONE, "Cannot encode a spilled polygon");
    }
    const auto fill = [&](std::size_t memory) {
        std::vector<std::tuple<float, float, std::uint32_t>> vertices;
        chart::EncCellLayout layout;
        layout.origin = {12.3, 54.1};
        chart::EncSceneConsumer consumer;
        consumer.vertexBufferBytes = memory;
        consumer.triangles = [&](std::span<const chart::ChartVertex> batch) {
            for (const auto& vertex : batch) vertices.emplace_back(vertex.x, vertex.y, vertex.source_record);
        };
        consumer.point = [](chart::EncPoint) {};
        consumer.sounding = [](chart::Sounding) {};
        chart::read_enc_streamed("SPILL.000", &layout, nullptr, {}, chart::chartRecords(dataset), workspace.path, consumer);
        return vertices;
    };
    const auto expected = fill(64U << 20);
    std::map<std::uint32_t, std::size_t> sizes;
    for (const auto& vertex : expected) ++sizes[std::get<2>(vertex)];
    require(sizes.size() == 3 && std::ranges::all_of(sizes, [](const auto& area) {
        return area.second > chart::AreaGeometryCache::chunkVertices;
    }), "The spill fixture is too small");
    require(fill(0) == expected, "An area read another one's spilled triangles");
}

void testLargePolygonHoles() {
    const ScratchDirectory workspace("large-polygon-holes");
    constexpr chart::EncOrigin origin{12, 54};
    constexpr int holesPerSide = 33;
    constexpr double spacing = 0.01;
    constexpr double holeWidth = spacing / 2;
    constexpr double halfSpan = spacing * holesPerSide / 2;
    constexpr double west = origin.longitude - halfSpan;
    constexpr double east = origin.longitude + halfSpan;
    constexpr double south = origin.latitude - halfSpan;
    constexpr double north = origin.latitude + halfSpan;
    constexpr int scaleLimit = 18'000;
    const chart::Projection project(origin.longitude, origin.latitude);
    const auto area = [&](double x1, double y1, double x2, double y2) {
        const auto a = project(x1, y1);
        const auto b = project(x2, y2);
        return (b.x - a.x) * (b.y - a.y);
    };
    OGRPolygon polygon;
    const auto addRectangle = [&](double x1, double y1, double x2, double y2) {
        OGRLinearRing ring;
        ring.addPoint(x1, y1);
        ring.addPoint(x2, y1);
        ring.addPoint(x2, y2);
        ring.addPoint(x1, y2);
        ring.closeRings();
        require(polygon.addRing(&ring) == OGRERR_NONE, "Cannot build a complex ENC polygon fixture");
    };
    addRectangle(west, south, east, north);
    auto expectedArea = area(west, south, east, north);
    for (int row = 0; row < holesPerSide; ++row) {
        for (int column = 0; column < holesPerSide; ++column) {
            const double x = west + spacing * column + spacing / 4;
            const double y = south + spacing * row + spacing / 4;
            addRectangle(x, y, x + holeWidth, y + holeWidth);
            expectedArea -= area(x, y, x + holeWidth, y + holeWidth);
        }
    }

    chart::ChartDataset dataset;
    dataset.metadata.cell = "POLYGON";
    dataset.metadata.compilationScale = 14'000;
    dataset.metadata.usageBand = 5;
    dataset.features.emplace_back().kind = chart::RecordKind::information;
    auto& land = dataset.features.emplace_back();
    land.sourceId = "land-polygon";
    land.sourceType = "LNDARE";
    land.type = "LandArea";
    land.bounds = chart::FeatureBounds{west, south, east, north};
    land.sourceAttributes = {
        {"PRIM", std::int64_t{3}}, {"GRUP", std::int64_t{2}}, {"SCAMIN", std::int64_t{scaleLimit}}
    };
    land.geometry.resize(polygon.WkbSize());
    require(static_cast<const OGRGeometry&>(polygon).exportToWkb(wkbNDR, land.geometry.data(), wkbVariantIso)
                == OGRERR_NONE,
            "Cannot encode the complex ENC polygon");

    chart::EncCellLayout layout;
    layout.origin = origin;
    using Position = chart::Projection::Position;
    const auto twiceArea = [](Position a, Position b, Position c) {
        return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    };
    const auto holeProbe = project(origin.longitude, origin.latitude);
    const auto landProbe = project(west + spacing / 8, south + spacing / 8);
    bool filledLand = false;
    bool filledHole = false;
    double filledArea = 0;
    chart::EncSceneConsumer consumer;
    consumer.point = [](chart::EncPoint) {};
    consumer.sounding = [](chart::Sounding) {};
    consumer.triangles = [&](std::span<const chart::ChartVertex> vertices) {
        require(vertices.size() % 3 == 0 && std::ranges::all_of(vertices, [](const auto& vertex) {
            return vertex.layer == chart::ChartLayer::areas && vertex.color == chart::rgba(191, 190, 143) &&
                vertex.max_scale == scaleLimit && vertex.source_record == 2;
        }), "Complex polygon fill lost the land color, scale or source feature ordinal");
        for (std::size_t i = 0; i < vertices.size(); i += 3) {
            const Position a{vertices[i].x, vertices[i].y};
            const Position b{vertices[i + 1].x, vertices[i + 1].y};
            const Position c{vertices[i + 2].x, vertices[i + 2].y};
            const auto winding = twiceArea(a, b, c);
            if (winding == 0) continue;
            filledArea += std::abs(winding) / 2;
            const auto sign = std::copysign(1.0, winding);
            const auto contains = [&](Position point) {
                return sign * twiceArea(a, b, point) >= 0 && sign * twiceArea(b, c, point) >= 0 &&
                       sign * twiceArea(c, a, point) >= 0;
            };
            filledLand |= contains(landProbe);
            filledHole |= contains(holeProbe);
        }
    };
    const auto geometryPath = workspace.path / "areas.sqlite";
    std::vector<chart::AreaGeometryCache::Position> originalTriangles;
    // Retain one provisional batch and four paint batches, then spill. Replay uses disk only.
    consumer.vertexBufferBytes = 5 * chart::AreaGeometryCache::chunkVertices * sizeof(chart::ChartVertex);
    const auto verifyLand = std::move(consumer.triangles);
    consumer.triangles = [&](std::span<const chart::ChartVertex> vertices) {
        verifyLand(vertices);
        for (const auto& vertex : vertices) originalTriangles.push_back({vertex.x, vertex.y});
    };
    {
        chart::AreaGeometryCache geometry(geometryPath, {});
        const auto scene = chart::read_enc_streamed("POLYGON.000", &layout, nullptr, {},
            chart::chartRecords(dataset), workspace.path, consumer, {}, &geometry);
        require(!std::filesystem::exists(workspace.path / "depth-areas.sqlite"),
                "Land-only portrayal created a depth database");
        require(scene.origin == origin && filledLand && !filledHole &&
                std::abs(filledArea - expectedArea) <= expectedArea * 1e-6,
                "Triangulating a large ENC polygon changed its projected fill or closed an interior hole");
        require(geometry.hits() == 0 && geometry.writes() == 1, "Cold preparation did not store geographic triangles");
        geometry.commit();
    }

    // Replay the same geographic polygon with a different paint pass,
    // safety settings and feature ordinal. A cache hit must not reuse any
    // of the previous portrayal or picking attributes.
    land.sourceType = "DEPARE";
    land.type = "DepthArea";
    constexpr int replayScaleLimit = 24'000;
    land.sourceAttributes = {
        {"PRIM", std::int64_t{3}}, {"GRUP", std::int64_t{2}}, {"SCAMIN", std::int64_t{replayScaleLimit}},
        {"DRVAL1", 12.0}, {"DRVAL2", 20.0}
    };
    chart::ChartFeature information;
    information.kind = chart::RecordKind::information;
    dataset.features.insert(dataset.features.begin(), std::move(information));
    chart::PortrayalSettings settings;
    settings.safety_depth = 8;
    settings.safety_contour = 10;
    require(!settings.two_shades, "Four shades must be the default");
    require(chart::depthShade(4, 5, settings, 10) == chart::DepthShade::veryShallow &&
            chart::depthShade(5, 10, settings, 10) == chart::DepthShade::mediumShallow &&
            chart::depthShade(10, 30, settings, 10) == chart::DepthShade::mediumDeep &&
            chart::depthShade(30, 40, settings, 10) == chart::DepthShade::deep,
            "Incorrect four-shade thresholds");
    auto two = settings;
    two.two_shades = true;
    require(chart::depthShade(5, 10, two, 10) == chart::DepthShade::veryShallow &&
            chart::depthShade(10, 30, two, 10) == chart::DepthShade::deep,
            "Two-shade override failed to collapse the intermediate shades");
    std::size_t cursor{};
    consumer.vertexBufferBytes = 0;
    consumer.triangles = [&](std::span<const chart::ChartVertex> vertices) {
        for (const auto& vertex : vertices) {
            require(vertex.source_record == 3 && vertex.max_scale == replayScaleLimit &&
                    vertex.color == chart::rgba(167, 217, 251),
                    "Replayed geometry used stale picking, scale or depth-area color");
            require(cursor < originalTriangles.size() &&
                    originalTriangles[cursor++] == chart::AreaGeometryCache::Position{vertex.x, vertex.y},
                    "Replayed triangles changed the exact projected fill");
        }
    };
    const ScratchDirectory replayWorkspace("replay-polygon-holes");
    chart::AreaGeometryCache geometry(geometryPath, {});
    const auto scene = chart::read_enc_streamed("POLYGON.000", &layout, nullptr, settings,
        chart::chartRecords(dataset), replayWorkspace.path, consumer, {}, &geometry);
    require(scene.origin == origin && layout.safety.depth == 8 && layout.safety.requestedContour == 10 &&
            cursor == originalTriangles.size() && geometry.hits() == 1 && geometry.writes() == 0,
            "Changed safety settings did not reuse the prepared triangles");
    geometry.commit();
}

void testSoundingObstacleLookup(const std::filesystem::path& scratch) {
    chart::ChartDataset fixture;
    fixture.metadata.compilationScale = 14'000;
    fixture.metadata.usageBand = 5;
    const auto add = [&](std::string_view type, double latitude, double depth) {
        constexpr double longitude = 179.75;
        const OGRPoint point(longitude, latitude, depth);
        auto& feature = fixture.features.emplace_back();
        feature.sourceId = std::to_string(fixture.features.size());
        feature.sourceType = type;
        feature.bounds = chart::FeatureBounds{longitude, latitude, longitude, latitude};
        feature.geometry.resize(point.WkbSize());
        require(static_cast<const OGRGeometry&>(point).exportToWkb(wkbNDR, feature.geometry.data(), wkbVariantIso)
                    == OGRERR_NONE, "Cannot encode sounding obstacle fixture");
        if (type == "OBSTRN") feature.sourceAttributes.push_back({"VALSOU", depth});
    };
    add("OBSTRN", 45.0, 3.0);
    add("OBSTRN", 46.0, 5.0);
    add("SOUNDG", 45.0, 4.0);
    add("SOUNDG", 45.5, 6.0);
    std::set<std::uint32_t> drawnSoundings;
    chart::compileEnc(scratch / "TESTDEPT.000", chart::chartRecords(fixture), [&](const chart::Tile& tile) {
        if (tile.layer == chart::ChartLayer::soundings) {
            for (const auto& range : tile.featureRanges) drawnSoundings.insert(range.record);
        }
    }, scratch, {});
    require(drawnSoundings == std::set<std::uint32_t>{4},
            "Obstacle lookup must hide colliding soundings and retain clear soundings at the same longitude");
}

void testBasicAidAssociations(const std::filesystem::path& scratch) {
    chart::ChartDataset data;
    data.metadata.compilationScale = 14'000;
    data.metadata.usageBand = 5;
    const auto add = [&](std::string_view type, std::string_view id, double longitude) -> chart::ChartFeature& {
        constexpr double latitude = 42.0;
        const OGRPoint point(longitude, latitude);
        auto& feature = data.features.emplace_back();
        feature.sourceType = type;
        feature.sourceId = std::string(15, '0') + std::string(id);
        feature.sourceAttributes.push_back({"LNAM", feature.sourceId});
        feature.bounds = chart::FeatureBounds{longitude, latitude, longitude, latitude};
        feature.geometry.resize(point.WkbSize());
        require(static_cast<const OGRGeometry&>(point).exportToWkb(wkbNDR, feature.geometry.data(), wkbVariantIso)
                    == OGRERR_NONE, "Cannot encode aid association fixture");
        return feature;
    };
    constexpr std::int64_t scamin = 10'000;
    auto& lightSupport = add("BOYLAT", "1", -71.00);
    lightSupport.sourceAttributes.push_back({"SCAMIN", scamin});
    lightSupport.links.push_back({chart::RecordKind::feature, {}, "0000000000000003", {}, "2"});
    add("TOPMAR", "2", -71.00);
    add("LIGHTS", "3", -71.00).sourceAttributes.push_back({"VALNMR", 12.0});
    add("BOYLAT", "4", -70.99);
    add("TOPMAR", "5", -70.99);
    add("TOPMAR", "6", -70.99);
    add("BOYLAT", "7", -70.98);
    add("BOYCAR", "8", -70.98);
    add("TOPMAR", "9", -70.98);
    add("BOYLAT", "a", -70.97).links.push_back({chart::RecordKind::feature, {}, "000000000000000c", {}, "2"});
    add("BOYLAT", "b", -70.96);
    add("TOPMAR", "c", -70.96);
    add("TOPMAR", "d", -70.96001);
    add("BCNLAT", "e", -70.95);
    add("TOPMAR", "f", -70.95);

    std::array<std::uint64_t, 16> support{};
    bool boundaryTested = false;
    std::optional<chart::VisibilityMetadata> light;
    std::optional<chart::VisibilityMetadata> lightSupportVisibility;
    std::optional<chart::VisibilityController> sector;
    chart::compileEnc(scratch / "TESTAIDS.000", chart::chartRecords(data), [&](const chart::Tile& tile) {
        for (const auto& range : tile.layoutRanges) {
            if (range.kind == chart::LayoutKind::geometry && range.visibility.feature == 3) {
                const auto* controller = tile.geometryController(range);
                require(controller && range.visibility.parent == 3, "The basic light sector lost its controller");
                sector = *controller;
            }
            if (range.kind != chart::LayoutKind::symbol) continue;
            support.at(range.visibility.feature) = range.visibility.parent;
            if (range.visibility.feature == 3) light = range.visibility;
            if (range.visibility.feature == 1) {
                lightSupportVisibility = range.visibility;
                require(range.visibility.sourceScale == scamin &&
                        chart::ViewFootprint::showsAtScale(tile, scamin * chart::metresPerDisplayPixel),
                        "The prepared tile rounded down and hid a buoy at its producer scale boundary");
                boundaryTested = true;
            }
        }
    }, scratch, {});
    constexpr auto unresolved = std::numeric_limits<std::uint64_t>::max();
    require(boundaryTested && support[2] == 1 && support[3] == 1 && support[5] == unresolved &&
            support[6] == unresolved && support[9] == unresolved && support[12] == 10 && support[13] == unresolved && support[15] == 14,
            "Only one exactly colocated topmark and buoy or beacon may associate without an explicit ENC link");
    require(light && lightSupportVisibility && sector && sector->visibility == *light &&
            sector->support == *lightSupportVisibility && sector->anchor == chart::mercator(-71.0, 42.0),
            "The basic sector must retain its light anchor and the light and linked support visibility limits");
}

// Every symbol for charts without the S-101 catalogue must find its parts.
void testBasicSymbolParts() {
    using namespace chart::basic_enc_detail;
    const auto& symbols = chart::BasicSymbols::get();
    const auto& atlas = symbols.atlas();
    require(atlas && atlas->basic && atlas->width && atlas->height &&
            atlas->opacity.size() == std::size_t{atlas->width} * atlas->height && atlas->rgba.empty(), "The basic atlas has no image");
    const auto check = [&](const SymbolLayers& layers, std::string_view name) {
        require(!layers.empty(), ("An empty basic symbol: " + std::string(name)).c_str());
        for (const auto& layer : layers) {
            const auto& part = symbols.part(layer.part);
            require(part.size.x > 0 && part.size.y > 0 && part.u0 >= 0 && part.v0 >= 0 && part.u1 <= 1 && part.v1 <= 1 &&
                    part.u0 < part.u1 && part.v0 < part.v1 && layer.scale > 0, "A part without a place in the atlas");
        }
    };
    const auto red = chart::color(200, 30, 40), white = chart::color(250, 250, 250), black = chart::color(20, 20, 20);
    const std::vector<std::vector<std::uint32_t>> palettes{{}, {red}, {red, white}, {black, red, black},
                                                           {red, white, red, white}};
    for (const auto& tints : palettes) {
        for (int pattern = 0; pattern <= 6; ++pattern) {
            const AidColors colors{tints, pattern};
            for (int shape = 0; shape <= 9; ++shape) {
                check(buoySymbol(shape, colors), "buoy");
                check(beaconSymbol(shape, colors), "beacon");
            }
            for (int shape = 0; shape <= 34; ++shape) {
                check(topmarkSymbol(shape, colors, true), "topmark");
                check(topmarkSymbol(shape, colors, false), "separate topmark");
            }
            check(lightFloatSymbol(colors), "light float");
            check(lightVesselSymbol(colors), "light vessel");
            check(lighthouseSymbol(colors), "lighthouse");
        }
    }
    for (int code = 0; code <= 30; ++code) {
        check(landmarkSymbol(code), "landmark");
        check(mooringSymbol(code), "mooring");
        for (const auto hazard : {Hazard::rock, Hazard::wreck, Hazard::obstruction})
            for (int category = 0; category <= 10; ++category)
                for (const std::uint32_t water : {0U, chart::color(130, 189, 255)}) check(hazardSymbol(hazard, code, category, water), "danger");
    }
    constexpr int foulGround = 7;
    require(hazardSymbol(Hazard::obstruction, 0, foulGround, 0).size() == 1 &&
                hazardSymbol(Hazard::obstruction, 0, foulGround, chart::color(130, 189, 255)).size() > 1,
            "Shoal foul ground must look like a danger");
    for (const auto kind : {LightKind::flare, LightKind::flood, LightKind::strip}) check(lightSymbol(kind, red, 135), "light");
    for (const auto& symbol : {anchorSymbol(), berthSymbol(), pilotSymbol(), radarBeaconSymbol(), fogSignalSymbol(),
                               isletSymbol()}) check(symbol, "single symbol");
    std::vector<Sign> signs;
    for (int sign = 0; sign < signCount; ++sign) {
        signs.push_back(static_cast<Sign>(sign));
        check(signRow(std::span(signs).last(1)), "sign");
    }
    check(signRow(signs), "row of signs");
    const std::array pair{Sign::noAnchoring, Sign::noFishing};
    const auto row = signRow(pair);
    require(row.front().at.x == -row.back().at.x && row.front().at.x < 0, "Two signs must stand side by side");
}

// Without the catalogue, every charted danger and every limit must still leave a trace.
void testBasicCoverage(const std::filesystem::path& scratch) {
    using Attributes = std::vector<chart::FeatureAttribute>;
    chart::ChartDataset data;
    data.metadata.compilationScale = 14'000;
    data.metadata.usageBand = 5;
    std::vector<std::string> names;
    const auto add = [&](std::string_view type, char primitive, Attributes attributes = {}, double size = 0.004) -> std::size_t {
        const double west = -71 + 0.01 * static_cast<double>(names.size() % 40);
        const double south = 42 + 0.01 * static_cast<double>(names.size() / 40);
        OGRPoint point(west, south);
        OGRLineString line;
        line.addPoint(west, south);
        line.addPoint(west + size / 2, south + size);
        line.addPoint(west + size, south);
        OGRLinearRing ring;
        for (const auto [x, y] : {std::pair{0., 0.}, {size, 0.}, {size, size}, {0., size}, {0., 0.}}) ring.addPoint(west + x, south + y);
        OGRPolygon area;
        area.addRing(&ring);
        const OGRGeometry& shape = primitive == 'P' ? static_cast<const OGRGeometry&>(point) :
            primitive == 'L' ? static_cast<const OGRGeometry&>(line) : area;
        auto& feature = data.features.emplace_back();
        feature.sourceType = type;
        feature.sourceId = "F0.0." + std::to_string(data.features.size());
        feature.sourceAttributes = std::move(attributes);
        OGREnvelope box;
        shape.getEnvelope(&box);
        feature.bounds = chart::FeatureBounds{box.MinX, box.MinY, box.MaxX, box.MaxY};
        feature.geometry.resize(shape.WkbSize());
        require(shape.exportToWkb(wkbNDR, feature.geometry.data(), wkbVariantIso) == OGRERR_NONE, "Cannot encode coverage fixture");
        names.push_back(std::string(type) + ' ' + primitive);
        return names.size();
    };
    // The primitives of the S-57 object catalogue.
    constexpr std::pair<std::string_view, std::string_view> classes[]{
        {"OBSTRN", "PLA"}, {"WRECKS", "PA"}, {"UWTROC", "P"}, {"LNDARE", "PLA"}, {"SLCONS", "PLA"}, {"PILPNT", "P"},
        {"PYLONS", "PA"}, {"DAMCON", "PLA"}, {"BRIDGE", "PLA"}, {"GATCON", "PLA"}, {"MORFAC", "PLA"}, {"PONTON", "LA"},
        {"HULKES", "PA"}, {"OFSPLF", "PA"}, {"GRIDRN", "PA"}, {"FSHFAC", "PLA"}, {"MARCUL", "PLA"}, {"LOGPON", "PA"},
        {"OILBAR", "L"}, {"WATTUR", "PLA"}, {"RAPIDS", "PLA"}, {"WATFAL", "PL"}, {"SNDWAV", "PLA"}, {"WEDKLP", "PA"},
        {"SPRING", "P"}, {"ICEARE", "A"}, {"LOCMAG", "PLA"}, {"NEWOBJ", "PLA"}, {"UNSARE", "A"},
        {"CBLOHD", "L"}, {"PIPOHD", "L"}, {"CONVYR", "LA"}, {"CBLSUB", "L"}, {"PIPSOL", "PL"}, {"CBLARE", "A"}, {"PIPARE", "PA"},
        {"RESARE", "A"}, {"CTNARE", "PA"}, {"PRCARE", "PA"}, {"ACHARE", "PA"}, {"ACHBRT", "PA"}, {"MIPARE", "PA"},
        {"DMPGRD", "PA"}, {"ICNARE", "PA"}, {"OSPARE", "A"}, {"SUBTLN", "A"}, {"CTSARE", "A"}, {"SPLARE", "A"}, {"FSHGRD", "A"},
        {"TSSLPT", "A"}, {"TSSBND", "L"}, {"TSSCRS", "A"}, {"TSSRON", "A"}, {"TSEZNE", "A"}, {"TSELNE", "L"}, {"ISTZNE", "A"},
        {"DWRTPT", "A"}, {"DWRTCL", "L"}, {"TWRTPT", "A"}, {"RCTLPT", "A"}, {"RCRTCL", "L"}, {"RECTRC", "LA"}, {"NAVLNE", "L"},
        {"FAIRWY", "A"}, {"FERYRT", "LA"}, {"RADLNE", "L"}, {"RADRNG", "A"}, {"RDOCAL", "PL"}, {"PILBOP", "PA"}, {"SWPARE", "A"},
        {"HRBARE", "A"}, {"FSHZNE", "A"}, {"TESARE", "A"}, {"CONZNE", "A"}, {"COSARE", "A"}, {"CUSZNE", "A"}, {"FRPARE", "A"},
        {"ADMARE", "A"}, {"ARCSLN", "A"}, {"ASLXIS", "L"}, {"STSLNE", "L"}, {"EXEZNE", "A"}, {"TIDEWY", "LA"},
        {"BOYLAT", "P"}, {"BOYCAR", "P"}, {"BOYISD", "P"}, {"BOYSAW", "P"}, {"BOYSPP", "P"}, {"BOYINB", "P"},
        {"BCNLAT", "P"}, {"BCNCAR", "P"}, {"BCNISD", "P"}, {"BCNSAW", "P"}, {"BCNSPP", "P"}, {"LITFLT", "P"}, {"LITVES", "P"},
    };
    for (const auto& [type, primitives] : classes) {
        for (const char primitive : primitives) add(type, primitive);
    }
    constexpr auto code = [](std::int64_t value) { return chart::AttributeValue(value); };
    const auto unswept = add("SWPARE", 'A');
    const auto swept = add("SWPARE", 'A', {{"DRVAL1", 12.5}});
    const auto ledge = add("SBDARE", 'A', {{"NATSUR", std::string("9")}, {"WATLEV", code(4)}});
    const auto restricted = add("RESARE", 'A', {{"RESTRN", std::string("7")}});
    const auto wideRestricted = add("RESARE", 'A', {{"RESTRN", std::string("7")}}, 0.06);
    add("CURENT", 'P', {{"ORIENT", 45.0}, {"CURVEL", 1.5}});
    add("TS_FEB", 'A', {{"ORIENT", 45.0}});
    // Restrictions on a class that has no sign of its own.
    const auto plain = add("FAIRWY", 'A');
    const auto closed = add("FAIRWY", 'A', {{"RESTRN", std::string("1,7")}});
    const auto awash = add("UWTROC", 'P', {{"WATLEV", code(5)}});
    const auto deepRock = add("UWTROC", 'P', {{"VALSOU", 40.0}, {"WATLEV", code(3)}});
    const auto shoal = add("OBSTRN", 'A', {{"VALSOU", 2.0}});
    const auto deep = add("OBSTRN", 'A', {{"VALSOU", 40.0}});
    const auto oneWay = add("TWRTPT", 'A', {{"ORIENT", 90.0}, {"TRAFIC", code(3)}});
    const auto twoWay = add("TWRTPT", 'A', {{"ORIENT", 90.0}, {"TRAFIC", code(4)}});
    const auto text = add("NEWOBJ", 'P', {{"CLSNAM", std::string(chart::chartTextClass)}});
    const auto cable = add("CBLOHD", 'L', {{"VERCLR", 30.0}});
    const auto bareCable = add("CBLOHD", 'L');

    // A mark without colors, beside one that states what the IALA system gives it.
    std::vector<std::pair<std::size_t, std::size_t>> marked;
    const auto pair = [&](std::string_view type, Attributes attributes, std::string colors) {
        const auto bare = add(type, 'P', attributes);
        attributes.push_back({"COLOUR", std::move(colors)});
        marked.emplace_back(bare, add(type, 'P', std::move(attributes)));
    };
    for (const std::string_view type : {"BOYLAT", "BCNLAT"}) {
        // Port hand, starboard hand, preferred channel to starboard and to port.
        constexpr std::array regionA{"3", "4", "3,4,3", "4,3,4"}, regionB{"4", "3", "4,3,4", "3,4,3"};
        for (int side = 1; side <= 4; ++side) {
            const auto index = static_cast<std::size_t>(side - 1);
            pair(type, {{"CATLAM", code(side)}, {"MARSYS", code(1)}}, regionA[index]);
            pair(type, {{"CATLAM", code(side)}, {"MARSYS", code(2)}}, regionB[index]);
        }
    }
    constexpr std::array cardinal{"2,6", "2,6,2", "6,2", "6,2,6"}; // North, east, south, west.
    for (int quadrant = 1; quadrant <= 4; ++quadrant)
        pair("BOYCAR", {{"CATCAM", code(quadrant)}}, cardinal[static_cast<std::size_t>(quadrant - 1)]);
    pair("BOYISD", {}, "2,3,2");
    pair("BOYSPP", {}, "6");

    std::map<std::size_t, std::vector<std::uint32_t>> tints;
    std::map<std::size_t, std::size_t> drawn, fills, lines, letters, soundings;
    std::map<std::size_t, float> ranks;
    std::map<std::size_t, chart::VisibilityMetadata> marks;
    chart::compileEnc(scratch / "TESTALL.000", chart::chartRecords(data), [&](const chart::Tile& tile) {
        for (const auto& range : tile.featureRanges) {
            drawn[range.record] += range.vertexCount;
            if (tile.layer == chart::ChartLayer::areas) fills[range.record] += range.vertexCount;
            if (tile.layer == chart::ChartLayer::soundings) soundings[range.record] += range.vertexCount;
            if (tile.layer == chart::ChartLayer::contours) lines[range.record] += range.vertexCount;
            if (tile.layer == chart::ChartLayer::symbols) {
                letters[range.record] += range.vertexCount;
                for (std::uint32_t i = 0; i < range.vertexCount; ++i)
                    tints[range.record].push_back(tile.vertices[range.firstVertex + i].rgba);
            }
            for (const auto& layout : tile.layoutRanges) {
                if (layout.kind != chart::LayoutKind::symbol || layout.firstVertex < range.firstVertex ||
                    layout.firstVertex >= range.firstVertex + range.vertexCount) continue;
                ranks[range.record] = layout.rank;
                marks[range.record] = layout.visibility;
            }
        }
    }, scratch, {});
    std::string missing;
    for (std::size_t record = 1; record <= names.size(); ++record) {
        if (record != text && !drawn[record]) missing += ' ' + names[record - 1];
    }
    require(missing.empty(), ("Charts without the S-101 catalogue hide:" + missing).c_str());
    for (const auto& [bare, stated] : marked)
        require(!tints[bare].empty() && tints[bare] == tints[stated],
                ("The IALA colors are wrong for " + names[bare - 1] + " at record " + std::to_string(bare)).c_str());
    require(!drawn[text], "Chart text without a name must not look like a new danger");
    require(letters[swept] > letters[unswept] && !soundings[swept],
            "The depth of a swept area must show, but not as a sounding");
    require(letters[ledge] && fills[ledge], "A drying ledge needs its symbol and its shade");
    require(letters[restricted] && letters[wideRestricted] >= 4 * letters[restricted],
            "A close view of a large restricted area needs a sign too");
    require(!letters[plain] && letters[closed], "The restrictions of a fairway have no signs");
    require(fills[shoal] && !fills[deep], "Only the water over a shoal danger is shaded");
    require(lines[twoWay] > lines[oneWay], "Two-way traffic needs an arrow at both ends");
    require(letters[cable] && !letters[bareCable], "The clearance of an overhead cable is missing");
    require(ranks[awash] < ranks[deepRock], "A deep rock must give way to one that is awash");
    const auto islet = std::ranges::find(names, "LNDARE P") - names.begin() + 1;
    const auto breakers = std::ranges::find(names, "WATTUR P") - names.begin() + 1;
    require(marks[islet].mandatory, "An islet that is a point must stay on the chart at any scale");
    require(marks[breakers].category == chart::VisibilityClass::hazard && ranks[breakers] > ranks[deepRock],
            "Breakers are a danger, but must not hide a rock");
}

// Symbols and text stay upright on a turned chart, so they are textured. The
// ring of a light turns with its sectors and keeps smooth edges as a pen.
void testBasicSymbolDrawing(const std::filesystem::path& scratch) {
    chart::ChartDataset data;
    data.metadata.compilationScale = 14'000;
    data.metadata.usageBand = 5;
    const auto add = [&](std::string_view type, std::string id, const OGRGeometry& shape) -> chart::ChartFeature& {
        auto& feature = data.features.emplace_back();
        feature.sourceType = type;
        feature.sourceId = std::move(id);
        OGREnvelope box;
        shape.getEnvelope(&box);
        feature.bounds = chart::FeatureBounds{box.MinX, box.MinY, box.MaxX, box.MaxY};
        feature.geometry.resize(shape.WkbSize());
        require(shape.exportToWkb(wkbNDR, feature.geometry.data(), wkbVariantIso) == OGRERR_NONE,
                "Cannot encode basic symbol fixture");
        return feature;
    };
    // Names like those of CM93 objects, which are not S-57 long names.
    auto& buoy = add("BOYLAT", "F0.0.1", OGRPoint(-71.00, 42.0)); // 1
    buoy.sourceAttributes = {{"BOYSHP", std::int64_t{4}}, {"OBJNAM", std::string("Reef")}};
    buoy.links.push_back({chart::RecordKind::feature, {}, "F0.0.2", {}, "2"});
    add("TOPMAR", "F0.0.2", OGRPoint(-71.00, 42.0)).sourceAttributes.push_back({"TOPSHP", std::int64_t{1}}); // 2
    auto& lighthouse = add("LNDMRK", "F0.0.3", OGRPoint(-70.99, 42.0));                                        // 3
    lighthouse.links.push_back({chart::RecordKind::feature, {}, "F0.0.4", {}, "2"});
    add("LIGHTS", "F0.0.4", OGRPoint(-70.99, 42.0)).sourceAttributes = {{"VALNMR", 20.0}, {"COLOUR", std::string("1")}}; // 4
    add("PILBOP", "F0.0.5", OGRPoint(-70.98, 42.0)); // 5
    add("GATCON", "F0.0.6", OGRPoint(-70.97, 42.0)); // 6
    auto& text = add("NEWOBJ", "F0.0.7", OGRPoint(-70.96, 42.0)); // 7
    text.sourceAttributes = {{"CLSNAM", std::string(chart::chartTextClass)}, {"OBJNAM", std::string("Academy Bay")}};
    OGRLineString route;
    route.addPoint(-70.95, 42.0);
    route.addPoint(-70.94, 42.005);
    add("NEWOBJ", "F0.0.8", route).sourceAttributes.push_back({"SYMINS", std::string("LS(DASH,1,CHMGD)")}); // 8

    std::map<std::size_t, std::size_t> textured, figures, solid;
    chart::compileEnc(scratch / "TESTMARK.000", chart::chartRecords(data), [&](const chart::Tile& tile) {
        for (const auto& range : tile.featureRanges) {
            for (auto i = range.firstVertex; i < range.firstVertex + range.vertexCount; ++i) {
                const auto& vertex = tile.vertices[i];
                if (vertex.u >= 0) {
                    require(vertex.u <= 1 && vertex.v >= 0 && vertex.v <= 1, "A basic symbol points outside the atlas");
                    ++textured[range.record];
                } else ++(chart::isDisplayFigure(vertex) ? figures : solid)[range.record];
            }
        }
    }, scratch, {});
    for (const std::size_t record : {1, 2, 3, 4, 5, 6, 7})
        require(textured[record], ("A basic symbol or label is not drawn from the atlas: " + std::to_string(record)).c_str());
    for (const std::size_t record : {1, 2, 3, 5, 6, 7})
        require(!figures[record] && !solid[record], ("A basic symbol turns with the chart: " + std::to_string(record)).c_str());
    require(figures[4], "The ring of a light has no smooth pen");
    require(solid[8] || textured[8], "The line of a new object is missing");
}

// Suggested commands must work on the cache in use.
void testCacheDirectoryOption() {
    const auto usual = chart::defaultCacheDirectory();
    require(chart::cacheDirectoryOption(usual).empty() && chart::cacheDirectoryOption({}).empty(),
            "The default cache needs no option");
    require(chart::cacheDirectoryOption("/srv/charts-2") == " --cache-dir /srv/charts-2" &&
            chart::cacheDirectoryOption("/srv/my charts") == " --cache-dir '/srv/my charts'" &&
            chart::cacheDirectoryOption("/srv/$(id)'s") == " --cache-dir '/srv/$(id)'\\''s'",
            "A cache path is not quoted for the shell");
}

void testCoverageSubdivision(const std::filesystem::path& scratch) {
    chart::CoverageSpool coverage(scratch, {});
    const std::unique_ptr<std::remove_pointer_t<GEOSContextHandle_t>, decltype(&GEOS_finish_r)>
        context(GEOS_init_r(), GEOS_finish_r);
    require(context != nullptr, "Cannot initialize coverage fixture");
    const auto ctx = context.get();
    const auto addRectangle = [&](bool included, double west, double south, double east, double north) {
        const auto destroy = [ctx](GEOSGeometry* geometry) { GEOSGeom_destroy_r(ctx, geometry); };
        const std::unique_ptr<GEOSGeometry, decltype(destroy)> rectangle(
            GEOSGeom_createRectangle_r(ctx, west, south, east, north), destroy);
        require(rectangle != nullptr, "Cannot create coverage fixture rectangle");
        coverage.add(included, ctx, rectangle.get());
    };
    addRectangle(true, 0, 0, 32, 32);
    double singleArea{};
    std::size_t blocks{};
    coverage.replay(15, [&](auto partContext, const auto* shape) {
        double value{};
        require(GEOSArea_r(partContext, shape, &value) == 1, "Invalid rectangular coverage block");
        singleArea += value;
        ++blocks;
    });
    require(blocks == 9 && singleArea == 1024, "Single coverage lost partial edge blocks");
    addRectangle(true, 16, 0, 48, 32);
    // Place enough independent holes in the first block to exceed the
    // coordinate limit before triangulation, even though each input is small.
    constexpr int holesPerSide = 21;
    for (int y = 1; y <= holesPerSide; ++y) {
        for (int x = 1; x <= holesPerSide; ++x) {
            addRectangle(false, x, y, x + 0.5, y + 0.5);
        }
    }
    std::size_t parts{};
    double area{};
    coverage.replay(32, [&](auto partContext, const auto* geometry) {
        require(GEOSGetNumCoordinates_r(partContext, geometry) < holesPerSide * holesPerSide * 5,
                "Dense ENC coverage reached triangulation without subdivision");
        double partArea{};
        require(GEOSArea_r(partContext, geometry, &partArea) == 1,
                "Cannot measure the area of a subdivided ENC coverage block");
        area += partArea;
        ++parts;
    });
    constexpr double expected = 48 * 32 - holesPerSide * holesPerSide * 0.25;
    require(parts > 2 && std::abs(area - expected) < 1e-8,
            "Coverage subdivision must preserve the union of inclusions minus all exclusions");
}

// Large depth areas are scanned instead of prepared. Both ways must agree with GEOS.
void testSurroundingDepth(const std::filesystem::path& scratch) {
    using namespace chart::native_enc_detail;
    const std::unique_ptr<std::remove_pointer_t<GEOSContextHandle_t>, decltype(&GEOS_finish_r)>
        context(GEOS_init_r(), GEOS_finish_r);
    // A square with a square hole, and a deeper triangle beside it. More points on the edges make them large.
    const auto shapes = [](int pointsPerEdge) {
        const auto ring = [&](std::initializer_list<std::pair<double, double>> corners) {
            std::ostringstream text;
            text << std::setprecision(17) << '(' << corners.begin()->first << ' ' << corners.begin()->second;
            for (auto corner = corners.begin(); std::next(corner) != corners.end(); ++corner) {
                for (int i = 1; i <= pointsPerEdge; ++i) {
                    const auto part = static_cast<double>(i) / pointsPerEdge;
                    text << ',' << std::lerp(corner->first, std::next(corner)->first, part) << ' '
                         << std::lerp(corner->second, std::next(corner)->second, part);
                }
            }
            text << ')';
            return text.str();
        };
        return std::array{
            "MULTIPOLYGON((" + ring({{0, 0}, {8, 0}, {8, 8}, {0, 8}, {0, 0}}) + ',' + ring({{2, 2}, {2, 4}, {4, 4}, {4, 2}, {2, 2}}) + "))",
            "POLYGON(" + ring({{8, 0}, {16, 0}, {8, 8}, {8, 0}}) + ')'};
    };
    struct Case { double x, y; std::optional<double> depth; };
    constexpr Case cases[]{
        {1, 1, 5}, {3, 3, {}}, {3, 5, 5}, {5, 2, 5}, // Inside, in the hole, and level with its edges.
        {0, 0, 5}, {3, 8, 5}, {0, 3, 5}, {2, 3, 5}, {3, 4, 5}, {4, 4, 5}, // On the edges and corners.
        {-1, 0, {}}, {-1, 3, {}}, {-1, 4, {}}, {9, 8, {}}, {3, 9, {}}, // Outside.
        {8, 3, 10}, {10, 3, 10}, {12, 4, 10}, {12, 4.5, {}}, {16, 0, 10}, {17, 0, {}}};
    for (const int pointsPerEdge : {1, 1024}) {
        DepthSpool spool(scratch / ("depths" + std::to_string(pointsPerEdge)), context.get(), {});
        double depth = 0;
        for (const auto& wkt : shapes(pointsPerEdge)) {
            const GeosGeometry shape(GEOSGeomFromWKT_r(context.get(), wkt.c_str()), GeosDeleter{context.get()});
            require(shape != nullptr, "Invalid depth area");
            spool.add(shape.get(), depth += 5);
        }
        for (const auto& [x, y, expected] : cases) {
            const GeosGeometry point(GEOSGeom_createPointFromXY_r(context.get(), x, y), GeosDeleter{context.get()});
            const auto problem = "Wrong surrounding depth at " + std::to_string(x) + ", " + std::to_string(y) + " with " +
                                 std::to_string(pointsPerEdge) + " points per edge";
            require(spool.deepest(point.get()) == expected, problem.c_str());
        }
    }
}

void testChartOneLabelSpool(const std::filesystem::path& scratch) {
    const auto workspace = scratch / "chart-one-label-layout";
    std::filesystem::create_directory(workspace);
    chart::CatalogueMarkSpool marks(workspace, {});
    // Distinct marks and soundings used to hit limits on the full Chart 1 cell.
    constexpr std::size_t observations = 1'050;
    for (std::size_t i = 0; i < observations; ++i) {
        const auto x = static_cast<float>(i + 10);
        marks.append(chart::EncPoint{x, 0, "MORFAC", {}});
        marks.append(chart::Sounding{x, 0, 5});
    }
    const auto appendLabel = [&](std::uint64_t source, double x, bool movable) {
        const auto id = marks.appendChartOneLabel({
            .pixels = {-5, -5, 5, 5}, .anchor = {x, 0}, .worldUnitsPerPixel = 1,
            .sourceOrder = source, .movable = movable,
        });
        chart::SymbolInstance symbol{};
        symbol.sourceOrder = source;
        marks.appendSymbol(symbol, std::nullopt, id);
    };
    // The second movable label is staged first. Global placement must honor
    // the immovable label and then both movable labels in source order.
    appendLabel(30, 2, true);
    appendLabel(10, 1, true);
    appendLabel(40, 0, false);
    std::size_t points{};
    std::size_t soundings{};
    std::size_t batches{};
    marks.forEachBatch(14'000, [&](chart::EncScene& batch) {
        require(batch.points.size() <= 256 && batch.soundings.size() <= 128,
                "Chart 1 portrayal exceeded the bounded mark batch");
        points += batch.points.size();
        soundings += batch.soundings.size();
        ++batches;
    }, {});
    require(points == observations && soundings == observations && batches > 2,
            "A large Chart 1 cell must replay every distinct point and sounding");
    marks.placeChartOneLabels(14'000, {});
    std::vector<std::pair<std::uint64_t, float>> positions;
    marks.replaySymbols([&](const chart::SymbolInstance& symbol, auto) {
        positions.emplace_back(symbol.sourceOrder, symbol.anchor_y);
    }, {});
    require(positions == std::vector<std::pair<std::uint64_t, float>>{{10, -13}, {30, 13}, {40, 0}},
            "Chart 1 global layout changed cross-anchor displacement or source order");
}

void testColdPreparation(int zonesPerSide, bool benchmark = false) {
    const ScratchDirectory scratch("cold-enc");
    const auto input = scratch.path / "TESTCOLD.000";
    writeLargeS57Cell(input, zonesPerSide);
    const auto size = std::filesystem::file_size(input);
    constexpr std::size_t temporaryLimit = 8 * MiB;
    constexpr std::size_t pageLimit = 2 * MiB;
    require(4 * MiB + 6 * size > temporaryLimit, "Cold ENC fixture must exceed the old admission estimate");

    chart::ChartSources sources;
    sources.cacheDirectory = scratch.path / "prepared";
    sources.localInputs.push_back(input);
    sources.offline = true;
    sources.meshRequest.residentLimit = pageLimit;
    sources.resources = std::make_shared<chart::ResourceManager>(
        chart::ResourceBudgets{.cpuBytes = 24 * MiB, .temporaryBytes = temporaryLimit});
    chart::WorkerPool workers(1, sources.resources);
    auto page = [&](chart::Bounds view) {
        sources.meshRequest.viewport = chart::ChartPageRequest{view, view};
        std::optional<chart::Chart> loaded;
        chart::streamCharts(sources, [&](chart::Chart chart) { loaded.emplace(std::move(chart)); }, {}, {}, &workers);
        require(loaded && loaded->meshPage && !loaded->tiles.empty(),
                "Oversized ENC preparation must return its requested page");
        require(chart::residentBytes(*loaded) < pageLimit, "Oversized ENC page exceeds its residency budget");
        require(chart::chartMeshCovers(loaded->bounds, loaded->meshPage, view),
                "Oversized ENC page does not cover its requested viewport");
        return std::move(*loaded);
    };
    const auto started = std::chrono::steady_clock::now();
    const auto first = page(zoneBounds(0, 0));
    const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started);
    const auto usage = sources.resources->snapshot();
    require(first.atlas && first.atlas->basic && first.atlas->hasPixels(),
            "The prepared chart does not say that its symbols are simplified");
    const auto vertices = [](const chart::Chart& loaded) {
        return std::accumulate(loaded.tiles.begin(), loaded.tiles.end(), std::size_t{},
            [](std::size_t total, const chart::Tile& tile) { return total + tile.vertices.size(); });
    };
    // The source has two endpoint nodes and the interior coordinates per line.
    constexpr auto regionVertices = 6 * contoursPerZone * (interiorPoints + 1);
    require(vertices(first) == regionVertices, "First cold page lost contour segments");
    require(usage.peakTemporaryBytes > 0 && usage.peakTemporaryBytes <= temporaryLimit &&
                usage.bytes[static_cast<std::size_t>(chart::ResourceKind::preparation)] == 0,
            "Cold ENC preparation must release its working reservation and stay within budget");
    if (benchmark) {
        struct rusage memory{};
        require(getrusage(RUSAGE_SELF, &memory) == 0, "Cannot read cold ENC process memory");
        // Count the exact mesh produced by the measured run without decoding it.
        sources.meshRequest = {.viewport = {}, .residentLimit = pageLimit, .metadataOnly = true};
        std::optional<chart::ChartGeometryCounts> geometry;
        chart::streamCharts(sources, [&](chart::Chart entry) { geometry = entry.geometryCounts; }, {}, {}, &workers);
        require(geometry && geometry->triangles * 3 == regionVertices * zonesPerSide * zonesPerSide,
                "The complete prepared mesh lost contour segments");
        std::cout << "zones=" << zonesPerSide * zonesPerSide << " source_bytes=" << size
                  << " complete_vertices=" << geometry->triangles * 3
                  << " page_vertices=" << vertices(first) << " page_bytes=" << chart::residentBytes(first)
                  << " peak_temporary_bytes=" << usage.peakTemporaryBytes << " peak_rss_kib=" << memory.ru_maxrss
                  << " elapsed_s=" << elapsed.count() << '\n';
        return;
    }
    const auto second = page(zoneBounds(zonesPerSide - 1, zonesPerSide - 1));
    require(vertices(second) == regionVertices && first.bounds == second.bounds &&
                first.encSource.fingerprint == second.encSource.fingerprint && first.meshPage != second.meshPage,
            "Cold preparation must preserve distant geometry in the published mesh");
    const auto original = chart::readChartDataset(input);
    const auto checkPicks = [&](const chart::Chart& page, chart::Bounds view) {
        std::set<std::uint32_t> picked;
        std::size_t attributedVertices = 0;
        for (const auto& tile : page.tiles) {
            for (const auto& range : tile.featureRanges) {
                require(range.record > 0 && range.record <= original.features.size(),
                        "Streamed geometry used an invalid record number");
                const auto& feature = original.features[range.record - 1];
                require(feature.kind == chart::RecordKind::feature && feature.sourceType == "DEPCNT" && feature.bounds,
                        "Streamed picking must count spatial records in source order");
                const auto& extent = *feature.bounds;
                const auto lower = chart::mercator(extent.minX, extent.minY);
                const auto upper = chart::mercator(extent.maxX, extent.maxY);
                require(view.contains({lower.x, lower.y, upper.x, upper.y}),
                        "Streamed mesh attributed the viewport to a different contour");
                attributedVertices += range.vertexCount;
                picked.insert(range.record);
            }
        }
        require(picked.size() == contoursPerZone && attributedVertices == regionVertices,
                "A cold or reopened page lost pick attribution");
    };
    checkPicks(first, zoneBounds(0, 0));
    checkPicks(second, zoneBounds(zonesPerSide - 1, zonesPerSide - 1));

    // The headless prepare-only operation has no viewport from which to page.
    // Give it an empty cache so it must compile every tile with the same limit.
    sources.cacheDirectory = scratch.path / "prepare-only";
    sources.meshRequest = {.residentLimit = pageLimit, .metadataOnly = true};
    std::optional<chart::Chart> summary;
    chart::streamCharts(sources, [&](chart::Chart chart) { summary.emplace(std::move(chart)); }, {}, {}, &workers);
    require(summary && summary->tiles.empty() && summary->geometryCounts && summary->geometryCounts->tiles > 0 &&
                summary->geometryCounts->triangles ==
                    static_cast<std::size_t>(regionVertices / 3 * zonesPerSide * zonesPerSide) &&
                summary->bounds == first.bounds && summary->encSource.fingerprint == first.encSource.fingerprint,
            "Cold prepare-only must report the complete mesh without decoding its tiles");

    sources.cacheDirectory = scratch.path / "cancelled";
    std::stop_source cancellation;
    std::stop_source stopHoldingWorker;
    std::future<bool> blocker;
    const auto filename = input.filename().string();
    const auto holdWorker = [&](const chart::LoadProgress& progress) {
        if (blocker.valid() || progress.label != filename) return;
        // The compiler is initialized by this point. Hold the sole worker
        // ahead of the job this progress notification is about to queue.
        blocker = workers.submit(chart::Priority::criticalOverlay, [&] {
            constexpr auto priority = static_cast<std::size_t>(chart::Priority::visibleChart);
            while (!stopHoldingWorker.stop_requested()) {
                if (workers.snapshot().queued[priority] != 0) {
                    cancellation.request_stop();
                    return true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return false;
        });
    };
    const auto finishBlocker = [&] {
        stopHoldingWorker.request_stop();
        return blocker.valid() && blocker.get();
    };
    bool returnedChart = false;
    try {
        chart::streamCharts(sources, [&](chart::Chart) { returnedChart = true; }, holdWorker,
                           cancellation.get_token(), &workers);
    } catch (...) {
        finishBlocker();
        throw;
    }
    require(finishBlocker() && !returnedChart, "Cancelling a queued cold ENC must prevent chart publication");
    chart::InventoryStore inventory(sources.cacheDirectory / "chart-inventory.sqlite");
    require(!inventory.generationProtected(first.encSource.fingerprint),
            "Cancelling a cold ENC must leave its generation unpublished");
    require(std::ranges::none_of(
                std::filesystem::recursive_directory_iterator(sources.cacheDirectory),
                [](const auto& entry) { return entry.path().extension() == ".mesh"; }),
            "Cancelling a cold ENC must leave no published mesh");
    testCoincidentMotifBatches(scratch.path);
    testSoundingObstacleLookup(scratch.path);
    testBasicAidAssociations(scratch.path);
    testBasicSymbolParts();
    testBasicCoverage(scratch.path);
    testCacheDirectoryOption();
    testBasicSymbolDrawing(scratch.path);
    testCoverageSubdivision(scratch.path);
    testChartOneLabelSpool(scratch.path);
    testSurroundingDepth(scratch.path);
}

} // namespace

int main(int argc, char** argv) {
    try {
        GDALAllRegister();
        if (argc != 1) {
            if (argc == 2 && std::string_view(argv[1]) == "--benchmark-safety") {
                testGeometryScale(true);
                return 0;
            }
            if (argc == 2 && std::string_view(argv[1]) == "--s101") {
                testS101Charts(ScratchDirectory("s101-charts").path);
                return EXIT_SUCCESS;
            }
            if (argc != 3 || std::string_view(argv[1]) != "--benchmark-cold-enc") {
                throw std::invalid_argument("Usage: enc-features-tests [--s101 | --benchmark-safety | --benchmark-cold-enc ZONES_PER_SIDE]");
            }
            const auto zones = std::stoi(argv[2]);
            if (zones < 6 || zones > 24) throw std::invalid_argument("Use 6 through 24 zones per side");
            testColdPreparation(zones, true);
            return EXIT_SUCCESS;
        }
        testEmptyS57ReuseRecord();
        testS57SliceUpdates();
        {
            const ScratchDirectory scratch("inland-portrayal");
            testInlandProfile(scratch.path);
        }
        testInlandOverviewRefresh();
        testInlandLineScale();
        testAnchorBerthName(ScratchDirectory("berth-name").path);
        testCommunityPlaceName(ScratchDirectory("osea-geography").path);
        testGeometryScale();
        testAreaGeometryLockRejectsFifo();
        testNoEmptyGeometryDatabase();
        testAreaGeometryInterruptedCreation();
        testAreaGeometryCacheRejectsIncompatibleSchema();
        testAreaGeometryCacheRejectsOrphanTriangles();
        testNonblockingCacheLockReportsContention();
        testLargePolygonHoles();
        testSharedAreaSpill();
        testDisconnectedAreaCuts();
        testColdPreparation(6);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
