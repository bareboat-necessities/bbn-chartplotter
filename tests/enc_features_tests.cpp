/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/chart_plan.hpp"
#include "charts/charts.hpp"
#include "enc/enc.hpp"
#include "enc/feature_model.hpp"
#include "portrayal/enc.hpp"
#include "scheduler/worker_pool.hpp"
#include "terrain/enc_features.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <utility>
#include <vector>

#include <gdal_priv.h>
#include <ogrsf_frmts.h>

namespace {

using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;
using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;
using Transform = std::unique_ptr<OGRCoordinateTransformation, decltype(&OCTDestroyCoordinateTransformation)>;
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

void addFeature(OGRLayer& layer, const OGRGeometry* geometry, NumericFields fields,
                const char* quality = nullptr) {
    Feature feature(OGRFeature::CreateFeature(layer.GetLayerDefn()), &OGRFeature::DestroyFeature);
    if (geometry) {
        require(feature->SetGeometry(geometry) == OGRERR_NONE, "Cannot set fixture geometry");
    }
    for (const auto& [name, value] : fields) {
        feature->SetField(name, value);
    }
    if (quality) {
        const char* const codes[]{quality, nullptr};
        feature->SetField("QUASOU", codes);
    }
    require(layer.CreateFeature(feature.get()) == OGRERR_NONE, "Cannot write fixture feature");
}

void addPoint(OGRLayer& layer, double x, double north, NumericFields fields,
              const char* quality = nullptr) {
    const OGRPoint point(x, north);
    addFeature(layer, &point, fields, quality);
}

void testGeometryScale() {
    struct TempCell {
        const std::filesystem::path path = std::string(CPLGenerateTempFilename("feature-scale")) + ".000";
        ~TempCell() { VSIUnlink(path.c_str()); }
    } cell;
    constexpr int denominator = 23'000;
    const auto write_feature = [](GDALDataset& dataset, const char* name, const OGRGeometry* geometry,
                                  NumericFields fields, int edge_id = 0, StringListFields lists = {}) {
        auto* layer = dataset.GetLayerByName(name);
        require(layer != nullptr, "No S-57 fixture layer");
        Feature feature(OGRFeature::CreateFeature(layer->GetLayerDefn()), &OGRFeature::DestroyFeature);
        for (const auto& [field, value] : fields) feature->SetField(field, value);
        for (const auto& [field, value] : lists) feature->SetField(field, value);
        if (geometry) require(feature->SetGeometry(geometry) == OGRERR_NONE, "Cannot set S-57 fixture geometry");
        if (edge_id) {
            for (const auto& [field, value] : std::initializer_list<std::pair<const char*, int>>{
                {"NAME_RCNM", 130}, {"NAME_RCID", edge_id}, {"ORNT", 1}, {"USAG", 1}, {"MASK", 2},
            }) {
                feature->SetField(field, 1, &value);
            }
        }
        require(layer->CreateFeature(feature.get()) == OGRERR_NONE, "Cannot write S-57 fixture record");
    };
    {
        auto* driver = GetGDALDriverManager()->GetDriverByName("S57");
        require(driver != nullptr, "GDAL S-57 driver unavailable");
        const char* options[]{"S57_CSCL=14000", nullptr};
        const Dataset dataset(driver->Create(cell.path.c_str(), 0, 0, 0, GDT_Unknown, options), &GDALClose);
        require(dataset != nullptr, "Cannot create S-57 scale cell");
        const OGRPoint start(0.0, 0.0);
        const OGRPoint end(0.02, 0.0);
        write_feature(*dataset, "ConnectedNode", &start, {{"RCNM", 120}, {"RCID", 1}, {"RVER", 1}, {"RUIN", 1}});
        write_feature(*dataset, "ConnectedNode", &end, {{"RCNM", 120}, {"RCID", 2}, {"RVER", 1}, {"RUIN", 1}});
        const auto write_edge = [&](int id, int last_node, const OGRLineString& edge) {
            write_feature(*dataset, "Edge", &edge, {
                {"RCNM", 130}, {"RCID", id}, {"RVER", 1}, {"RUIN", 1},
                {"NAME_RCNM_0", 120}, {"NAME_RCID_0", 1}, {"ORNT_0", 255}, {"USAG_0", 255},
                {"TOPI_0", 1}, {"MASK_0", 255}, {"NAME_RCNM_1", 120}, {"NAME_RCID_1", last_node},
                {"ORNT_1", 255}, {"USAG_1", 255}, {"TOPI_1", 2}, {"MASK_1", 255},
            });
        };
        OGRLineString edge;
        edge.addPoint(0.01, 0.005);
        write_edge(1, 2, edge);
        edge.empty();
        edge.addPoint(0.02, 0.0);
        edge.addPoint(0.02, 0.02);
        edge.addPoint(0.0, 0.02);
        write_edge(2, 1, edge);
        write_feature(*dataset, "DEPCNT", nullptr,
            {{"RCID", 1}, {"PRIM", 2}, {"GRUP", 2}, {"OBJL", 43}, {"RVER", 1},
             {"FIDN", 1}, {"FIDS", 1}, {"AGEN", 540}, {"VALDCO", 10}, {"SCAMIN", denominator}}, 1);
        write_feature(*dataset, "BUAARE", nullptr,
            {{"RCID", 2}, {"PRIM", 3}, {"GRUP", 2}, {"OBJL", 13}, {"RVER", 1},
             {"FIDN", 2}, {"FIDS", 1}, {"AGEN", 540}, {"SCAMIN", denominator}}, 2);
        const char* const qualifiers[]{"1", "", "4", nullptr};
        const char* const surfaces[]{"4", "1", "17", nullptr};
        write_feature(*dataset, "SBDARE", nullptr,
            {{"RCID", 3}, {"PRIM", 3}, {"GRUP", 2}, {"OBJL", 121}, {"RVER", 1},
             {"FIDN", 3}, {"FIDS", 1}, {"AGEN", 540}, {"SCAMIN", denominator}}, 2,
            {{"NATQUA", qualifiers}, {"NATSUR", surfaces}});
        write_feature(*dataset, "LNDARE", nullptr,
            {{"RCID", 4}, {"PRIM", 3}, {"GRUP", 2}, {"OBJL", 71}, {"RVER", 1},
             {"FIDN", 4}, {"FIDS", 1}, {"AGEN", 540}, {"SCAMIN", denominator}}, 2);
    }

    const auto model = chart::readChartDataset(cell.path);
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
    std::filesystem::create_directories(root / "storage");
    std::filesystem::create_directory_symlink("storage", root / "cache-link");
    chart::ChartSources sources;
    sources.cacheDirectory = (root / "cache-link").lexically_relative(std::filesystem::current_path());
    sources.localInputs.push_back(cell.path);
    sources.offline = true;
    chart::WorkerPool workers(1);
    std::size_t charts{};
    chart::streamCharts(sources, [&](chart::Chart) { ++charts; }, {}, {}, &workers);
    require(charts == 1, "A symlinked cache root prevented chart publication");
    const auto prepared = std::ranges::count_if(
        std::filesystem::recursive_directory_iterator(root / "storage" / "dataset-generations"),
        [](const auto& entry) { return entry.path().extension() == ".mesh" && entry.path().parent_path().filename() == "basic"; });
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
}

void populate(GDALDataset& dataset, OGRSpatialReference& srs) {
    auto& dsid = createLayer(dataset, srs, "DSID", wkbNone,
                            {{"DSPM_VDAT", OFTInteger}, {"DSPM_SDAT", OFTInteger}});
    addFeature(dsid, nullptr, {{"DSPM_VDAT", 16.0}, {"DSPM_SDAT", 12.0}});

    auto& regional = createLayer(dataset, srs, "M_VDAT", wkbPolygon, {{"VERDAT", OFTInteger}});
    OGRLinearRing ring;
    ring.addPoint(1740.0, 100.0);
    ring.addPoint(1760.0, 100.0);
    ring.addPoint(1760.0, 120.0);
    ring.addPoint(1740.0, 120.0);
    ring.closeRings();
    OGRPolygon polygon;
    require(polygon.addRing(&ring) == OGRERR_NONE, "Cannot build fixture polygon");
    addFeature(regional, &polygon, {{"VERDAT", 3.0}});

    auto& wrecks = createLayer(dataset, srs, "WRECKS", wkbPoint,
                              {{"VALSOU", OFTReal}, {"QUASOU", OFTStringList}});
    addPoint(wrecks, 1000.0, 200.0, {{"VALSOU", 5.75}});
    addPoint(wrecks, 1100.0, 200.0, {{"VALSOU", -2.25}});
    addPoint(wrecks, 1200.0, 200.0, {{"VALSOU", 30.0}}, "2");
    addPoint(wrecks, 1300.0, 200.0, {{"VALSOU", 31.0}}, "5");
    addPoint(wrecks, 1400.0, 200.0, {{"VALSOU", 32.0}}, "6");
    addPoint(wrecks, 1500.0, 200.0, {{"VALSOU", 33.0}}, "7");
    addPoint(wrecks, 1600.0, 200.0, {});
    addPoint(wrecks, 2100.0, 200.0, {{"VALSOU", 34.0}}, "3");
    addPoint(wrecks, 2200.0, 200.0, {{"VALSOU", 35.0}}, "4");
    addPoint(wrecks, 2300.0, 200.0, {{"VALSOU", 36.0}}, "8");
    addPoint(wrecks, 2400.0, 200.0, {{"VALSOU", 37.0}}, "9");

    auto& rocks = createLayer(dataset, srs, "UWTROC", wkbPoint,
                              {{"VALSOU", OFTReal}, {"WATLEV", OFTInteger}});
    addPoint(rocks, 1700.0, 200.0, {{"VALSOU", -1.75}, {"WATLEV", 4.0}});
    addPoint(rocks, 1800.0, 200.0, {{"WATLEV", 3.0}});

    auto& obstructions = createLayer(dataset, srs, "OBSTRN", wkbUnknown,
                                     {{"VALSOU", OFTReal}, {"WATLEV", OFTInteger}});
    addPoint(obstructions, 1900.0, 200.0, {{"VALSOU", 1.25}});
    OGRLinearRing hazardRing;
    hazardRing.addPoint(1980.0, 180.0);
    hazardRing.addPoint(2020.0, 180.0);
    hazardRing.addPoint(2020.0, 220.0);
    hazardRing.addPoint(1980.0, 220.0);
    hazardRing.closeRings();
    OGRPolygon hazardArea;
    require(hazardArea.addRing(&hazardRing) == OGRERR_NONE, "Cannot build obstruction area");
    addFeature(obstructions, &hazardArea, {{"WATLEV", 3.0}});

    auto& pipelines = createLayer(dataset, srs, "PIPSOL", wkbLineString,
                                    {{"DRVAL1", OFTReal}, {"WATLEV", OFTInteger}, {"BURDEP", OFTReal}});
    constexpr double pipeNorth = 320.0;
    const auto pipe = [&](double x, NumericFields fields) {
        OGRLineString trace;
        trace.addPoint(x - 45.0, pipeNorth);
        trace.addPoint(x + 45.0, pipeNorth);
        addFeature(pipelines, &trace, fields);
    };
    pipe(1100.0, {{"WATLEV", 3.0}, {"DRVAL1", 14.0}});
    pipe(1300.0, {{"WATLEV", 3.0}, {"BURDEP", 2.0}});
    pipe(1500.0, {{"WATLEV", 2.0}});

    auto& pylons = createLayer(dataset, srs, "PYLONS", wkbPoint, {});
    addPoint(pylons, 1750.0, 110.0, {}); // Inside the fixture's DEPARE polygon below.
    addPoint(pylons, 1850.0, 110.0, {}); // Outside any wet area.

    auto& structures = createLayer(dataset, srs, "LNDMRK", wkbPoint,
                                    {{"ELEVAT", OFTReal}, {"VERLEN", OFTReal}, {"HEIGHT", OFTReal},
                                     {"VERDAT", OFTInteger}});
    addPoint(structures, 1500.0, 110.0, {{"ELEVAT", 3.0}, {"VERLEN", 100.0}, {"HEIGHT", 12.75}});
    addPoint(structures, 1600.0, 110.0, {{"ELEVAT", 5.0}, {"VERLEN", 7.0}});
    addPoint(structures, 1700.0, 110.0, {{"VERLEN", 14.0}});
    addPoint(structures, 1750.0, 110.0, {{"HEIGHT", 8.0}}); // M_VDAT explicitly differs.
    addPoint(structures, 1800.0, 110.0, {{"HEIGHT", 9.0}, {"VERDAT", 3.0}});

    auto& spot = createLayer(dataset, srs, "LNDELV", wkbUnknown, {{"ELEVAT", OFTReal}});
    addPoint(spot, 1600.0, 450.0, {{"ELEVAT", 0.6}});
    OGRLineString line;
    line.addPoint(2000.0, 500.0);
    line.addPoint(2400.0, 500.0);
    addFeature(spot, &line, {{"ELEVAT", 2.0}});

    auto& bridges = createLayer(dataset, srs, "BRIDGE", wkbLineString,
                              {{"VERCLR", OFTReal}, {"VERCCL", OFTReal}, {"VERCOP", OFTReal},
                               {"VERCSA", OFTReal}, {"VERDAT", OFTInteger}});
    addFeature(bridges, &line, {{"VERCLR", 20.0}, {"VERCCL", 15.0}, {"VERCOP", 44.0},
                               {"VERCSA", 20.0}, {"VERDAT", 12.0}});

    auto& tunnels = createLayer(dataset, srs, "TUNNEL", wkbLineString, {{"VERCLR", OFTReal}});
    addFeature(tunnels, &line, {{"VERCLR", 12.0}});

    auto& berth = createLayer(dataset, srs, "BERTHS", wkbPoint, {{"DRVAL1", OFTReal}});
    addPoint(berth, 1950.0, 430.0, {{"DRVAL1", 6.0}});

    auto& fairway = createLayer(dataset, srs, "FAIRWY", wkbLineString,
                                {{"DRVAL1", OFTReal}, {"DRVAL2", OFTReal}});
    OGRLineString fairwayLine;
    fairwayLine.addPoint(2050.0, 430.0);
    fairwayLine.addPoint(2250.0, 430.0);
    addFeature(fairway, &fairwayLine, {{"DRVAL1", 8.0}, {"DRVAL2", 13.0}});

    auto& areas = createLayer(dataset, srs, "DEPARE", wkbPolygon, {{"DRVAL1", OFTReal}});
    addFeature(areas, &polygon, {{"DRVAL1", 12.0}});
}

void checkMarkers(const harbor::Mesh& mesh) {
    require(!mesh.vertices.empty() && !mesh.indices.empty() && mesh.indices.size() % 3 == 0,
            "Unexpected marker mesh topology");
    std::vector<bool> drawn(mesh.vertices.size());
    for (const auto index : mesh.indices) {
        require(index < mesh.vertices.size(), "An ENC marker index is out of bounds");
        drawn[index] = true;
    }
    require(std::ranges::all_of(drawn, [](bool used) { return used; }),
            "An ENC marker vertex is never drawn");
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        const auto material = mesh.vertices[mesh.indices[i]].material;
        require(mesh.vertices[mesh.indices[i + 1]].material == material &&
                    mesh.vertices[mesh.indices[i + 2]].material == material,
                "An ENC marker triangle uses multiple materials");
    }
}

bool markerAt(const harbor::Mesh& mesh, float x, float y, float z, harbor::VertexMaterial material) {
    // The test locations isolate symbols from one another, even when they share
    // the same horizontal coordinate. Check the symbol bounds without assuming
    // a common vertex layout for diamonds and unknown-depth crosses.
    constexpr float horizontalRadius = 20.0F;
    constexpr float verticalRadius = 2.0F;
    constexpr float inf = std::numeric_limits<float>::infinity();
    std::array<float, 3> minimum{inf, inf, inf};
    std::array<float, 3> maximum{-inf, -inf, -inf};
    for (const auto& vertex : mesh.vertices) {
        if (vertex.material != harbor::materialCode(material) ||
            std::abs(vertex.x - x) > horizontalRadius || std::abs(vertex.z - z) > horizontalRadius ||
            std::abs(vertex.y - y) > verticalRadius) {
            continue;
        }
        const std::array coordinates{vertex.x, vertex.y, vertex.z};
        for (std::size_t axis = 0; axis < coordinates.size(); ++axis) {
            minimum[axis] = std::min(minimum[axis], coordinates[axis]);
            maximum[axis] = std::max(maximum[axis], coordinates[axis]);
        }
    }
    constexpr float tolerance = 0.001F;
    return std::isfinite(minimum[0]) &&
        std::abs(std::midpoint(minimum[0], maximum[0]) - x) < tolerance &&
        std::abs(std::midpoint(minimum[1], maximum[1]) - y) < tolerance &&
        std::abs(std::midpoint(minimum[2], maximum[2]) - z) < tolerance;
}

void expectMarker(const harbor::Mesh& mesh, float x, float y, float z, harbor::VertexMaterial material,
                  const char* message) {
    require(markerAt(mesh, x, y, z, material), message);
}

bool hasSymbolAtLocation(const harbor::Mesh& mesh, float x, float z, harbor::VertexMaterial material) {
    return std::ranges::any_of(mesh.vertices, [&](const auto& vertex) {
        return vertex.material == harbor::materialCode(material) &&
            std::abs(vertex.x - x) < 20.0F && std::abs(vertex.z - z) < 20.0F;
    });
}

} // namespace

int main() {
    try {
        GDALAllRegister();
        testGeometryScale();
        auto* driver = GetGDALDriverManager()->GetDriverByName("Memory");
        require(driver != nullptr, "GDAL Memory driver unavailable");
        const Dataset fixture(driver->Create("", 0, 0, 0, GDT_Unknown, nullptr), &GDALClose);
        require(fixture != nullptr, "Cannot create ENC fixture");

        OGRSpatialReference srs;
        require(srs.importFromEPSG(3857) == OGRERR_NONE, "Cannot set projected fixture coordinates");
        populate(*fixture, srs);
        const Transform identity(OGRCreateCoordinateTransformation(&srs, &srs),
                                 &OCTDestroyCoordinateTransformation);
        require(identity != nullptr, "Cannot create test transformation");

        harbor::Mesh mesh;
        harbor::appendChartFeatures(*fixture, *identity, mesh, 12.0, 1.5);
        checkMarkers(mesh);

        using harbor::VertexMaterial;
        expectMarker(mesh, 1000.0F, -5.75F, -200.0F, VertexMaterial::depthFeature,
                     "VALSOU must be negative elevation and independent of land offset");
        expectMarker(mesh, 1100.0F, 2.25F, -200.0F, VertexMaterial::depthFeature,
                     "Negative VALSOU must place a drying object above datum");
        expectMarker(mesh, 1700.0F, 1.75F, -200.0F, VertexMaterial::depthFeature,
                     "A rock must retain its charted signed depth");
        expectMarker(mesh, 1900.0F, -1.25F, -200.0F, VertexMaterial::depthFeature,
                     "A contact obstruction must retain its charted depth");
        expectMarker(mesh, 1400.0F, -32.0F, -200.0F, VertexMaterial::depthFeature,
                     "QUASOU 6 identifies a known least depth");
        for (const float x : {1200.0F, 1300.0F, 1500.0F, 1600.0F, 1800.0F, 2100.0F, 2200.0F, 2300.0F, 2400.0F}) {
            expectMarker(mesh, x, 0.0F, -200.0F, VertexMaterial::unknownDepthFeature,
                         "A wreck or rock without a reliable least depth must have a distinct location symbol");
            require(!hasSymbolAtLocation(mesh, x, -200.0F, VertexMaterial::depthFeature),
                    "A wreck or rock without a reliable least depth became a measured contact");
        }
        require(!hasSymbolAtLocation(mesh, 1400.0F, -200.0F, VertexMaterial::unknownDepthFeature),
                "A wreck with known least depth received an unknown-depth symbol");
        require(std::ranges::any_of(mesh.vertices, [](const auto& vertex) {
            return vertex.material == harbor::materialCode(VertexMaterial::unknownDepthFeature) &&
                vertex.x >= 1980.0F && vertex.x <= 2020.0F &&
                vertex.z >= -220.0F && vertex.z <= -180.0F;
        }), "An obstruction area without depth must retain its hazard location");
        expectMarker(mesh, 1500.0F, -33.0F, -200.0F, VertexMaterial::depthLimitFeature,
                     "QUASOU 7 must retain the known safe clearance as a depth limit");
        expectMarker(mesh, 2100.0F, -34.0F, -200.0F, VertexMaterial::depthLimitFeature,
                     "A doubtful wreck depth must remain a reference value");
        expectMarker(mesh, 2200.0F, -35.0F, -200.0F, VertexMaterial::depthLimitFeature,
                     "An unreliable wreck depth must remain a reference value");
        expectMarker(mesh, 2300.0F, -36.0F, -200.0F, VertexMaterial::depthLimitFeature,
                     "A reported, unconfirmed wreck depth must remain a reference value");
        expectMarker(mesh, 2400.0F, -37.0F, -200.0F, VertexMaterial::depthLimitFeature,
                     "A wreck depth reported without survey must remain a reference value");
        require(hasSymbolAtLocation(mesh, 1100.0F, -320.0F, VertexMaterial::unknownDepthFeature),
                "A submerged pipeline needs a depth-unknown symbol when only its depth limit is charted");
        expectMarker(mesh, 1100.0F, -14.0F, -320.0F, VertexMaterial::depthLimitFeature,
                     "A pipeline depth limit must retain its charted value");
        for (const float x : {1300.0F, 1500.0F}) {
            require(!hasSymbolAtLocation(mesh, x, -320.0F, VertexMaterial::unknownDepthFeature),
                    "A buried or dry pipeline became an unknown-depth hazard");
        }
        expectMarker(mesh, 1750.0F, 0.0F, -110.0F, VertexMaterial::unknownDepthFeature,
                     "A pylon in a depth area must retain its location as a contact hazard");
        require(!hasSymbolAtLocation(mesh, 1850.0F, -110.0F, VertexMaterial::unknownDepthFeature),
                "A pylon outside a depth area became a contact hazard without wet evidence");
        expectMarker(mesh, 1950.0F, -6.0F, -430.0F, VertexMaterial::depthLimitFeature,
                     "Charted berth minimum depth is a limit");
        expectMarker(mesh, 2150.0F, -8.0F, -430.0F, VertexMaterial::depthLimitFeature,
                     "Charted fairway minimum depth is a limit");
        expectMarker(mesh, 2150.0F, -13.0F, -430.0F, VertexMaterial::depthLimitFeature,
                     "Charted fairway maximum depth is a limit");
        require(!hasSymbolAtLocation(mesh, 2150.0F, -430.0F, VertexMaterial::depthFeature) &&
                    !hasSymbolAtLocation(mesh, 2150.0F, -430.0F, VertexMaterial::unknownDepthFeature),
                "Fairway dimensions became physical hazards");
        expectMarker(mesh, 1500.0F, 14.25F, -110.0F, VertexMaterial::elevationFeature,
                     "HEIGHT is already absolute and takes priority over VERLEN");
        require(!markerAt(mesh, 1500.0F, 104.5F, -110.0F, VertexMaterial::elevationFeature),
                "A redundant VERLEN value superseded absolute HEIGHT");
        expectMarker(mesh, 1600.0F, 13.5F, -110.0F, VertexMaterial::elevationFeature,
                     "VERLEN needs a charted ELEVAT base");
        require(!hasSymbolAtLocation(mesh, 1700.0F, -110.0F, VertexMaterial::elevationFeature),
                "A charted height above an unknown base became absolute elevation");
        expectMarker(mesh, 1750.0F, 8.0F, -110.0F, VertexMaterial::elevationFeature,
                     "M_VDAT must prevent applying the cell's default height offset");
        expectMarker(mesh, 1800.0F, 9.0F, -110.0F, VertexMaterial::elevationFeature,
                     "Explicit VERDAT must prevent applying the cell's default height offset");
        expectMarker(mesh, 1600.0F, 2.1F, -450.0F, VertexMaterial::elevationFeature,
                     "Land spot elevation should be shown even without a land mesh");
        for (const auto clearance : {15.0F, 20.0F, 44.0F}) {
            expectMarker(mesh, 2200.0F, clearance, -500.0F, VertexMaterial::clearanceFeature,
                         "Bridge clearances belong at the line midpoint and in their declared datum");
        }
        require(!markerAt(mesh, 2200.0F, 12.0F, -500.0F, VertexMaterial::clearanceFeature),
                "Tunnel headroom became overhead navigation clearance");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
