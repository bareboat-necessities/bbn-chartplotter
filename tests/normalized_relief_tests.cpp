/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store.hpp"
#include "charts/inventory_store.hpp"
#include "terrain/terrain.hpp"
#include "cache/cache_file.hpp"

#include <gdal_priv.h>
#include <ogrsf_frmts.h>

#include <array>
#include <cmath>
#include <cstdlib>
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
        testOccludedSoundings(root.path / "occluded.tif");
        testRasterScanlines(root.path);
        testSmallSpatialQuery(root.path / "small-spatial.sqlite");
        std::cout << "Normalized relief tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
