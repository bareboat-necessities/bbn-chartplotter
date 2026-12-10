/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store.hpp"
#include "enc/feature_model.hpp"

#include <ogr_geometry.h>

#include <iostream>
#include <stdexcept>

namespace {

void require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

chart::ChartFeature feature(std::string id, std::string name, const OGRGeometry* geometry) {
    chart::ChartFeature result;
    result.sourceId = std::move(id);
    result.sourceType = "ACHARE";
    result.type = "AnchorageArea";
    result.attributes.push_back({"featureName", std::move(name)});
    result.sourceAttributes.push_back({"SCAMIN", std::int64_t{90'000}});
    result.scaleMinimum = 90'000;
    if (geometry) {
        OGREnvelope bounds;
        geometry->getEnvelope(&bounds);
        result.geometry.resize(geometry->WkbSize());
        require(geometry->exportToWkb(wkbNDR, result.geometry.data(), wkbVariantIso) == OGRERR_NONE,
                "failed to create test geometry");
        result.bounds = chart::FeatureBounds{bounds.MinX, bounds.MinY, bounds.MaxX, bounds.MaxY};
    }
    return result;
}

void run(const std::filesystem::path& path) {
    using namespace chart;
    const OGRPoint close(-179.99, 0);
    const OGRPoint far(179.97, 0);
    OGRLineString misleadingExtent;
    misleadingExtent.addPoint(179.9, 0);
    misleadingExtent.addPoint(179.9, 0.1);
    misleadingExtent.addPoint(179.999, 0.1);
    ChartDataset cell;
    cell.metadata.cell = "TEST";
    cell.metadata.edition = "1";
    cell.features.push_back(feature("1", "East Anchorage", &close));
    cell.features.push_back(feature("2", "West Anchorage", &far));
    cell.features.push_back(feature("3", "Outlying Anchorage", &misleadingExtent));
    cell.features.push_back(feature("4", "Missing Geometry", nullptr));

    FeatureStore store(path);
    store.replace("archive", "test.000", "before", cell);
    require(store.contains("archive", "test.000", "before"), "first generation missing");
    store.replace("archive", "test.000", "before", cell);
    require(store.search({"anchorage", "ACHARE", {}}).size() == 3, "text or class filter failed");
    require(store.search({"\" OR (", {}, {}}).empty(), "search interpreted SQL or FTS syntax");
    require(store.search({{}, {}, FeatureQueryExtent{179.95, -0.01, -179.95, 0.01}}).size() == 3,
            "antimeridian extent query missed an indexed feature");
    const auto matches = store.nearby(179.998, 0, 3, "AnchorageArea");
    require(matches.size() == 2 && matches.front().feature.sourceId == "1" && matches.back().feature.sourceId == "2",
            "nearby query missed the antimeridian or measured against the bounds");
    const auto object = store.feature("archive", "test.000", "1");
    require(object && object->scaleMinimum == 90'000 && object->geometry == cell.features.front().geometry &&
            object->sourceAttributes == "{\"SCAMIN\":90000}", "feature detail lost stored data");
    const auto withoutGeometry = store.feature("archive", "test.000", "4");
    require(withoutGeometry && !withoutGeometry->summary.extent, "record inherited another feature's coordinates");

    // An interrupted write must leave the previous generation readable.
    std::stop_source cancelled;
    cancelled.request_stop();
    bool cancellationReported = false;
    try {
        store.replace("archive", "test.000", "after", cell, cancelled.get_token());
    } catch (const std::exception&) {
        cancellationReported = true;
    }
    require(cancellationReported && store.contains("archive", "test.000", "before"), "canceled write changed data");
    cell.features.push_back(cell.features.front());
    bool rejectedDuplicate = false;
    try {
        store.replace("archive", "test.000", "after", cell);
    } catch (const std::exception&) {
        rejectedDuplicate = true;
    }
    require(rejectedDuplicate && store.contains("archive", "test.000", "before") &&
            store.search({"anchorage", {}, {}}).size() == 3, "failed transaction damaged the previous index");
    cell.features.pop_back();
    cell.features.erase(cell.features.begin());
    store.replace("archive", "retired.000", "before", cell);
    store.replace("archive", "test.000", "after", cell);
    store.removeOlderMembers("archive", "after");
    const FeatureStore reopened(path, FeatureStore::Mode::readOnly);
    require(reopened.contains("archive", "test.000", "after") &&
            !reopened.contains("archive", "retired.000", "before") &&
            reopened.search({"East Anchorage", {}, {}}).empty(), "old feature index rows survived replacement");
}

} // namespace

int main() {
    auto directory = (std::filesystem::temp_directory_path() / "chart-features-XXXXXX").string();
    if (!mkdtemp(directory.data())) return 1;
    int code = 0;
    try {
        run(std::filesystem::path(directory) / "features.sqlite");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        code = 1;
    }
    std::filesystem::remove_all(directory);
    return code;
}
