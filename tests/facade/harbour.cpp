#include <chart_api/testing/harbour.hpp>
#include "charts/feature_store.hpp"
#include "sqlite/sqlite.hpp"
#include <ogr_geometry.h>
#include <stdexcept>

namespace chart_api::testing {
void withBusyLibrary(const std::filesystem::path &file, const std::function<void()> &exercise) {
    const auto other = ::sqlite::open(file.string().c_str(), SQLITE_OPEN_READWRITE);
    ::sqlite::execute(other.get(), "BEGIN IMMEDIATE");
    exercise();
}

namespace {
using namespace ::chart;
ChartFeature area(const char *type, std::vector<double> box, std::vector<FeatureAttribute> attributes) {
    OGRLinearRing ring;
    for (auto [x, y] : {std::pair{0, 1}, {0, 3}, {2, 3}, {2, 1}, {0, 1}})
        ring.addPoint(box[x], box[y]);
    OGRPolygon shape;
    shape.addRing(&ring);
    ChartFeature feature;
    feature.sourceId = feature.type = feature.sourceType = type;
    feature.geometry.resize(shape.WkbSize());
    if (static_cast<const OGRGeometry &>(shape).exportToWkb(wkbNDR, feature.geometry.data(), wkbVariantIso) != OGRERR_NONE)
        throw std::runtime_error("Bad test geometry");
    feature.bounds = FeatureBounds{box[0], box[1], box[2], box[3]};
    feature.sourceAttributes = std::move(attributes);
    feature.scaleMinimum = 1;
    return feature;
}
}
void harbour(const std::filesystem::path &database, Edition edition, chart::GeoPosition berth) {
    using namespace ::chart;
    const std::vector sea{-.1, -.1, .1, .1};
    ChartDataset chart;
    chart.metadata.cell = "HARBOUR";
    chart.metadata.producer = "TEST";
    chart.metadata.edition = "1";
    chart.metadata.update = "0";
    chart.metadata.compilationScale = 12000;
    chart.metadata.depthDatum = "MLLW";
    chart.metadata.depthUnits = "m";
    chart.features = {area("M_COVR", sea, {{"CATCOV", std::int64_t{1}}}),
                      area("DEPARE", sea, {{"DRVAL1", 9.}, {"DRVAL2", 20.}}),
                      area("RESARE", sea, {{"RESTRN", std::vector<std::int64_t>{16}},
                                           {"INFORM", std::string("The discharge of treated and untreated sewage from "
                                                                  "vessels is prohibited here. Ask the harbour master "
                                                                  "about the nearest station for your holding tank")}})};
    if (edition == Edition::longNote) {
        std::string words = "First words.";
        for (int i = 0; i < 90; ++i)
            words += " Vessels must keep clear of the cables and follow the directions of the patrol.";
        chart.features.back().sourceAttributes.back() = {"INFORM", words + " Last words"};
    } else if (edition == Edition::unknown) {
        chart.features.back().sourceAttributes.clear();
    } else if (edition == Edition::shoal) {
        chart.features.push_back(area("DEPARE",
                                      {berth.longitude - .002, berth.latitude - .002, berth.longitude + .002,
                                       berth.latitude + .002},
                                      {{"DRVAL1", 0.}, {"DRVAL2", 1.8}}));
    }
    FeatureStore store(database);
    store.replace("local", "harbour.000", std::to_string(int(edition)), chart);
}
} // namespace chart_api::testing
