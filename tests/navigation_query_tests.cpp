#include "navigation/geography.hpp"
#include "sqlite/sqlite.hpp"
#include "facade/pin.hpp"
#include "hydro/hydro.hpp"
#include <chart_api/chart/chartplotter.hpp>
/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/navigation_queries.hpp"

#include <ogr_geometry.h>
#include "routing/internal.hpp"
#include "routing_capture/relief.hpp"

#include <algorithm>
#include <atomic>
#include <map>
#include <thread>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {

using namespace chart;

void require(bool condition, std::string_view reason) {
    if (!condition) throw std::runtime_error(std::string(reason));
}

ChartFeature feature(std::string id, std::string type, std::string sourceType, const OGRGeometry& geometry) {
    ChartFeature feature;
    feature.sourceId = std::move(id);
    feature.type = std::move(type);
    feature.sourceType = std::move(sourceType);
    feature.geometry.resize(geometry.WkbSize());
    require(geometry.exportToWkb(wkbNDR, feature.geometry.data(), wkbVariantIso) == OGRERR_NONE,
            "Cannot construct a test feature");
    OGREnvelope bounds;
    geometry.getEnvelope(&bounds);
    feature.bounds = FeatureBounds{bounds.MinX, bounds.MinY, bounds.MaxX, bounds.MaxY};
    // Analytical queries still include these features at any display scale.
    feature.scaleMinimum = 1;
    return feature;
}

OGRPolygon rectangle(double west, double south, double east, double north) {
    OGRLinearRing ring;
    ring.addPoint(west, south);
    ring.addPoint(west, north);
    ring.addPoint(east, north);
    ring.addPoint(east, south);
    ring.closeRings();
    OGRPolygon polygon;
    polygon.addRing(&ring);
    return polygon;
}

ChartFeature coverage(std::string id, const OGRGeometry& geometry, std::int64_t category = 1) {
    auto record = feature(std::move(id), "DataCoverage", "M_COVR", geometry);
    record.sourceAttributes.push_back({"CATCOV", category});
    return record;
}

ChartDataset coarseCell() {
    ChartDataset cell;
    cell.metadata.cell = "COARSE";
    cell.metadata.edition = "3";
    cell.metadata.update = "9";
    cell.metadata.producer = "TEST";
    cell.metadata.compilationScale = 40'000;
    cell.metadata.depthDatum = "MLLW";
    cell.metadata.elevationDatum = "MHW";
    cell.metadata.depthUnits = "m";
    cell.metadata.elevationUnits = "m";

    auto shell = rectangle(179.9, -0.12, -179.9, 0.12);
    auto hole = rectangle(179.97, -0.01, -179.97, 0.01);
    shell.addRing(hole.getExteriorRing());
    cell.features.push_back(coverage("outer", shell));
    cell.features.push_back(coverage("exclusion", rectangle(179.92, 0.065, 179.96, 0.085), 2));

    auto depth = feature("depth", "DepthArea", "DEPARE", rectangle(179.9, 0.035, -179.9, 0.09));
    depth.sourceAttributes = {{"DRVAL1", -1.2}, {"DRVAL2", 3.1}};
    cell.features.push_back(std::move(depth));
    const OGRPoint wreckPosition(179.97, 0.055);
    auto wreck = feature("wreck", "Wreck", "WRECKS", wreckPosition);
    wreck.sourceAttributes = {{"QUASOU", std::vector<std::int64_t>{7}}, {"VALSOU", 2.5}};
    wreck.links.push_back({RecordKind::information, "Information", "missing", {}, "contains"});
    cell.features.push_back(std::move(wreck));
    auto prohibited = feature("restricted", "RestrictedArea", "RESARE", rectangle(179.91, 0.052, 179.96, 0.061));
    prohibited.sourceAttributes = {{"RESTRN", std::vector<std::int64_t>{7}}};
    cell.features.push_back(std::move(prohibited));
    OGRLineString bridge;
    bridge.addPoint(-179.97, 0.048);
    bridge.addPoint(-179.97, 0.062);
    auto overhead = feature("bridge", "Bridge", "BRIDGE", bridge);
    overhead.sourceAttributes = {{"VERCLR", 21.4}};
    cell.features.push_back(std::move(overhead));

    const OGRPoint first(179.975, 0.056, 5.85);
    const OGRPoint second(-179.975, 0.084, 18.2);
    OGRMultiPoint sounding;
    sounding.addGeometry(&first);
    sounding.addGeometry(&second);
    cell.features.push_back(feature("soundings", "Sounding", "SOUNDG", sounding));
    return cell;
}

ChartDataset fineCell() {
    auto cell = coarseCell();
    cell.metadata.cell = "FINE";
    cell.metadata.compilationScale = 5'000;
    cell.features.clear();
    cell.features.push_back(coverage("fine", rectangle(179.963, 0.015, -179.90, 0.11)));
    cell.features.push_back(feature("rock", "UnderwaterAwashRock", "UWTROC", OGRPoint(179.98, 0.055)));
    return cell;
}

const NavigationMatch& match(const NavigationQueryResult& result, std::string_view id) {
    const auto item = std::ranges::find_if(result.matches, [&](const auto& item) { return item.feature.sourceId == id; });
    require(item != result.matches.end(), "Expected matching feature was missing");
    return *item;
}

void testInlandReferences(FeatureStore& writer, const FeatureStore& store) {
    ChartDataset cell;
    cell.metadata.cell = "U37ZZ001";
    cell.metadata.depthDatum = "31";
    cell.metadata.elevationDatum = "31";
    cell.metadata.depthUnits = "m";
    cell.metadata.elevationUnits = "m";
    cell.metadata.sourceAttributes = {{"DSID_PRSP", std::int64_t{10}}, {"DSID_PRED", std::string("2.4")}};
    const auto area = rectangle(-80.01, 40, -79.99, 40.1);
    cell.features.push_back(coverage("inland-coverage", area));
    auto bridge = feature("inland-bridge", "Bridge", "bridge", area);
    bridge.sourceAttributes = {{"VERCLR", 9.2}};
    cell.features.push_back(std::move(bridge));
    auto bridgeWithDatum = feature("bridge-with-reference", "Bridge", "bridge", area);
    bridgeWithDatum.sourceAttributes = {{"VERCLR", 7.5}, {"VERDAT", std::int64_t{31}}};
    cell.features.push_back(std::move(bridgeWithDatum));
    auto elevationArea = feature("river-elevation-reference", "VerticalDatum", "M_VDAT",
                                 rectangle(-80.01, 40.03, -79.99, 40.07));
    elevationArea.sourceAttributes = {{"VERDAT", std::int64_t{23}}};
    cell.features.push_back(std::move(elevationArea));
    auto notice = feature("navigation-restriction", "InlandNavigationNotice", "inland-notice", area);
    notice.sourceAttributes = {{"restrn", std::string("28")}};
    cell.features.push_back(std::move(notice));
    auto depth = feature("river-depth", "DepthArea", "DEPARE", area);
    depth.sourceAttributes = {{"DRVAL1", 0.4}, {"DRVAL2", 2.0}};
    cell.features.push_back(std::move(depth));
    writer.replace("usace:U37ZZ001", "U37ZZ001.000", "u37-1-0", cell);

    NavigationQuery query;
    query.points = {{-80, 40.05}};
    const auto result = queryNavigation(store, query);
    require(result.coverage == NavigationCoverageStatus::covered &&
                std::ranges::find(result.issues, NavigationQueryIssue::incompleteModel) != result.issues.end(),
            "Geographic coverage of an Inland ENC must flag partial semantic support");
    const auto& bridgeMatch = match(result, "inland-bridge");
    const auto& clearance = bridgeMatch.chartedValues.front();
    require(clearance.value == 9.2 && clearance.datum.empty() && clearance.uncertain &&
                !clearance.datumIsDatasetDefault, "Bridge clearance must not inherit the sounding or area elevation datum");
    const auto& metadata = bridgeMatch.metadataRegions.front().metadata;
    const auto* elevation = metadata.value(MetadataCategory::elevationDatum);
    require(elevation && attributeText(*elevation) == "23" && !metadata.value(MetadataCategory::clearanceDatum),
            "Shared metadata must keep elevation distinct from the bridge clearance reference");
    const auto& explicitClearance = match(result, "bridge-with-reference").chartedValues.front();
    require(explicitClearance.value == 7.5 && explicitClearance.datum == "31" &&
                explicitClearance.uncertain && !explicitClearance.datumIsDatasetDefault,
            "An explicitly charted reference must be retained without assuming live clearance");
    const auto& chartedDepth = match(result, "river-depth").chartedValues.front();
    require(chartedDepth.value == 0.4 && chartedDepth.datum == "31" && chartedDepth.uncertain &&
                result.depth == NavigationDepthStatus::incomplete,
            "A local low-water reference must remain visible with unresolved datum compatibility");
    query.points = {{-80, 40.08}};
    const auto outsideElevationArea = queryNavigation(store, query);
    require(match(outsideElevationArea, "inland-bridge").chartedValues.front().datum.empty(),
            "Bridge clearance must not inherit the dataset elevation datum");

    query.kind = NavigationQueryKind::corridor;
    query.points = {{-80, 40.07}, {-80, 40.08}};
    query.radiusMetres = 10;
    const auto route = queryNavigation(store, query);
    const auto& restrictions = match(route, "navigation-restriction").roles;
    require(std::ranges::find(restrictions, NavigationFeatureRole::prohibitedArea) != restrictions.end(),
            "A route must retain Inland ENC prohibitions on other feature classes");
}

void testRouteMetadata(FeatureStore& writer, const FeatureStore& store) {
    ChartDataset cell;
    cell.metadata.depthDatum = "12";
    cell.metadata.depthUnits = "m";
    cell.features.push_back(coverage("route-coverage", rectangle(-4, 50, -3.98, 50.02)));

    auto depth = feature("cross-datum-depth", "DepthArea", "DEPARE", rectangle(-4, 50, -3.98, 50.02));
    depth.sourceAttributes = {{"DRVAL1", 2.0}, {"DRVAL2", 5.0}, {"VERDAT", std::int64_t{3}}};
    cell.features.push_back(std::move(depth));
    auto patch = feature("narrow-lat", "SoundingDatum", "M_SDAT", rectangle(-3.99201, 50, -3.992, 50.02));
    patch.sourceAttributes = {{"VERDAT", std::int64_t{23}}};
    cell.features.push_back(std::move(patch));
    auto quality = feature("route-quality", "QualityOfBathymetricData", "M_QUAL",
        rectangle(-4, 50, -3.98, 50.02));
    quality.sourceAttributes = {{"CATZOC", std::int64_t{3}}};
    cell.features.push_back(std::move(quality));
    writer.replace("datum-route", "datum-route.000", "dr-1-0", cell);

    NavigationQuery query;
    query.kind = NavigationQueryKind::corridor;
    query.points = {{-3.999, 50.01}, {-3.981, 50.01}};
    query.radiusMetres = 10;
    query.featureClass = "DepthArea";
    const auto result = queryNavigation(store, query);
    const auto& crossed = match(result, "cross-datum-depth");
    require(crossed.chartedValues.front().value == 2 && crossed.chartedValues.front().datum.empty(),
        "A route observation crossing two datum areas claimed one datum or altered the encoded depth");
    const auto hasDatum = [&](std::string_view expected) {
        return std::ranges::any_of(crossed.metadataRegions, [&](const auto& portion) {
            const auto* datum = portion.metadata.value(MetadataCategory::soundingDatum);
            const auto* quality = portion.metadata.value(MetadataCategory::bathymetricQuality);
            return !portion.geometry.empty() && datum && attributeText(*datum) == expected &&
                quality && attributeText(*quality) == "3";
        });
    };
    require(hasDatum("12") && hasDatum("23"), "Route skipped the narrow datum region or lost geographic CATZOC");

    cell.features.erase(cell.features.begin() + 2);
    auto survey = feature("doubtful-sounding", "QualityOfSurvey", "M_SREL", rectangle(-3.993, 50, -3.988, 50.02));
    survey.sourceAttributes = {{"QUASOU", std::int64_t{4}}};
    cell.features.push_back(std::move(survey));
    writer.replace("datum-route", "datum-route.000", "dr-1-1", cell);
    const auto affected = queryNavigation(store, query);
    const auto& observation = match(affected, "cross-datum-depth").chartedValues.front();
    require(observation.datum == "12" && observation.uncertain && affected.depth == NavigationDepthStatus::incomplete,
        "Doubtful quality in one part of a shared datum should affect the whole route observation");

    // The defaults of the chart have a reference and a unit for each direction.
    cell.metadata.elevationDatum = "17";
    cell.metadata.elevationUnits = "ft";
    cell.metadata.sourceAttributes = {{"DSPM_SDAT", std::int64_t{12}}, {"DSPM_VDAT", std::int64_t{17}},
                                      {"DSPM_DUNI", std::int64_t{1}}, {"DSPM_HUNI", std::int64_t{2}}};
    cell.features.push_back(feature("route-bridge", "Bridge", "BRIDGE", rectangle(-3.991, 50, -3.99, 50.02)));
    cell.features.back().sourceAttributes = {{"VERCLR", 60.0}};
    writer.replace("datum-route", "datum-route.000", "dr-1-2", cell);
    query.featureClass.clear();
    const auto references = [](const ChartedValue& clearance, const ChartedValue& water) {
        require(clearance.value == 60 && clearance.datum == "17" && clearance.units == "ft" && water.datum == "12" &&
                water.units == "m", "Mixed up the references of depths and heights");
    };
    const auto both = queryNavigation(store, query);
    references(match(both, "route-bridge").chartedValues.front(), match(both, "cross-datum-depth").chartedValues.front());
    // The outlines for a proposal come with the values of the dataset.
    std::map<std::string, ChartedValue> outlines;
    const auto keep = [&](const NavigationMatch& found) {
        if (!found.chartedValues.empty()) outlines.emplace(found.feature.sourceId, found.chartedValues.front());
    };
    require(visitOutlines(store, {-4, 50, -3.98, 50.02}, keep) && outlines.contains("route-bridge") &&
            outlines.contains("cross-datum-depth"), "Missing charted outlines");
    references(outlines.at("route-bridge"), outlines.at("cross-datum-depth"));
    std::stop_source cancel;
    cancel.request_stop();
    require(!visitOutlines(store, {-4, 50, -3.98, 50.02}, keep, cancel.get_token()), "Cancelled outline scan completed");
}

void testUnknownHazardEvidence(FeatureStore& writer, const FeatureStore& store) {
    ChartDataset dataset;
    dataset.metadata.depthDatum = "12";
    dataset.metadata.depthUnits = "m";
    const OGRPoint position(-25, 40);
    auto wreck = feature("unmeasured-wreck", "Wreck", "WRECKS", position);
    wreck.sourceAttributes = {{"QUASOU", std::int64_t{5}}, {"VALSOU", 5.0}};
    dataset.features.push_back(std::move(wreck));
    writer.replace("unmeasured", "unmeasured.000", "um-1-0", dataset);

    NavigationQuery query;
    query.points = {{position.getX(), position.getY()}};
    const auto result = queryNavigation(store, query);
    const auto& value = match(result, "unmeasured-wreck").chartedValues.front();
    require(value.kind == ChartedValueKind::unknownDepth && value.value == 5.0 && value.uncertain &&
        result.depth == NavigationDepthStatus::unknown, "A raw hazard number became a known charted depth");
}

void testRepeatedCorridorAndLocalDatums(FeatureStore& writer, const FeatureStore& store, const std::filesystem::path& path) {
    ChartDataset cell;
    cell.metadata.depthDatum = "12";
    cell.metadata.depthUnits = "m";
    cell.features.push_back(coverage("repeat-coverage", rectangle(9, 40, 9.02, 40.02)));
    auto depth = feature("repeat-depth", "DepthArea", "DEPARE", rectangle(9, 40, 9.02, 40.02));
    depth.sourceAttributes = {{"DRVAL1", 2.0}, {"DRVAL2", 5.0}};
    cell.features.push_back(std::move(depth));
    auto modeled = feature("modeled-depth", "DepthArea", "osea:DepthArea", rectangle(9, 40, 9.02, 40.02));
    modeled.sourceAttributes = {{"osea:kind", std::string("modeled")}, {"DRVAL1", 1.0}, {"DRVAL2", 3.0}};
    cell.features.push_back(std::move(modeled));
    writer.replace("repeat-route", "repeat-route.000", std::string(64, 'a'), cell);

    NavigationQuery query;
    query.kind = NavigationQueryKind::corridor;
    query.radiusMetres = 10;
    query.shallowDepthMetres = 3;
    query.featureClass = "DepthArea";
    for (unsigned i = 0; i < 71; ++i) {
        query.points.push_back({i % 2 ? 9.018 : 9.002, 40.01});
    }
    const auto repeated = queryNavigation(store, query);
    {
        namespace api = chart_api::chart;
        api::EngineOptions options;
        options.storage.featureDatabase = path;
        options.network.offline = true;
        options.hydro.tides = options.hydro.currents = false;
        auto engine = api::Engine::create(options).value();
        engine->start().value();
        auto& q = engine->queries();
        const api::GeoPosition p{40.01,9.01};
        auto result = q.depthAt(p).value();
        bool model{}, charted{};
        for (auto& f : result.features) {
            if (f.modeled) {
                model = f.depths.size() == 1 && f.depths.front().kind == api::DepthKind::modeled &&
                        !f.depths.front().value;
            } else if (f.id.sourceId == "repeat-depth") {
                charted = f.depths.front().value == 2 && f.depths.front().datum == "12" &&
                    f.depths.front().kind == api::DepthKind::area;
                require(!q.feature(f.id).value().geometryWkb.empty(), "Cannot look up facade feature");
                auto leased = f.id;
                auto generation = std::make_shared<DatasetGeneration>(path.parent_path() / "packed",
                    DatasetVersionRef{leased.source,leased.member,leased.fingerprint},path,std::stop_token{},true);
                leased.lease = std::make_shared<api::detail::Pin>(generation);
                leased.ordinal = 1;
                auto elsewhere = options;
                elsewhere.storage.featureDatabase = path.parent_path() / "not-the-pack.sqlite";
                auto host = api::Engine::create(elsewhere).value();
                host->start().value();
                auto picked = host->queries().feature(leased);
                require(picked && picked.value().objectClass == f.objectClass, "Lost packed feature database");
                leased.fingerprint = "wrong";
                require(!host->queries().feature(leased), "Accepted a mismatched feature lease");
            }
        }
        require(model && charted, "Lost provenance in public depth results");
        const api::GeoPosition route[]{{40.01,9.005},{40.01,9.015}};
        require(q.chartCoverageAlongRoute(route).value().coverage == api::Coverage::covered, "No route coverage");
        auto task = q.async<api::Observations>([p](auto& queries, std::stop_token token) {
            return queries.coverageAt(p, token);
        }).value();
        for (int i=0; i<200 && task.operation.state()!=api::OperationState::completed; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        require(task.result().value()->coverage == api::Coverage::covered, "Async coverage query failed");
        engine->navigation().update({.position=p, .fix=api::FixQuality::differential}).value();
        engine->navigation().setCursor(p).value();
        engine->actions().centerOn(p).value();
        q.enableContexts();
        engine->rendering().update().value();
        for (auto which : {api::Context::screenCenter, api::Context::cursor, api::Context::ownBoat}) {
            auto info=engine->navigation().context(which);
            require(info.position && std::abs(info.position->latitude-p.latitude)<1.e-6, "Context position missing");
        }
        auto pending=q.async<api::Observations>([p](auto& queries, std::stop_token token) {
            while (!token.stop_requested()) std::this_thread::yield();
            return queries.depthAt(p,0,token);
        }).value();
        engine->shutdown();
        require(pending.operation.state()==api::OperationState::cancelled, "Pending query survived shutdown");
    }
    const auto& grid = match(repeated, "modeled-depth");
    require(grid.chartedValues.empty() &&
            std::ranges::find(grid.roles, NavigationFeatureRole::shallowDepthArea) == grid.roles.end(),
            "Modeled OSEA limits became navigational depths");
    const auto& same = match(repeated, "repeat-depth");
    require(same.metadataRegions.size() == 1 && same.chartedValues.front().datum == "12" &&
            same.chartedValues.front().units == "m" && !same.chartedValues.front().uncertain &&
            std::ranges::find(same.roles, NavigationFeatureRole::shallowDepthArea) != same.roles.end(),
            "Repeated route legs consumed the distinct metadata piece budget");

    // Keep the untagged observation guard above. Newly imported layers
    // must also leave room for charted features in the spatial scan.
    cell.features.back().conversion = Conversion::modeledDepth;
    std::swap(cell.features[1], cell.features[2]);
    writer.replace("repeat-route", "repeat-route.000", "rr-tagged", cell);
    auto bounded = query;
    bounded.limit = bounded.candidateLimit = 1;
    const auto one = queryNavigation(store, bounded);
    require(!one.next && one.matches.size() == 1 && !match(one, "repeat-depth").chartedValues.empty(),
            "Modeled area consumed the only navigation slot");

    const auto local = [](std::string id, double west, double east) {
        auto featureRecord = feature(std::move(id), "SoundingDatum", "M_SDAT", rectangle(west, 40, east, 40.02));
        featureRecord.sourceAttributes = {{"VERDAT", std::int64_t{24}}};
        return featureRecord;
    };
    cell.features.push_back(local("local-west", 9, 9.011));
    cell.features.push_back(local("local-east", 9.011, 9.02));
    auto survey = feature("local-survey", "QualityOfSurvey", "M_SREL", rectangle(9.004, 40, 9.005, 40.02));
    survey.sourceAttributes = {{"QUASOU", std::int64_t{1}}};
    cell.features.push_back(std::move(survey));
    writer.replace("repeat-route", "repeat-route.000", "rr-1-1", cell);

    query.points = {{9.002, 40.01}, {9.018, 40.01}};
    const auto crossed = queryNavigation(store, query);
    const auto& distinct = match(crossed, "repeat-depth");
    require(distinct.metadataRegions.size() >= 2 && distinct.chartedValues.front().datum.empty() &&
            distinct.chartedValues.front().units == "m" && distinct.chartedValues.front().uncertain,
            "Two unrelated local datum records were aggregated into one reference");

    query.points.back().longitude = 9.009;
    const auto within = queryNavigation(store, query);
    const auto& singleSource = match(within, "repeat-depth");
    require(singleSource.metadataRegions.size() >= 2 && singleSource.chartedValues.front().datum == "24" &&
            !singleSource.chartedValues.front().uncertain,
            "Several pieces of the same local datum lost their common source reference");
}

// S-57 has separate records for endpoints and intermediate edge vertices.
// Test a ring with more edges than the direct-quality association cap.
void testConnectedEdges(FeatureStore& writer, const FeatureStore& store) {
    ChartDataset cell;
    cell.metadata.depthDatum = "23";
    cell.metadata.depthUnits = "m";
    const OGRPoint vertices[]{{1, 2}, {1, 3}, {1, 4}, {1, 5}, {2, 5}, {3, 5},
                              {4, 5}, {4, 4}, {4, 3}, {4, 2}, {3, 2}, {2, 2}};
    auto water = feature("linked-depth", "DepthArea", "DEPARE", rectangle(1, 2, 4, 5));
    water.sourceAttributes = {{"DRVAL1", 2.0}, {"DRVAL2", 5.0}};
    for (std::size_t i = 0; i < std::size(vertices); ++i) {
        const auto id = std::to_string(i + 1);
        auto node = feature("ConnectedNode:" + id, "ConnectedNode", "ConnectedNode", vertices[i]);
        node.kind = RecordKind::spatial;
        cell.features.push_back(std::move(node));
        ChartFeature edge;
        edge.sourceId = "Edge:" + id;
        edge.sourceType = "Edge";
        edge.type = "Edge";
        edge.kind = RecordKind::spatial;
        edge.sourceAttributes = {{"RCNM", std::int64_t{130}}, {"NAME_RCNM_0", std::int64_t{120}},
            {"NAME_RCNM_1", std::int64_t{120}}, {"TOPI_0", std::int64_t{1}}, {"TOPI_1", std::int64_t{2}},
            {"NAME_RCID_0", std::int64_t(i + 1)}, {"NAME_RCID_1", std::int64_t((i + 1) % std::size(vertices) + 1)}};
        if (!i) edge.sourceAttributes.push_back({"QUASOU", std::int64_t{4}});
        water.links.push_back({RecordKind::spatial, "Edge", edge.sourceId, {}, "1"});
        cell.features.push_back(std::move(edge));
    }
    cell.features.push_back(std::move(water));
    writer.replace("edge-query", "test-edge.000", "edge-ok", cell);
    NavigationQuery query;
    query.points = {{1.1, 2.5}};
    const auto uncertain = [&] {
        auto result = queryNavigation(store, query);
        return match(result, "linked-depth").chartedValues.at(0).uncertain;
    };
    require(!uncertain(), "Straight boundary edges invalidated interior area depth");
    query.points = {{1, 2.5}};
    require(uncertain(), "Failed to inherit quality on a straight edge");
    query.points = {{1.1, 2.5}};
    cell.features.erase(cell.features.begin());
    writer.replace("edge-query", "test-edge.000", "edge-missing", cell);
    require(uncertain(), "Missing connected node left apparently certain depth");
}

void testLinkedQuality(FeatureStore& writer, const FeatureStore& store) {
    ChartDataset cell;
    cell.metadata.depthDatum = "12";
    cell.metadata.depthUnits = "m";
    const OGRPoint first(179.995, 30.01, 4.5);
    const OGRPoint second(-179.995, 30.02, 5.5);
    OGRMultiPoint points;
    points.addGeometry(&first);
    points.addGeometry(&second);
    auto soundings = feature("linked-soundings", "Sounding", "SOUNDG", points);
    soundings.links = {{RecordKind::spatial, "IsolatedNode", "first-node", {}, {}},
                       {RecordKind::spatial, "IsolatedNode", "second-node", {}, {}}};
    cell.features.push_back(std::move(soundings));
    auto firstNode = feature("first-node", "IsolatedNode", "IsolatedNode", first);
    firstNode.kind = RecordKind::spatial;
    firstNode.sourceAttributes = {{"QUAPOS", std::int64_t{1}}};
    cell.features.push_back(std::move(firstNode));
    auto secondNode = feature("second-node", "IsolatedNode", "IsolatedNode", second);
    secondNode.kind = RecordKind::spatial;
    secondNode.sourceAttributes = {{"QUAPOS", std::int64_t{4}}, {"QUASOU", std::int64_t{4}}};
    cell.features.push_back(std::move(secondNode));

    auto capped = feature("capped-sounding", "Sounding", "SOUNDG", OGRPoint(10, 20, 6));
    for (int i = 0; i < 9; ++i) {
        const auto id = "quality-" + std::to_string(i);
        capped.links.push_back({RecordKind::information, "SpatialQuality", id, "SpatialAssociation", {}});
        ChartFeature information;
        information.kind = RecordKind::information;
        information.sourceId = id;
        information.sourceType = "SpatialQuality";
        information.type = "SpatialQuality";
        information.attributes = {{"qualityOfVerticalMeasurement", std::int64_t{i == 8 ? 4 : 1}}};
        cell.features.push_back(std::move(information));
    }
    cell.features.push_back(std::move(capped));
    auto missing = feature("missing-quality", "Sounding", "SOUNDG", OGRPoint(11, 20, 7));
    missing.links.push_back({RecordKind::information, "SpatialQuality", "missing-target", "SpatialAssociation", {}});
    cell.features.push_back(std::move(missing));
    auto limited = feature("oversize-quality", "Sounding", "SOUNDG", OGRPoint(12, 20, 7.5));
    limited.links.push_back({RecordKind::information, "SpatialQuality", "oversize-target", "SpatialAssociation", {}});
    cell.features.push_back(std::move(limited));
    ChartFeature oversized;
    oversized.kind = RecordKind::information;
    oversized.sourceId = "oversize-target";
    oversized.sourceType = "SpatialQuality";
    oversized.type = "SpatialQuality";
    oversized.attributes = {{"information", std::string(70 * 1024, 'a')}};
    cell.features.push_back(std::move(oversized));
    writer.replace("linked-quality", "linked-quality.000", "lq-1-0", cell);

    NavigationQuery query;
    query.featureClass = "SOUNDG";
    query.kind = NavigationQueryKind::polygon;
    query.points = {{179.99, 30}, {-179.99, 30}, {-179.99, 30.03}, {179.99, 30.03}};
    const auto polygon = queryNavigation(store, query);
    const auto& observations = match(polygon, "linked-soundings").chartedValues;
    require(observations.size() == 2, "Both selected sounding coordinates must be present");
    for (const auto& observed : observations) {
        const bool first = observed.value == 4.5;
        const auto* quality = observed.metadata ? observed.metadata->find(MetadataCategory::horizontalMeasurementQuality)
                                                : nullptr;
        require(quality && quality->value() && attributeText(*quality->value()) == (first ? "1" : "4") &&
            quality->observations.front().record &&
            quality->observations.front().record->sourceId == (first ? "first-node" : "second-node") &&
            observed.uncertain == !first, "Selected sounding used quality from the wrong spatial primitive");
    }

    query.kind = NavigationQueryKind::point;
    query.points = {{10, 20}};
    const auto truncated = queryNavigation(store, query);
    const auto& cappedValue = match(truncated, "capped-sounding").chartedValues.front();
    require(cappedValue.value == 6 && cappedValue.datum == "12" && cappedValue.uncertain &&
        cappedValue.metadata && cappedValue.metadata->incomplete &&
        truncated.depth == NavigationDepthStatus::incomplete,
        "Truncated association work erased evidence or claimed a certain depth");

    query.points = {{11, 20}};
    const auto broken = queryNavigation(store, query);
    require(match(broken, "missing-quality").chartedValues.front().uncertain &&
        broken.depth == NavigationDepthStatus::incomplete,
        "An unresolved applicable quality link left the depth apparently certain");

    query.points = {{12, 20}};
    const auto resourceLimited = queryNavigation(store, query);
    require(match(resourceLimited, "oversize-quality").chartedValues.front().uncertain &&
        std::ranges::find(resourceLimited.issues, NavigationQueryIssue::resourcePressure) != resourceLimited.issues.end(),
        "A linked metadata payload over the query limit did not report pressure and uncertainty");
}

void testMetricSourceEdges(FeatureStore& writer, const FeatureStore& store) {
    ChartDataset polar;
    OGRLineString latitudeLine;
    latitudeLine.addPoint(-1, 60);
    latitudeLine.addPoint(1, 60);
    polar.features.push_back(feature("long-parallel", "NavigationLine", "NAVLNE", latitudeLine));
    polar.features.push_back(coverage("northern-coverage", rectangle(-1, 60, 1, 61)));
    OGRLineString antipodalLine;
    antipodalLine.addPoint(-179, -60);
    antipodalLine.addPoint(0, 60);
    polar.features.push_back(feature("antipodal-span", "Bridge", "BRIDGE", antipodalLine));
    writer.replace("polar", "polar.000", "p-1-0", polar);

    NavigationQuery query;
    query.kind = NavigationQueryKind::nearest;
    query.points = {{0, 60}};
    query.radiusMetres = 100;
    query.featureClass = "NAVLNE";
    const auto nearby = queryNavigation(store, query);
    const auto& line = match(nearby, "long-parallel");
    require(line.distanceMetres && *line.distanceMetres < 0.1 &&
            line.nearestPoint && std::abs(line.nearestPoint->latitude - 60.0) < 1e-6,
            "Metric edge projection moved a charted line out of the search radius");

    query.featureClass = "BRIDGE";
    const auto antipodal = queryNavigation(store, query);
    require(antipodal.matches.empty() &&
            std::ranges::find(antipodal.issues, NavigationQueryIssue::metricProjectionLimit) != antipodal.issues.end(),
            "A source edge near the projection singularity left results apparently complete");

    query.featureClass = "NAVLNE";
    query.resources = std::make_shared<ResourceManager>(ResourceBudgets{
        .cpuBytes = 192 * 1024, .temporaryBytes = 85 * 1024});
    const auto limited = queryNavigation(store, query);
    require(limited.coverage == NavigationCoverageStatus::unknown &&
        std::ranges::find(limited.issues, NavigationQueryIssue::resourcePressure) != limited.issues.end(),
        "Exhausting source edge workspace failed to report unavailable coverage");

    query = {};
    query.kind = NavigationQueryKind::corridor;
    query.points = {{0, 60.0004}, {0, 60.0012}};
    query.radiusMetres = 10;
    query.featureClass = "NAVLNE";
    const auto corridor = queryNavigation(store, query);
    require(corridor.coverage == NavigationCoverageStatus::covered && corridor.matches.empty(),
            "Metric reprojection moved the source coverage boundary into a contained corridor");
}

void testCursorScope(const FeatureStore& store) {
    NavigationQuery polygon;
    polygon.kind = NavigationQueryKind::polygon;
    polygon.points = {{179.91, 0.02}, {-179.91, 0.02}, {-179.91, 0.1}, {179.91, 0.1}};
    polygon.candidateLimit = 1;
    const auto page = queryNavigation(store, polygon);
    require(page.next.has_value(), "The polygon must return a continuation cursor");

    polygon.cursor = page.next;
    polygon.limit = 10;
    polygon.candidateLimit = 2;
    const auto next = queryNavigation(store, polygon);
    require(std::ranges::find(next.issues, NavigationQueryIssue::cursorScopeMismatch) == next.issues.end(),
            "Changing page sizes should preserve the query cursor");

    auto changed = polygon;
    changed.holes = {{{179.965, 0.05}, {179.985, 0.05}, {179.985, 0.06}, {179.965, 0.06}}};
    const auto changedHole = queryNavigation(store, changed);
    require(changedHole.matches.empty() && !changedHole.next &&
            changedHole.coverage == NavigationCoverageStatus::unknown &&
            changedHole.issues == std::vector{NavigationQueryIssue::cursorScopeMismatch},
            "Changing polygon holes within the same envelope must invalidate the cursor");

    changed = polygon;
    changed.featureClass = "WRECKS";
    const auto changedFilter = queryNavigation(store, changed);
    require(changedFilter.issues == std::vector{NavigationQueryIssue::cursorScopeMismatch},
            "Changing the feature class must invalidate the cursor");
    changed.cursor.reset();
    require(match(queryNavigation(store, changed), "wreck").feature.source == "coarse",
            "Restarting without a cursor should return matching hazards");

    const auto noCoverage = [](const auto&) {};
    const auto consume = [](const auto&) { return true; };
    FeatureQueryExtent extent{179.91, 0.02, -179.91, 0.1};
    const auto rawPage = store.visitSpatialCandidates(extent, {}, {}, 1, noCoverage, consume);
    require(rawPage.next.has_value(), "The raw spatial scan must also paginate");
    const auto rawFilter = store.visitSpatialCandidates(extent, "WRECKS", rawPage.next, 1, noCoverage, consume);
    require(rawFilter.cursorScopeMismatch && !rawFilter.next, "The spatial scan accepted a different class filter");
    extent.south += 0.01;
    const auto rawExtent = store.visitSpatialCandidates(extent, {}, rawPage.next, 1, noCoverage, consume);
    require(rawExtent.cursorScopeMismatch && !rawExtent.next, "The spatial scan accepted a different extent");
}

void testStableSpatialPages(const std::filesystem::path& path) {
    FeatureStore store(path);
    const auto add = [&](std::string_view source, std::string_view member, std::string cell, std::string id) {
        ChartDataset data;
        data.metadata.cell = std::move(cell);
        data.features.push_back(coverage(id, rectangle(-1, -1, 1, 1)));
        for (const auto suffix : {"-z", "-a"}) {
            data.features.push_back(feature(id + suffix, "Wreck", "WRECKS", OGRPoint(0, 0)));
        }
        store.replace(source, member, id, data);
    };
    // Reverse chart order, including equal cell names and multiple members of one source.
    add("a", "", "B", "fourth");
    add("z", "", "A", "third");
    add("b", "2", "A", "second");
    add("b", "1", "A", "first");

    const std::vector<std::string> expected{
        "first-z", "first-a", "second-z", "second-a", "third-z", "third-a", "fourth-z", "fourth-a"};
    for (const auto candidates : {1u, 100u}) {
        NavigationQuery query;
        query.points = {{0, 0}};
        query.featureClass = "WRECKS";
        query.limit = 3;
        query.candidateLimit = candidates;
        const auto perPage = std::min(query.limit, query.candidateLimit);
        std::vector<std::string> ids;
        do {
            const auto page = queryNavigation(store, query);
            require(ids.size() < expected.size() &&
                    page.matches.size() == std::min(perPage, expected.size() - ids.size()),
                    "Spatial pagination skipped a match or exceeded a page limit");
            for (const auto& item : page.matches) ids.push_back(item.feature.sourceId);
            query.cursor = page.next;
        } while (query.cursor);
        require(ids == expected, "Spatial pages followed insertion order or lost records at a chart boundary");
    }

    std::vector<std::string> coverageIds;
    const auto result = store.visitSpatialCandidates({-1, -1, 1, 1}, "WRECKS", {}, 1,
        [&](const auto& item) { coverageIds.push_back(item.summary.sourceId); }, [](const auto&) { return true; });
    require(result.coverageCandidateLimit && result.candidateLimit && result.next &&
            coverageIds == std::vector<std::string>{"first"},
            "The coverage cap selected a different chart from the candidate scan");
}

void testGeographicSummary(const std::filesystem::path& path) {
    FeatureStore writer(path);
    ChartDataset chart;
    chart.metadata = coarseCell().metadata;
    chart.metadata.cell = "CHANNEL";
    const auto area = rectangle(-.02,-.02,.02,.02);
    chart.features.push_back(coverage("outer",area));
    auto depth = feature("depth","DepthArea","DEPARE",area);
    depth.sourceAttributes = {{"DRVAL1", -1.2},{"DRVAL2", 8.0}};
    chart.features.push_back(std::move(depth));
    auto island = rectangle(.0002,-.005,.005,.005);
    auto lake = rectangle(.001,-.001,.003,.001);
    island.addRing(lake.getExteriorRing());
    chart.features.push_back(feature("island","LandArea","LNDARE",island));
    const OGRPoint first(-.0003,0,8.0), second(-.0007,0,-.4), separated(.0004,0,.2);
    OGRMultiPoint points;
    points.addGeometry(&first);
    points.addGeometry(&second);
    points.addGeometry(&separated);
    chart.features.push_back(feature("multi","Sounding","SOUNDG",points));
    chart.features.push_back(feature("duplicate","Sounding","SOUNDG",first));
    auto wreck = feature("danger","Wreck","WRECKS",OGRPoint(-.0001,0));
    wreck.sourceAttributes = {{"VALSOU",-1.0}};
    chart.features.push_back(std::move(wreck));
    writer.replace("channel","test.000","one",chart);
    const auto summary = navigation::geography(writer,{0,0});
    require(summary.charts.size()==1,"Missing channel chart");
    const auto& d = summary.charts.front();
    require(d.soundings.size()==2 && d.soundings[0].depth==8 && d.soundings[1].depth==-.4 &&
            d.nearbyMinimum==-.4 && !d.areas.empty() && !d.hazards.empty(),
            "Duplicate or separated soundings changed the channel summary");
    const auto bank = navigation::nearestLand(writer,{0,0});
    require(bank.land && !bank.land->inside && std::abs(bank.land->metres-22.264)<.05 &&
            bank.land->bearingTrue && std::abs(*bank.land->bearingTrue-90)<.01,
            "Lost the nearest point on a shoreline segment");
    const auto inside = navigation::nearestLand(writer,{.0005,0});
    require(inside.land && inside.land->inside && inside.land->metres<.001 && !inside.land->bearingTrue,
            "Incorrect inside-land distance");
    const auto hole = navigation::nearestLand(writer,{.0012,0});
    require(hole.land && !hole.land->inside && std::abs(hole.land->metres-22.264)<.05,
            "Land polygon hole treated as solid");
    const auto empty = navigation::geography(writer,{-.01,0});
    require(empty.charts.size()==1 && !empty.charts.front().nearbyMinimum && !empty.charts.front().areas.empty(),
            "Area bounds were substituted for a numeric sounding");
}

void testDisplayDepth() {
    const auto shows = [](double value, std::string_view units, SoundingUnit selected,
                          double expected, std::string_view suffix) {
        const auto depth = navigation::displayDepth(value, units, selected);
        return std::abs(depth.value - expected) < 1.e-9 && depth.units == suffix;
    };
    require(shows(5.4864, "m", SoundingUnit::feet, 18, "ft") && shows(5.4864, "m", SoundingUnit::fathoms, 3, "fm") &&
            shows(18, "ft", SoundingUnit::metres, 5.48, "m") && shows(3, "fathom", SoundingUnit::feet, 18, "ft") &&
            shows(3, "fathom", SoundingUnit::fathoms, 3, "fm"),
            "A charted depth did not follow the selected unit");
    require(shows(5.856, "m", SoundingUnit::metres, 5.856, "m") && shows(18.125, "ft", SoundingUnit::feet, 18.125, "ft"),
            "A depth already in the selected unit was altered");
    require(shows(5.85, "m", SoundingUnit::feet, 19.19, "ft") && shows(-.4, "m", SoundingUnit::feet, -1.32, "ft"),
            "A converted depth overstated the charted water");
    require(shows(7.5, "", SoundingUnit::feet, 7.5, "") && shows(7.5, "km", SoundingUnit::feet, 7.5, "km"),
            "A depth in an unknown unit was converted");
}

// Routing uses the public SDK against the same feature database schema.
void testRoutingPacks(const std::filesystem::path& path) {
    namespace api = chart_api::chart;
    auto packs=path/"packs";
    std::filesystem::create_directories(packs);
    {
        auto file=(packs/"registry.sqlite").u8string();
        auto registry=sqlite::open(reinterpret_cast<const char*>(file.c_str()),SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE);
        sqlite::execute(registry.get(),R"(
            CREATE TABLE active(id TEXT PRIMARY KEY,revision TEXT,manifest TEXT);
            CREATE TABLE footprints(n INTEGER PRIMARY KEY,id TEXT);
            CREATE VIRTUAL TABLE extent USING rtree(n,w,e,s,north);
            INSERT INTO active VALUES('noaa-west','v1','{"version":5}'),('noaa-east','v1','{"version":5}'),
                ('brazil-raster','v1','{"version":5}'),('peru-raster','v1','{"version":5}');
        )");
    }
    // Raster packs hold scanned sheets and no features. They must not keep a
    // route in other waters from being planned.
    for (auto name:{"brazil-raster","peru-raster"})
        std::filesystem::create_directories(packs/name/"v1");
    for (bool left:{true,false}) {
        auto name=left?"west":"east";
        auto root=packs/(std::string("noaa-")+name)/"v1";
        std::filesystem::create_directories(root);
        FeatureStore writer(root/"features.sqlite");
        auto cell=coarseCell();
        cell.metadata.cell=name;
        cell.features.clear();
        auto box=rectangle(left?-.03:-.001,-.02,left?.001:.03,.02);
        cell.features.push_back(coverage("coverage",box));
        auto water=feature("water","DepthArea","DEPARE",box);
        water.sourceAttributes={{"DRVAL1",3.0},{"DRVAL2",10.0}};
        cell.features.push_back(water);
        if (left)
            cell.features.push_back(feature("pier","LandArea","LNDARE",rectangle(-.0002,.0055,.0002,.0065)));
        writer.replace(name,"test.000",name,cell);
    }
    api::EngineOptions options;
    options.network.offline=true;
    options.storage.cacheDirectory=path;
    api::RoutingRequest request;
    request.start={0,-.01};
    request.destination={0,.01};
    request.vessel={.lengthMeters=10,.beamMeters=3,.draftMeters=2,.airDraftMeters=14};
    request.dataPolicy=api::RoutingDataPolicy::installedOnly;
    auto engine=api::Engine::create(options).value();
    engine->start().value();
    // Another process changes the registry after the engine has mounted
    // both packs. Preparation must use this engine's retained selection.
    {
        auto file = (packs / "registry.sqlite").u8string();
        auto registry = sqlite::open(reinterpret_cast<const char *>(file.c_str()), SQLITE_OPEN_READWRITE);
        sqlite::execute(registry.get(), "DELETE FROM active");
    }
    std::filesystem::create_directory(path / "routing.sqlite");
    auto failure = engine->routing().prepare({-.01,-.01,.01,.01}).value().wait();
    require(!failure && failure.error().code == api::ErrorCode::storage, "Lost final preparation error code");
    std::filesystem::remove(path / "routing.sqlite");
    engine->routing().prepareCached().value().wait().value();
    engine->routing().prepare({-.01,-.01,.01,.01}).value().wait().value();
    auto empty = engine->routing().prepare({10,10,11,11}).value().wait();
    require(!empty && empty.error().code == api::ErrorCode::noCoverage,"Empty pack region prepared");
    auto invalid = engine->routing().prepare({-1,1,1,0}).value().wait();
    require(!invalid && invalid.error().code == api::ErrorCode::invalidArgument,"Invalid region prepared");
    engine->routing().prepareRadius({0, 0}, 1).value().wait().value();
    auto badRadius = engine->routing().prepareRadius({0, 0}, 0);
    require(!badRadius && badRadius.error().code == api::ErrorCode::invalidArgument, "Invalid routing radius");
    auto task = engine->routing().calculate(request);
    auto route = task.waitForResult().value();
    require(task.result().value() == route, "Routing task lost its completed result");
    require(route->hasValidatedRoute() && route->sources.size()==2,"Cross-pack validation failed");
    {
        // Each pack only has the water on one side.
        auto cross=request;
        cross.start.latitude=cross.destination.latitude=.006;
        cross.alternatives=2;
        auto passage=engine->routing().calculate(cross).waitForResult().value();
        require(passage->hasValidatedRoute() && passage->preferred().waypoints.size()>2 && passage->sources.size()==2,
                "Missing cross-pack detour");
    }
    auto cell=coarseCell();
    cell.features.clear();
    cell.features.push_back(feature("land","LandArea","LNDARE",rectangle(-.02,-.02,.02,.02)));
    FeatureStore local(path/"features.sqlite");
    local.replace("local","extra.000","one",cell);
    require(engine->routing().calculate(request).waitForResult().value()->hasValidatedRoute(),"Installed-only read local cache");
    request.dataPolicy=api::RoutingDataPolicy::acquireMissing;
    require(!engine->routing().calculate(request).waitForResult().value()->hasValidatedRoute(),"Local land ignored");
    auto newer=coarseCell();
    newer.metadata.cell="east";
    newer.metadata.update="10";
    newer.features={coverage("replacement",rectangle(-.001,-.02,.03,.02))};
    local.replace("local","extra.000","update",newer);
    auto replaced=engine->routing().validate({request.start,request.destination},request.vessel).waitForResult().value();
    require(replaced->status==api::RouteStatus::insufficientEvidence,"Old depth filled a newer chart gap");
    engine->shutdown();
}

void testParallelRouteMetadata(const std::filesystem::path& path) {
    FeatureStore store(path, FeatureStore::Mode::readWrite, {.shards = 4});
    const auto box = rectangle(-.02, -.02, .02, .02);
    for (int n = 0; n < 4; ++n) {
        auto cell = coarseCell();
        cell.metadata.cell = "CELL" + std::to_string(n);
        cell.features = {coverage("included", box)};
        for (int i = 0; i < 32; ++i) {
            const double x = (i - 16) * .0005;
            auto depth = feature(std::to_string(i), "DepthArea", "DEPARE", rectangle(x, -.001, x + .0004, .001));
            depth.sourceAttributes = {{"DRVAL1", 3. + n}, {"DRVAL2", 10.}};
            if (n == 2 && i == 12)
                depth.sourceAttributes.push_back({"QUASOU", std::vector<std::int64_t>{7}});
            cell.features.push_back(std::move(depth));
        }
        store.replace("source", cell.metadata.cell, "edition-" + std::to_string(n), cell);
    }
    NavigationQuery query;
    query.kind = NavigationQueryKind::corridor;
    query.points = {{-.01, 0}, {.01, 0}};
    query.radiusMetres = 10;
    query.metadata = NavigationMetadata::values;
    query.limit = 1000;
    const auto serial = queryNavigation(store, query);
    const auto parallel = queryNavigation(store, query, {}, 3);
    require(serial.matches.size() == 132 && serial.matches.size() == parallel.matches.size() &&
                serial.coverage == parallel.coverage && serial.issues == parallel.issues &&
                serial.depth == NavigationDepthStatus::incomplete && serial.depth == parallel.depth,
            "Parallel survey lost a chart or a doubtful depth");
    for (size_t i = 0; i < serial.matches.size(); ++i) {
        const auto &a = serial.matches[i], &b = parallel.matches[i];
        require(a.dataset.version == b.dataset.version && a.feature.sourceId == b.feature.sourceId &&
                    a.chartedValues.size() == b.chartedValues.size() && a.roles == b.roles,
                "Parallel survey changed chart order or feature roles");
        for (size_t j = 0; j < a.chartedValues.size(); ++j) {
            const auto &x = a.chartedValues[j], &y = b.chartedValues[j];
            require(x.value == y.value && x.upperValue == y.upperValue && x.uncertain == y.uncertain &&
                        x.datum == y.datum && x.units == y.units, "Parallel survey changed a depth observation");
        }
    }
}

void testRoutingShards(const std::filesystem::path& directory) {
    namespace api=chart_api::chart;
    auto path=directory/"features.sqlite";
    {
        FeatureStore writer(path,FeatureStore::Mode::readWrite,{.shards=4});
        auto cell=coarseCell();
        auto box=rectangle(-.03,-.03,.03,.03);
        auto water=feature("water","DepthArea","DEPARE",box);
        water.sourceAttributes={{"DRVAL1",3.},{"DRVAL2",10.}};
        cell.features={coverage("chart",box),water};
        for(int i=0;i<1010;++i)
            cell.features.push_back(feature("mark"+std::to_string(i),"BuoyLateral","BOYLAT",OGRPoint(0,0)));
        writer.replace("local","test.000","paged",cell);
    }
    api::EngineOptions options;
    options.network.offline=true;
    options.storage.cacheDirectory=directory;
    auto calculate=[&](bool missing){
        auto e=api::Engine::create(options).value();
        e->start().value();
        api::RoutingProfile p{.lengthMeters=10,.beamMeters=3,.draftMeters=2,.airDraftMeters=14};
        auto r=e->routing().calculate({0,-.01},{0,.01},p).waitForResult().value();
        if(missing) require(!r->hasValidatedRoute() && !r->issues.empty(),"Ignored missing feature shard");
        else {
            require(r->hasValidatedRoute(),"Paged four-shard routing failed");
            require(!std::filesystem::exists(directory/"routing.sqlite"),"A calculation wrote an index");
            e->routing().prepareCached().value().wait().value();
            require(e->routing().indexStatus(true).value().triangles==2,"Missing rectangular water connectivity");
        }
        e->shutdown();
    };
    calculate(false);
    {
        auto name=(directory/"routing.sqlite").u8string();
        auto db=sqlite::open(reinterpret_cast<const char*>(name.c_str()),SQLITE_OPEN_READWRITE);
        sqlite::execute(db.get(),"INSERT INTO sources(fingerprint) VALUES('retired'); INSERT INTO geometry SELECT last_insert_rowid(),hash,outline,mesh,triangles,checksum FROM geometry LIMIT 1");
        sqlite::execute(db.get(),"UPDATE geometry SET checksum=checksum+1");
        auto e=api::Engine::create(options).value();
        e->start().value();
        require(!e->routing().indexStatus(true),"Corrupt mesh accepted");
        e->routing().prepareCached().value().wait().value();
        require(e->routing().indexStatus(true).value().triangles==2,"Mesh repair failed");
        e->shutdown();
        sqlite::execute(db.get(),"UPDATE geometry SET outline=X'00'");
    }
    {
        auto e=api::Engine::create(options).value();
        e->start().value();
        require(!e->routing().indexStatus(true),"Failed to detect corrupt outline");
        e->shutdown();
    }
    std::filesystem::rename(directory/"features.sqlite.part-2.sqlite",directory/"unmounted");
    calculate(true);
}

void testRoutingStoreIntegrity(const std::filesystem::path& directory) {
    namespace api=chart_api::chart;
    auto root=directory/"packs"/"noaa-fixture"/"v1";
    std::filesystem::create_directories(root);
    {
        auto file=(directory/"packs"/"registry.sqlite").u8string();
        auto db=sqlite::open(reinterpret_cast<const char*>(file.c_str()),SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE);
        sqlite::execute(db.get(),R"(
          CREATE TABLE active(id TEXT PRIMARY KEY,revision TEXT,manifest TEXT);
          CREATE TABLE footprints(n INTEGER PRIMARY KEY,id TEXT);
          CREATE VIRTUAL TABLE extent USING rtree(n,w,e,s,north);
          INSERT INTO active VALUES('noaa-fixture','v1','{"version":5}');
        )");
    }
    auto cell=coarseCell();
    const auto box=rectangle(-.03,-.03,.03,.03);
    auto water=feature("water","DepthArea","DEPARE",box);
    water.sourceAttributes={{"DRVAL1",3.0},{"DRVAL2",10.0}};
    cell.features={coverage("coverage",box),water};
    FeatureStore local(directory/"features.sqlite");
    local.replace("local","test.000","depth",cell);
    api::EngineOptions options;
    options.network.offline=true;
    options.storage.cacheDirectory=directory;
    auto engine=api::Engine::create(options).value();
    engine->start().value();
    std::vector<api::GeoPosition> points{{0,-.01},{0,.01}};
    api::RoutingProfile profile{.lengthMeters=10,.beamMeters=3,.draftMeters=2,.airDraftMeters=14};
    auto check=[&]{return engine->routing().validate(points,profile).waitForResult().value();};
    require(!check()->hasValidatedRoute(),"Missing active pack ignored");
    {
        FeatureStore pack(root/"features.sqlite");
        cell.features={feature("land","LandArea","LNDARE",box)};
        pack.replace("pack","pack.000","obstacle",cell);
    }
    auto blocked=check();
    require(!blocked->issues.empty() && blocked->issues.front().feature.has_value(),"Missing pack feature ID");
    auto detail=engine->queries().feature(*blocked->issues.front().feature);
    require(detail && detail.value().id.fingerprint=="obstacle","Pack feature lookup opened local database");
    engine->shutdown();
}

void testOverviewReferral(const std::filesystem::path &path) {
    namespace api = chart_api::chart;
    FeatureStore writer(path);
    const auto box = rectangle(-.04, -.04, .04, .04);
    auto dataset = [&](bool overview) {
        auto cell = coarseCell();
        cell.metadata.producer = "550";
        cell.metadata.cell = overview ? "US2TESTA" : "US5TESTB";
        cell.metadata.compilationScale = overview ? 700000 : 12000;
        cell.metadata.depthDatum = "25";
        cell.metadata.depthUnits = "m";
        cell.features.clear();
        cell.features.push_back(coverage("included", box));
        auto depth = feature("band", "DepthArea", "DEPARE", box);
        depth.sourceAttributes = {{"DRVAL1", overview ? 0.0 : 9.1}, {"DRVAL2", overview ? 7.3 : 20.0}};
        cell.features.push_back(depth);
        auto quality = feature("survey", "QualityOfBathymetricData", "M_QUAL", box);
        quality.sourceAttributes = {{"CATZOC", std::int64_t(overview ? 6 : 3)}};
        if (overview)
            quality.sourceAttributes.push_back({"INFORM", std::string("Use Larger Scale ENCs")});
        cell.features.push_back(quality);
        return cell;
    };
    auto overview = dataset(true), detail = dataset(false);
    int revision = 0;
    auto install = [&](const auto &cell) {
        writer.replace("noaa/" + cell.metadata.cell + ".zip", "", "version-" + std::to_string(++revision), cell);
    };
    install(overview);
    api::EngineOptions options;
    options.storage.featureDatabase = path;
    options.storage.cacheDirectory = path.parent_path() / "overview-cache";
    options.network.offline = true;
    auto engine = api::Engine::create(options).value();
    engine->start().value();
    api::RoutingRequest request;
    request.vessel = {.lengthMeters = 10,
                      .beamMeters = 3,
                      .draftMeters = 2,
                      .airDraftMeters = 14,
                      .minimumUnderKeelClearanceMeters = .5};
    request.start = {0, -.01};
    request.destination = {0, .01};
    auto check = [&](bool expected) {
        auto r =
            engine->routing().validate({request.start, request.destination}, request.vessel).waitForResult().value();
        require(r->hasValidatedRoute() == expected, "Invalid overview referral decision");
        engine->processEvents();
        return r;
    };
    check(false);
    install(detail);
    auto report = engine->routing().calculate(request).waitForResult().value();
    require(report->hasValidatedRoute() && report->preferred().minimumWaterDepthMeters == 9.1 &&
                report->preferred().overviewReplacements.size() == 1 &&
                report->preferred().overviewReplacements.front().features.size() == 2 &&
                report->preferred().overviewReplacements.front().detailedChart.cell == "US5TESTB" &&
                report->sources.size() == 2,
            "Lost NOAA overview evidence or detail");
    auto survey = engine->routing().requiredData(request).value();
    survey.operation.wait().value();
    require(survey.result().value()->overviewReplacements.size() == 1 && survey.result().value()->issues.empty(),
            "Required data disagrees with validation");
    auto change = [&](ChartDataset modified) {
        install(modified);
        return check(false);
    };
    auto test = detail;
    request.vessel.minimumLateralClearanceMeters = 1; // The exclusion starts 2.2 m off axis.
    test.features.push_back(coverage("edge-gap", rectangle(-.0001, .00002, .0001, .00005), 2));
    change(test);
    test = detail;
    test.features[2] = feature("partial", "QualityOfBathymetricData", "M_QUAL", rectangle(-.04,-.04,.04,.00001));
    test.features[2].sourceAttributes = detail.features[2].sourceAttributes;
    change(test);
    test = detail;
    test.features.pop_back();
    change(test);
    test = detail;
    test.features[1].sourceAttributes = {{"DRVAL1", 1.0}, {"DRVAL2", 4.0}};
    change(test);
    test = detail;
    test.metadata.producer = "OTHER";
    change(test);
    test = detail;
    test.metadata.depthDatum = "12";
    change(test);
    install(detail);
    // The larger scale decides, whatever the overview says about itself.
    test = overview;
    test.features[2].sourceAttributes.pop_back();
    install(test);
    check(true);
    // An overview that puts land, a shore line or shallow water over a
    // detailed survey cannot close it.
    for (auto [least, most] : {std::pair{-1., 7.3}, {0., 2.}}) {
        test = overview;
        test.features[1].sourceAttributes = {{"DRVAL1", least}, {"DRVAL2", most}};
        install(test);
        check(true);
    }
    test = overview;
    test.features.push_back(feature("shore", "LandArea", "LNDARE", rectangle(-.001, -.001, .001, .001)));
    OGRLineString shoreline;
    shoreline.addPoint(-.002, 0);
    shoreline.addPoint(.002, 0);
    test.features.push_back(feature("line", "Coastline", "COALNE", shoreline));
    install(test);
    const auto quilted = check(true);
    require(quilted->preferred().overviewReplacements.size() == 1 &&
                std::ranges::any_of(quilted->preferred().overviewReplacements.front().features,
                                    [](const auto &id) { return id.sourceId == "shore"; }),
            "Overview land closed surveyed water without a trace");
    // The land of the chart that decides stays land.
    install(overview);
    auto island = detail;
    island.features.push_back(feature("island", "LandArea", "LNDARE", rectangle(-.001, -.001, .001, .001)));
    change(island);
    install(detail);
    // An assessed survey is what makes the detail better evidence.
    install(test);
    auto unassessed = detail;
    unassessed.features[2].sourceAttributes = {{"CATZOC", std::int64_t{6}}};
    change(unassessed);
    install(detail);
    test = overview;
    test.features.push_back(feature("isolated", "Sounding", "SOUNDG", OGRPoint(0, 0, 1)));
    change(test);
    test.features.back() = feature("wreck", "Wreck", "WRECKS", OGRPoint(0, 0));
    change(test);
    // A resolved least depth still does not confer permission to cross
    // the wreck. The unknown-depth case above also blocks the straight leg.
    test.features.back().sourceAttributes = {{"VALSOU", 7.6}, {"QUASOU", std::vector<std::int64_t>{6}}};
    change(test);
    // Make a wider survey window unsuitable for resolution, while the
    // narrow water around the wreck still has continuous assessed detail.
    auto narrow = detail;
    narrow.features[2] = feature("strip", "QualityOfBathymetricData", "M_QUAL", rectangle(-.04,-.0008,.04,.0008));
    narrow.features[2].sourceAttributes = detail.features[2].sourceAttributes;
    install(narrow);
    auto detour = engine->routing().calculate(request).waitForResult().value();
    require(detour->hasValidatedRoute() && detour->preferred().waypoints.size() > 2 &&
            detour->statistics.regions == 1, "No verified detour inside detailed survey");
    install(detail);
    // A shoal keeps the detailed chart from replacing the overview over a
    // whole search window. The detour follows water that the detailed chart
    // proves, across a contour that goes on into an area with another datum.
    install(overview);
    auto shoal = detail;
    shoal.features = {coverage("included", box)};
    const auto near = rectangle(-.04, -.04, .04, .0018), north = rectangle(-.04, .0018, .04, .04);
    const auto shallow = rectangle(-.001, -.001, .001, .001);
    auto deep = near;
    deep.addRing(shallow.getExteriorRing());
    auto band = [&](const char *id, const OGRPolygon &area, double least, double most) {
        shoal.features.push_back(feature(id, "DepthArea", "DEPARE", area));
        shoal.features.back().sourceAttributes = {{"DRVAL1", least}, {"DRVAL2", most}};
    };
    band("shoal", shallow, 1, 3);
    band("deep", deep, 9.1, 20);
    band("north", north, 9.1, 20);
    shoal.features.push_back(detail.features[2]);
    shoal.features.push_back(feature("datum", "SoundingDatum", "M_SDAT", rectangle(-.04, .0019, .04, .04)));
    shoal.features.back().sourceAttributes = {{"VERDAT", std::int64_t{12}}};
    OGRLineString line;
    line.addPoint(.005, -.039);
    line.addPoint(.005, .039);
    auto contour = feature("contour", "DepthContour", "DEPCNT", line);
    contour.sourceAttributes = {{"VALDCO", 9.1}};
    shoal.features.push_back(contour);
    install(shoal);
    check(false);
    auto around = engine->routing().calculate(request).waitForResult().value();
    require(around->hasValidatedRoute() && around->preferred().waypoints.size() > 2 &&
                std::ranges::all_of(around->preferred().waypoints,
                                    [](auto p) { return std::abs(p.latitude) < .0019; }) &&
                !around->preferred().overviewReplacements.empty(),
            "The overview chart closed the water around a charted shoal");
    // A neighbour says that it does not cover this water. That takes nothing
    // from the chart that does.
    auto neighbour = detail;
    neighbour.metadata.cell = "US5TESTC";
    neighbour.features = {coverage("elsewhere", box, 2)};
    install(neighbour);
    require(engine->routing().calculate(request).waitForResult().value()->hasValidatedRoute(),
            "The gap of one chart cancelled the coverage of another");
    // Shallow contours close the water in a proposal as well. Each one would
    // cost an attempt otherwise.
    auto reefs = detail;
    for (int i = 0; i < 9; ++i) {
        OGRLineString reef;
        reef.addPoint(-.008 + .002 * i, i % 2 ? -.0004 : -.004);
        reef.addPoint(-.008 + .002 * i, i % 2 ? .004 : .0004);
        reefs.features.push_back(feature("reef" + std::to_string(i), "DepthContour", "DEPCNT", reef));
        reefs.features.back().sourceAttributes = {{"VALDCO", 1.0}};
    }
    install(reefs);
    require(engine->routing().calculate(request).waitForResult().value()->hasValidatedRoute(),
            "Known shallow contours used up the attempts");
    // Outside the detailed survey the overview still decides.
    shoal.features.front() = coverage("included", rectangle(-.04, -.0005, .04, .0005));
    install(shoal);
    require(!engine->routing().calculate(request).waitForResult().value()->hasValidatedRoute(),
            "A detour left the detailed survey");
    install(detail);
    // A rule about activities does not close the water. It comes with the
    // route, once for each rule.
    test.features.back() = feature("rule", "RestrictedArea", "RESARE", box);
    for (auto [code, reason] : {std::pair{16, "No-discharge zone"},
                                {13, "No-wake zone"},
                                {1, "Restricted activities in this area"},
                                {8, "Entry is restricted. Read the rule before you enter"}}) {
        test.features.back().sourceAttributes = {{"RESTRN", std::vector<std::int64_t>{code}},
                                                 {"INFORM", std::string("Regulated by 33 CFR 1.05-1. Call first")}};
        install(test);
        const auto advised = check(true);
        const auto &notes = advised->preferred().advisories;
        require(notes.size() == 1 && notes.front().reason == reason && notes.front().feature &&
                    notes.front().feature->sourceId == "rule" && notes.front().position && notes.front().leg == 0 &&
                    notes.front().note.find("Call first") != std::string::npos,
                "Lost the charted rule along a route");
        const auto xml = api::writeRouteGpx(advised->preferred());
        const auto description = api::readGpx(xml).value().routeDescription;
        require(description.find("Leg 1") != std::string::npos && description.find(reason) != std::string::npos && description.find("Call first") != std::string::npos &&
                    api::readRouteGpx(xml).value() == advised->preferred().waypoints,
                "GPX lost the charted restriction or changed the validated path");
    }
    // One section can hold several rules, and each chart spells a name its way.
    const auto rules = test;
    for (auto [name, code, note, count] :
         {std::tuple{"", 1, "REGULATED BY 33 CFR 1.05-1.  Call first", 1}, {"Harbour", 1, "Regulated by 33 CFR 1.05-1(b). Call first", 2},
          {"", 8, "Regulated by 33 CFR 1.05-1. Call first", 2}}) {
        test.features.back().sourceAttributes = {{"RESTRN", std::int64_t{1}},
                                                 {"OBJNAM", std::string("Harbor")},
                                                 {"INFORM", std::string("Regulated by 33 CFR 1.05-1. Call first")}};
        test.features.push_back(feature("another", "RestrictedArea", "RESARE", box));
        test.features.back().sourceAttributes = {{"RESTRN", std::int64_t{code}}, {"OBJNAM", std::string(name)},
                                                 {"INFORM", std::string(note)}};
        install(test);
        require(check(true)->preferred().advisories.size() == std::size_t(count), "Merged two rules or repeated one");
        test = rules;
    }
    // Two different rules can share a CFR citation and an entry warning.
    test.features.back().sourceAttributes = {{"RESTRN", std::vector<std::int64_t>{8, 25}},
                                             {"OBJNAM", std::string("Harbor & <river>")},
                                             {"INFORM", std::string("Security zone, 33 CFR 165.169")}};
    auto second = feature("speed", "RestrictedArea", "RESARE", box);
    second.sourceAttributes = {{"RESTRN", std::vector<std::int64_t>{8, 27}},
                               {"INFORM", std::string("Security zone, 33 CFR 165.169")}};
    test.features.push_back(second);
    install(test);
    auto security = check(true);
    const auto exported = api::readGpx(api::writeRouteGpx(security->preferred())).value();
    require(security->preferred().advisories.size() == 2 && exported.routeDescription.find("Stopping Prohibited") != std::string::npos &&
                exported.routeDescription.find("Speed Restricted") != std::string::npos && exported.routeDescription.find("Harbor & <river>") != std::string::npos &&
                exported.routeDescription.find("33 CFR 165.169") != std::string::npos,
            "Merged different restrictions or lost charted text in GPX");
    test = rules;
    // A no-discharge zone starts at departure, even if the chart at the
    // other end of the passage was visited first.
    for (int reverse = 0; reverse < 2; ++reverse) {
        test.features.back() = feature("east", "RestrictedArea", "RESARE", rectangle(.002, -.04, .03, .04));
        test.features.push_back(feature("west", "RestrictedArea", "RESARE", rectangle(-.03, -.04, -.002, .04)));
        for (auto &f : test.features)
            if (f.sourceType == "RESARE")
                f.sourceAttributes = {{"RESTRN", std::vector<std::int64_t>{16}}, {"INFORM", std::string("40 CFR 140")}};
        install(test);
        auto points = std::vector{request.start, api::GeoPosition{0, 0}, request.destination};
        if (reverse)
            std::ranges::reverse(points);
        auto trip = engine->routing().validate(points, request.vessel).waitForResult().value();
        const auto &notes = trip->preferred().advisories;
        require(notes.size() == 1 && notes.front().leg == 0 && notes.front().position && notes.front().feature &&
                    notes.front().feature->sourceId == (reverse ? "east" : "west"),
                "A repeated rule is attached to the wrong leg");
        test = rules;
    }
    // The same rule can be a part of an anchorage or a fishery zone. Anchoring
    // and trawling over a cable do not concern a vessel under way.
    for (auto [codes, reason] : {std::pair{std::vector<std::int64_t>{16}, "No-discharge zone"},
                                 {{13}, "No-wake zone"},
                                 {{1, 27}, "Restricted activities in this area"},
                                 {{2, 8}, "Entry is restricted. Read the rule before you enter"},
                                 {{2, 6, 24}, ""}}) {
        for (auto [name, code] : {std::pair{"AnchorageArea", "ACHARE"}, {"FisheryZone", "FSHZNE"}, {"CableArea", "CBLARE"}}) {
            test.features.back() = feature("zone", name, code, box);
            test.features.back().sourceAttributes = {{"RESTRN", codes}};
            install(test);
            const auto passed = check(true);
            const auto &notes = passed->preferred().advisories;
            require(*reason ? notes.size() == 1 && notes.front().reason == reason : notes.empty(),
                    "Wrong caution for a rule outside a restricted area");
        }
    }
    test.features.back() = feature("rule", "RestrictedArea", "RESARE", box);
    // A chart that leaves out dangers cannot carry a route. That concerns
    // the overview only where the detailed chart has none of its own.
    const auto sketchy = [&](ChartDataset chart) {
        chart.features.push_back(feature("sketchy", "CautionArea", "CTNARE", rectangle(-.002, -.002, .002, .002)));
        chart.features.back().sourceAttributes = {
            {"INFORM", std::string("Most features, including bathymetry, are omitted in this area. The minimal depiction "
                                   "of detail in this area does not support safe navigation.")}};
        return chart;
    };
    install(sketchy(overview));
    require(check(true)->preferred().advisories.empty(), "Overview warned about detail that another chart has");
    auto discharge = sketchy(overview);
    discharge.features.back().sourceAttributes.push_back({"RESTRN", std::vector<std::int64_t>{16}});
    install(discharge);
    const auto marked = check(true);
    require(marked->preferred().advisories.size() == 1 &&
                marked->preferred().advisories.front().reason == "No-discharge zone",
            "A more detailed survey must resolve the omission but preserve the discharge rule");
    auto closed = sketchy(overview);
    closed.features.back().sourceAttributes.push_back({"RESTRN", std::vector<std::int64_t>{16, 7}});
    require(change(closed)->status == api::RouteStatus::prohibitedPassage,
            "A detailed survey erased a prohibition on a caution area");
    install(sketchy(overview));
    // A tap on shore has no surveyed water. Report the actual land first
    // even if the overview was read before the harbour chart.
    auto shore = detail;
    shore.features[1] = feature("land", "LandArea", "LNDARE", box);
    install(shore);
    const auto ashore = engine->routing().calculate(request).waitForResult().value();
    require(!ashore->hasValidatedRoute() && ashore->status == api::RouteStatus::prohibitedPassage &&
                !ashore->issues.empty() && ashore->issues.front().feature &&
                ashore->issues.front().feature->type == "LNDARE" && ashore->issues.front().chart &&
                ashore->issues.front().chart->cell == "US5TESTB" &&
                std::ranges::any_of(ashore->issues, [](const auto &issue) {
                    return issue.feature && issue.feature->type == "M_QUAL";
                }),
            "An overview warning hid the detailed chart's land at departure");
    install(detail);
    require(change(sketchy(detail))->status == api::RouteStatus::insufficientEvidence,
            "Passed an area where the best chart leaves out dangers");
    const auto avoided = engine->routing().calculate(request).waitForResult().value();
    require(avoided->hasValidatedRoute() && avoided->preferred().waypoints.size() > 2, "No way around omitted detail");
    install(detail);
    // Nothing says what this area is about.
    test.features.back().sourceAttributes.clear();
    install(test);
    require(check(false)->status == api::RouteStatus::conditional, "Unexplained restricted area opened");
    test.features.back().sourceAttributes = {{"RESTRN", std::vector<std::int64_t>{16, 7}}};
    install(test);
    require(check(false)->status == api::RouteStatus::prohibitedPassage, "Lost prohibition in mixed restriction list");
    install(overview);
    check(true);
    // A replacement can be visible only through its exclusion. An older
    // edition of the detailed chart decides nothing any more. The current
    // one still does beside an overview that has been withdrawn here.
    for (auto replacement : {detail, overview}) {
        const bool current = replacement.metadata.cell == overview.metadata.cell;
        replacement.metadata.update = "10";
        replacement.features = {coverage("excluded", box, 2)};
        writer.replace("replacement", "", "newer-" + replacement.metadata.cell, replacement);
        auto evidence = engine->queries().routingEvidence(
            std::array{request.start, request.destination}, 6).value();
        require(evidence.coverageSources.size() == 2 &&
                    std::ranges::any_of(evidence.features, [](const auto &f) {
                        return f.chart.update == "10" && f.id.source == "replacement";
                    }), "Missing exclusion-only generation in regression fixture");
        check(current);
        auto required = engine->routing().requiredData(request).value();
        required.operation.wait().value();
        require(required.result().value()->overviewReplacements.empty() != current,
                "Superseded source authorized an overview referral");
    }
    engine->shutdown();
}

// Geometry in steps of about a metre at the equator.
constexpr double metre = 1. / 111'320;

// One engine over a fresh database, for routes from chart data in the test.
struct RouteBench {
    explicit RouteBench(const std::filesystem::path &path) : writer(path) {
        options.storage.featureDatabase = path;
        options.storage.cacheDirectory = path.parent_path() / (path.stem().string() + "-cache");
        options.network.offline = true;
        engine = chart_api::chart::Engine::create(options).value();
        engine->start().value();
        request.vessel = {.lengthMeters = 10,
                          .beamMeters = 3,
                          .draftMeters = 2,
                          .airDraftMeters = 14,
                          .minimumUnderKeelClearanceMeters = .5,
                          .minimumOverheadClearanceMeters = 1};
    }
    ~RouteBench() { engine->shutdown(); }
    void install(const ChartDataset &cell) {
        writer.replace("noaa/" + cell.metadata.cell + ".zip", "", "version-" + std::to_string(++revision), cell);
    }
    auto validate() {
        engine->processEvents();
        return engine->routing().validate({request.start, request.destination}, request.vessel).waitForResult().value();
    }
    auto calculate() {
        engine->processEvents();
        return engine->routing().calculate(request).waitForResult().value();
    }
    static ChartDataset noaa(std::string cell, unsigned scale) {
        ChartDataset data;
        data.metadata = coarseCell().metadata;
        data.metadata.producer = "550";
        data.metadata.cell = std::move(cell);
        data.metadata.compilationScale = scale;
        data.metadata.depthDatum = "25";
        data.metadata.elevationDatum = "17";
        return data;
    }
    static ChartFeature depth(std::string id, const OGRGeometry &area, double least, double most) {
        auto result = feature(std::move(id), "DepthArea", "DEPARE", area);
        result.sourceAttributes = {{"DRVAL1", least}, {"DRVAL2", most}};
        return result;
    }
    static ChartFeature survey(std::string id, const OGRGeometry &area, std::int64_t zone) {
        auto result = feature(std::move(id), "QualityOfBathymetricData", "M_QUAL", area);
        result.sourceAttributes = {{"CATZOC", zone}};
        return result;
    }
    FeatureStore writer;
    chart_api::chart::EngineOptions options;
    std::unique_ptr<chart_api::chart::Engine> engine;
    chart_api::chart::RoutingRequest request;
    int revision{};
};

// The edge of a corridor is straight in metres, not in degrees. A hole of a
// depth area that ends a few centimetres before the edge can then cross it.
void testBankBesideCorridor(const std::filesystem::path& path) {
    FeatureStore store(path);
    NavigationQuery query;
    query.kind = NavigationQueryKind::corridor;
    query.points = {{-74, 40.9}, {-73.94, 40.93}, {-73.9, 40.93}};
    query.radiusMetres = 100;
    const auto leg = geodesicInverse(query.points[0], query.points[1]);
    const auto middle = geodesicDirect(query.points[0], leg.initialBearingDegrees, leg.distanceMetres / 2);
    for (const double gap : {.1, .2, .3, .4}) {
        const auto tip = geodesicDirect(middle, leg.initialBearingDegrees - 90, query.radiusMetres - gap);
        OGRLinearRing bank;
        bank.addPoint(tip.longitude, tip.latitude);
        for (const double turn : {60, 120}) {
            const auto corner = geodesicDirect(tip, leg.initialBearingDegrees + turn, 160);
            bank.addPoint(corner.longitude, corner.latitude);
        }
        bank.closeRings();
        auto water = rectangle(-74.05, 40.85, -73.85, 40.98);
        water.addRing(&bank);
        auto cell = RouteBench::noaa("US5TESTB", 12000);
        cell.features = {coverage("covered", water), RouteBench::depth("water", water, 9.1, 20)};
        store.replace("local", "bank.000", std::to_string(gap), cell);
        const auto result = queryNavigation(store, query);
        const auto& depth = match(result, "water").chartedValues.front();
        require(!depth.uncertain && !depth.datum.empty(), "A bank beside a corridor hid the datum of the depth area");
    }
}
// A chart class of S-57 can stand for several of S-101.
void testMooringsInChannel(const std::filesystem::path& path) {
    RouteBench bench(path);
    const auto box = rectangle(-.05, -.05, .05, .05);
    auto chart = RouteBench::noaa("US5TESTB", 12000);
    chart.features = {coverage("covered", box), RouteBench::depth("water", box, 9.1, 20),
                      RouteBench::survey("quality", box, 3)};
    double x = -.01;
    for (const auto name : {"Dolphin", "MooringBuoy", "Bollard"}) {
        const OGRPoint place(x += .005, 0);
        chart.features.push_back(feature(name, name, "MORFAC", place));
    }
    bench.install(chart);
    bench.request.start = {0, -.02};
    bench.request.destination = {0, .02};
    const auto report = bench.calculate();
    require(report->hasValidatedRoute() && report->statistics.validationPasses == 1,
            "Only the check of a route found the moorings on it");
}

// An object with a position that is not on the globe can be anywhere on its
// chart. No route there is safe, and all other charts stay as they are.
void testDamagedPositions(const std::filesystem::path& path) {
    using chart_api::chart::GeoPosition;
    constexpr double nan = std::numeric_limits<double>::quiet_NaN();
    RouteBench bench(path);
    const auto install = [&](int n, const ChartFeature* damaged) {
        const auto box = rectangle(-74 + n * .1, 39.95, -73.9 + n * .1, 40.05);
        auto chart = RouteBench::noaa("US5TEST" + std::to_string(n), 12000);
        chart.features = {coverage("covered", box), RouteBench::depth("water", box, 9.1, 20),
                          RouteBench::survey("quality", box, 3)};
        if (damaged) chart.features.push_back(*damaged);
        bench.install(chart);
    };
    const auto calculate = [&](double from, double to) {
        bench.request.start = GeoPosition{40, from};
        bench.request.destination = GeoPosition{40, to};
        return bench.calculate();
    };
    for (int n = 0; n < 4; ++n) install(n, nullptr);
    require(calculate(-73.98, -73.72)->hasValidatedRoute(), "No way over open water");

    std::vector<ChartFeature> objects;
    for (const GeoPoint damaged : {GeoPoint{200, 40.01}, {-73.845, 95}, {-73.845, nan}, {400, 95}}) {
        OGRLinearRing ring;
        for (const auto& corner : {GeoPoint{-73.855, 39.99}, {-73.845, 39.99}, damaged, {-73.855, 40.01}})
            ring.addPoint(corner.longitude, corner.latitude);
        ring.closeRings();
        OGRPolygon land;
        land.addRing(&ring);
        objects.push_back(feature("land", "LandArea", "LNDARE", land));
        objects.push_back(feature("wreck", "Wreck", "WRECKS", OGRPoint(damaged.longitude, damaged.latitude)));
    }
    for (const auto& object : objects) {
        install(1, &object);
        const auto along = calculate(-73.88, -73.82), across = calculate(-73.98, -73.72);
        require(!along->hasValidatedRoute() && !across->hasValidatedRoute(), "A route ignores a misplaced " + object.sourceId);
        require(across->statistics.validationPasses < 20, "Tried to go around an object without a place");
        require(calculate(-73.78, -73.72)->hasValidatedRoute(), "A damaged chart closed another one");
    }
    const auto house = feature("house", "Building", "BUISGL", OGRPoint(-73.85, 95));
    install(1, &house);
    require(calculate(-73.98, -73.72)->hasValidatedRoute(), "A misplaced building closed the water");
}

// Generate the four-shard cases in docs/routing/benchmarks.md for the CLI.
void writeRoutingBenchmark(const std::filesystem::path &path, std::string_view scenario) {
    FeatureStore writer(path / "features.sqlite", FeatureStore::Mode::readWrite, {.shards = 4});
    const auto box = rectangle(-.5, -.7, .5, .7);
    const int charts = scenario == "many-charts" ? 8 : 1;
    for (int n = 0; n < charts; ++n) {
        auto cell = RouteBench::noaa("US5T000" + std::to_string(n), 12000);
        cell.features = {coverage("covered", box), RouteBench::depth("depth", box, 9.1, 20),
                         RouteBench::survey("quality", box, 3)};
        if (scenario == "many-charts" || scenario == "depth-stack") {
            const int count = 880 / charts;
            for (int i = 0; i < count; ++i) {
                const double x = -.014 + i * .028 / count;
                cell.features.push_back(RouteBench::depth(std::to_string(i),
                    rectangle(x, -.0001, x + .02 / count, .0001), 9.1, 20));
            }
        } else if (scenario == "soundings") {
            OGRMultiPoint row;
            for (int i = 0; i < 400; ++i) {
                const OGRPoint p(-.014 + i * .002 / 400, 0, 8. + i % 4);
                row.addGeometry(&p);
            }
            cell.features.push_back(feature("sound", "Sounding", "SOUNDG", row));
        } else {
            OGRLinearRing shore;
            if (scenario == "peninsula") {
                for (int i = 0; i <= 400; ++i)
                    shore.addPoint(-.02 - (i % 2) * .0008, .6 - .9 * i / 400);
                for (int i = 400; i >= 0; --i)
                    shore.addPoint(.02 + (i % 2) * .0008, .6 - .9 * i / 400);
            } else {
                const int count = scenario == "detailed-island" ? 4000 : 32;
                for (int i = 0; i < count; ++i) {
                    const double angle = i * 2 * std::numbers::pi / count, r = .004 + .0001 * (i % 2);
                    shore.addPoint(r * std::cos(angle), r * std::sin(angle));
                }
            }
            shore.closeRings();
            OGRPolygon island;
            island.addRing(&shore);
            cell.features.push_back(feature("island", "LandArea", "LNDARE", island));
        }
        writer.replace("noaa/" + cell.metadata.cell + ".zip", "", "test", cell);
    }
}

// NOAA draws a bridge as its whole deck. The charted height applies where
// the opening is, and only a fairway shows that on a long deck.
void testChartedCrossings(const std::filesystem::path &path) {
    using enum chart_api::chart::RouteStatus;
    RouteBench bench(path);
    bench.request.start = {0, -.01};
    bench.request.destination = {0, .01};
    const auto box = rectangle(-.04, -.04, .04, .04);
    auto chart = RouteBench::noaa("US5TESTB", 12000);
    chart.features = {coverage("included", box), RouteBench::depth("water", box, 9.1, 20),
                      RouteBench::survey("quality", box, 3)};
    const auto base = chart.features;
    const auto span = [&](double north, double height, std::optional<double> width) {
        auto deck = feature("deck", "Bridge", "BRIDGE", rectangle(-10 * metre, -200 * metre, 10 * metre, north * metre));
        deck.sourceAttributes = {{"CATBRG", std::int64_t{1}}, {"VERCLR", height}};
        if (width)
            deck.sourceAttributes.push_back({"HORCLR", *width});
        return deck;
    };
    const auto lane = [&](double south, double north) {
        return feature("lane", "Fairway", "FAIRWY", rectangle(-.01, south * metre, .01, north * metre));
    };
    const auto check = [&](std::initializer_list<ChartFeature> extra, chart_api::chart::RouteStatus expected,
                           std::string_view what) {
        chart.features = base;
        chart.features.insert(chart.features.end(), extra);
        bench.install(chart);
        const auto report = bench.validate();
        require(report->status == expected && report->hasValidatedRoute() == (expected == validatedCandidate), what);
        return report;
    };
    const auto noted = [](ChartFeature f, std::string name, std::string text) {
        f.sourceAttributes.push_back({std::move(name), std::move(text)});
        return f;
    };
    const auto centred = check({span(200, 20, 350)}, validatedCandidate, "Closed the middle of a single span");
    require(centred->preferred().crossings.size() == 1 &&
                std::abs(*centred->preferred().minimumOverheadClearanceMeters - 6) < .01,
            "Lost the clearance under a deck");
    {
        auto side = noted(span(100, 20, 290), "OBJNAM", "Twin Bridge");
        auto main = feature("main", "Bridge", "BRIDGE", rectangle(-10 * metre, 100 * metre, 10 * metre, 460 * metre));
        main.sourceAttributes = {{"CATBRG", std::int64_t{1}}, {"VERCLR", 25.}, {"HORCLR", 345.},
                                 {"OBJNAM", std::string("Twin Bridge")}};
        // The side span clears the mast, but the adjacent higher one is
        // preferable for a new passage. Do not reroute an exact check.
        check({side, main}, validatedCandidate, "Side span no longer validates");
        const auto balanced = bench.calculate();
        require(balanced->hasValidatedRoute() && balanced->preferred().crossings.size() == 1 &&
                    balanced->preferred().crossings.front().feature.sourceId == "main",
                "Balanced routing missed the higher, wider opening");
        auto shoal = RouteBench::depth("shoal", rectangle(-.002, 100 * metre, .002, 470 * metre), 0, 1);
        check({side, main, shoal}, validatedCandidate, "The legal side span was closed");
        const auto fallback = bench.calculate();
        require(fallback->hasValidatedRoute() && fallback->preferred().waypoints.size() == 2 &&
                    fallback->preferred().crossings.front().feature.sourceId == "deck",
                "A preference for the higher opening displaced a safe passage");
    }
    check({span(200, 14.5, 350)}, insufficientHeight, "Mast passed a low deck");
    check({span(200, 20, 5)}, insufficientWidth, "Boat passed a narrow span");
    check({span(2000, 20, 350)}, insufficientWidth, "Guessed where a long deck opens");
    check({span(2000, 20, {})}, insufficientWidth, "Passed a deck without any charted opening");
    check({span(2000, 20, 350), lane(-100, 100)}, validatedCandidate, "Fairway under a deck closed");
    check({span(2000, 20, 350), lane(-100, 1)}, insufficientWidth, "Pier beside the fairway ignored");
    check({span(2000, 20, 350), lane(300, 600)}, insufficientWidth, "Opening elsewhere on the deck used");
    // The note gives the lowest height, or how much a hoist takes away.
    check({noted(span(200, 20, 350), "INFORM", "Clearance 14.2 meters/47 feet at the sides")}, insufficientHeight,
          "Lower height in a note ignored");
    check({noted(span(200, 20, 350), "INFORM", "When in operation, traveler reduces vertical clearance by 2.1 meters")},
          validatedCandidate, "Small reduction closed a high bridge");
    check({noted(span(200, 16, 350), "INFORM", "When in operation, traveler reduces vertical clearance by 2.1 meters")},
          insufficientHeight, "Traveler under the deck ignored");
    for (const char *text : {"When in operation, traveler reduces vertical clearance",
                             "When in operation, traveler reduces vertical clearance to 5 meters"})
        check({noted(span(200, 20, 350), "INFORM", text)}, insufficientEvidence, "Reduction without a figure ignored");
    // A note can give both. Heights without metres count as well.
    for (const char *text :
         {"Clearance 14.2 meters at the sides. When in operation, traveler reduces vertical clearance by 2.1 meters",
          "When in operation, traveler reduces vertical clearance by 2.1 meters/7 feet. Clearance 14.2 meters at the sides",
          "Clearance 47 feet at the sides", "Clearance 47 feet (14.2 meters) at the sides"})
        check({noted(span(200, 20, 350), "INFORM", text)}, insufficientHeight, "Lower height beside a reduction ignored");
    for (auto [text, height] :
         {std::pair{"Horizontal clearance 1,280.2 meters/4,200 feet, vertical clearance 19 meters/62 feet at center", 19.},
          {"Vertical clearance 19 m / 62ft. A platform when in operation reduces vertical clearances by 2 meters/6 feet", 17.}})
        require(std::abs(check({noted(span(200, 20, 350), "INFORM", text)}, validatedCandidate, "Misread a bridge note")
                             ->preferred().crossings.front().availableHeightMeters - height) < .01,
                "Wrong height from a bridge note");
    for (const char *text : {"Under construction", "Bridge is closed to navigation", "Clearance reported 2019",
                             "Under construction. When in operation, platform reduces vertical clearance by 2 meters"})
        check({noted(span(200, 20, 350), "INFORM", text)}, insufficientEvidence, "Bridge at work treated as finished");
    check({noted(span(200, 20, 350), "STATUS", "4")}, insufficientEvidence, "Bridge status ignored");
    // Suspension bridges and viaducts do not open. A list can name both.
    for (auto kinds : {std::vector<std::int64_t>{12}, {1, 12}, {10}, {1, 9}}) {
        auto hung = span(200, 20, 350);
        hung.sourceAttributes.front() = {"CATBRG", kinds};
        check({hung}, validatedCandidate, "Suspension bridge treated as movable");
    }
    for (auto kinds : {std::vector<std::int64_t>{1, 5}, {9}, {6}}) {
        auto unclear = span(200, 20, 350);
        unclear.sourceAttributes.front() = {"CATBRG", kinds};
        check({unclear}, insufficientEvidence, "Partly movable bridge treated as fixed");
    }
    auto lift = span(200, 20, 350);
    lift.sourceAttributes.front() = {"CATBRG", std::int64_t{5}};
    check({lift}, insufficientEvidence, "Movable bridge treated as fixed");
    // A wire needs room for the voltage beside the height of the mast.
    OGRLineString line;
    line.addPoint(0, -.01);
    line.addPoint(0, .01);
    auto cable = feature("cable", "CableOverhead", "CBLOHD", line);
    cable.sourceAttributes = {{"VERCLR", 26.}};
    const auto below = check({cable}, validatedCandidate, "High cable closed the water");
    require(std::ranges::any_of(below->preferred().advisories,
                                [](const auto &a) { return a.feature && a.feature->sourceId == "cable"; }),
            "Cable without a safe clearance went unmentioned");
    cable.sourceAttributes = {{"VERCLR", 24.}};
    check({cable}, insufficientHeight, "Mast close to a wire");
    // A bridge of the overview counts until the detailed chart has it too.
    chart.features = base;
    bench.install(chart);
    auto overview = RouteBench::noaa("US2TESTA", 700000);
    overview.features = {coverage("included", box), RouteBench::depth("water", box, 0, 10),
                         RouteBench::survey("quality", box, 6), span(2000, 20, 350)};
    bench.install(overview);
    require(!bench.validate()->hasValidatedRoute(), "Bridge missing on the detailed chart ignored");
    check({span(200, 20, 350)}, validatedCandidate, "Same bridge on two charts counted twice");
}

// Values that a chart leaves out, and limits that follow a survey.
void testOptionalDepths(const std::filesystem::path &path) {
    RouteBench bench(path);
    bench.request.start = {0, -.01};
    bench.request.destination = {0, .01};
    const auto box = rectangle(-.04, -.04, .04, .04);
    auto chart = RouteBench::noaa("US5TESTB", 12000);
    const auto check = [&](bool expected, std::string_view what) {
        bench.install(chart);
        require(bench.validate()->hasValidatedRoute() == expected, what);
    };
    auto channel = feature("channel", "DredgedArea", "DRGARE", box);
    channel.sourceAttributes = {{"DRVAL1", 9.1}};
    chart.features = {coverage("included", box), channel, RouteBench::survey("quality", box, 3)};
    check(true, "Dredged channel needs a maximum depth");
    chart.features[1].sourceAttributes = {{"DRVAL2", 9.1}};
    check(false, "Dredged channel without its minimum depth accepted");
    chart.features[1] = feature("water", "DepthArea", "DEPARE", box);
    chart.features[1].sourceAttributes = {{"DRVAL1", 9.1}};
    check(false, "Incomplete depth area accepted");
    // A contour along the seam of two surveys has the quality of neither.
    chart.features = {coverage("included", box), RouteBench::depth("water", box, 9.1, 20),
                      RouteBench::survey("west", rectangle(-.04, -.04, 0, .04), 3),
                      RouteBench::survey("east", rectangle(0, -.04, .04, .04), 4)};
    OGRLineString line;
    line.addPoint(-.02, -.02);
    line.addPoint(.02, .02);
    chart.features.push_back(feature("contour", "DepthContour", "DEPCNT", line));
    chart.features.back().sourceAttributes = {{"VALDCO", 9.1}};
    check(true, "Deep contour across two surveys closed the water");
    chart.features.back().sourceAttributes = {{"VALDCO", 1.8}};
    check(false, "Shallow contour across two surveys ignored");
    // One that weaves along the seam has more pieces than a query resolves.
    chart.features[2] = RouteBench::survey("south", rectangle(-.04, -.04, .04, 0), 3);
    chart.features[3] = RouteBench::survey("north", rectangle(-.04, 0, .04, .04), 4);
    OGRLineString weave;
    for (int i = 0; i <= 200; ++i)
        weave.addPoint(-.008 + i * .00008, (i % 2 ? .5 : -.5) * metre);
    chart.features.back() = feature("contour", "DepthContour", "DEPCNT", weave);
    chart.features.back().sourceAttributes = {{"VALDCO", 9.1}};
    check(true, "Deep contour with too many pieces closed the water");
    chart.features.back().sourceAttributes = {{"VALDCO", 1.8}};
    check(false, "Shallow contour with too many pieces ignored");
}

// A few islands in open water. The way past them is nearly as short as it can
// be and turns only at an island.
void testOpenWater(const std::filesystem::path &path) {
    RouteBench bench(path);
    const auto box = rectangle(-.4, -.4, .4, .4);
    auto chart = RouteBench::noaa("US4TESTB", 45000);
    chart.features = {coverage("included", box), RouteBench::depth("water", box, 20, 30), RouteBench::survey("quality", box, 3)};
    chart.features.push_back(feature("middle", "LandArea", "LNDARE", rectangle(-.02, -.03, .02, .01)));
    int count = 0;
    // The others lie to the side, some of them close to the way past.
    for (const auto &[west, south] : {std::pair{-.05, .05}, {.03, -.12}, {-.09, -.2}, {.02, .12}, {-.2, -.02}, {.1, .02}})
        chart.features.push_back(feature("island" + std::to_string(++count), "LandArea", "LNDARE",
                                         rectangle(west, south, west + .01, south + .01)));
    bench.install(chart);
    bench.request.start = {0, -.3};
    bench.request.destination = {0, .3};
    // From here to the corners of the middle island and on.
    const double shortest = (std::hypot(.28, .01) + .04 + std::hypot(.28, .01)) * 60.1;
    for (auto mode : {chart_api::chart::RoutingMode::balanced, chart_api::chart::RoutingMode::shortestDistance}) {
        bench.request.mode = mode;
        const auto report = bench.calculate();
        require(report->hasValidatedRoute(), "No passage between islands in open water");
        const auto &route = report->preferred();
        require(route.waypoints.size() <= 4, "Needless waypoints in open water");
        require(route.distanceNauticalMiles < shortest * 1.004, "A detour through open water");
        require(report->statistics.validationPasses == 1, "The first proposal in open water failed");
    }
    // Nothing in the way leaves a single leg.
    bench.request.start = {.3, -.3};
    bench.request.destination = {.2, .3};
    require(bench.calculate()->preferred().waypoints.size() == 2, "Needless waypoints on a clear leg");
}

// Metres between a leg and a place, near the equator.
double apart(const std::vector<chart_api::chart::GeoPosition> &way, double x, double y) {
    OGRLineString line;
    for (auto p : way)
        line.addPoint(p.longitude, p.latitude);
    const OGRPoint place(x, y);
    return static_cast<const OGRGeometry &>(line).Distance(&place) / metre;
}

// What a mode prefers can be worth a longer way.
void testRoutingModes(const std::filesystem::path &path) {
    using enum chart_api::chart::RoutingMode;
    RouteBench bench(path);
    const auto box = rectangle(-.2, -.2, .2, .2);
    auto chart = RouteBench::noaa("US4TESTB", 45000);
    // The coast is close to a direct leg, but not in its way.
    chart.features = {coverage("included", box), RouteBench::depth("water", box, 20, 30), RouteBench::survey("quality", box, 3),
                      feature("coast", "LandArea", "LNDARE", rectangle(-.03, .0006, .03, .01))};
    const auto open = chart.features;
    bench.request.start = {0, -.05};
    bench.request.destination = {0, .05};
    const auto plan = [&](chart_api::chart::RoutingMode mode) {
        bench.request.mode = mode;
        const auto report = bench.calculate();
        require(report->hasValidatedRoute(), "No passage in some mode");
        return report->preferred();
    };
    bench.install(chart);
    const auto direct = plan(shortestDistance), wide = plan(greatestClearance);
    require(direct.waypoints.size() == 2 && plan(balanced).waypoints.size() == 2, "Left a clear leg");
    require(apart(wide.waypoints, 0, .0006) > 4 * apart(direct.waypoints, 0, .0006) &&
                wide.distanceNauticalMiles < 1.05 * direct.distanceNauticalMiles,
            "Kept close to a coast, or went too far around it");
    // A channel with a bend beside the direct line.
    OGRPolygon channel;
    OGRLinearRing banks;
    for (auto [x, y] : {std::pair{-.06, -.002}, {0., -.022}, {.06, -.002}, {.06, .002}, {0., -.018}, {-.06, .002}})
        banks.addPoint(x, y);
    banks.closeRings();
    channel.addRing(&banks);
    chart.features = open;
    chart.features.push_back(feature("channel", "Fairway", "FAIRWY", channel));
    bench.install(chart);
    const auto marked = plan(preferredChannels);
    require(plan(balanced).waypoints.size() == 2, "Balanced routing took a longer channel");
    OGRLineString way;
    for (auto p : marked.waypoints)
        way.addPoint(p.longitude, p.latitude);
    const std::unique_ptr<OGRGeometry> inside(way.Intersection(&channel));
    require(inside && OGR_G_Length(OGRGeometry::ToHandle(inside.get())) > .95 * way.get_Length() &&
                marked.waypoints.size() <= 6, "Preferred channels were left, or followed with needless waypoints");
    // The same request gives the same answer.
    require(plan(preferredChannels).waypoints == marked.waypoints, "A repeated request changed the passage");
    // A channel can be narrower than the cells that the search looks ahead with.
    OGRPolygon narrow;
    OGRLinearRing sides;
    for (auto [x, y] : {std::pair{-.052, -.0002}, {-.0402, .0402}, {.0402, .0442}, {.052, -.0002}, {.0496, -.0002}, {.0396, .0438},
                        {-.0396, .0398}, {-.0496, -.0002}})
        sides.addPoint(x, y);
    sides.closeRings();
    narrow.addRing(&sides);
    chart.features = {open.begin(), open.end() - 1};
    chart.features.push_back(feature("channel", "Fairway", "FAIRWY", narrow));
    bench.install(chart);
    for (const auto algorithm : {chart_api::chart::RoutingAlgorithm::dijkstra, chart_api::chart::RoutingAlgorithm::astar}) {
        bench.request.algorithm = algorithm;
        const double distance = plan(preferredChannels).distanceNauticalMiles;
        require(distance > 9 && distance < 11, "Missed a narrow channel: " + std::to_string(distance) + " NM");
    }
}

// Each side of an island is a passage of its own.
void testAlternatives(const std::filesystem::path &path) {
    RouteBench bench(path);
    const auto box = rectangle(-.2, -.2, .2, .2);
    auto chart = RouteBench::noaa("US4TESTB", 45000);
    chart.features = {coverage("included", box), RouteBench::depth("water", box, 20, 30), RouteBench::survey("quality", box, 3),
                      feature("west", "LandArea", "LNDARE", rectangle(-.03, -.005, -.005, .005)),
                      feature("east", "LandArea", "LNDARE", rectangle(.005, -.005, .02, .005))};
    bench.install(chart);
    bench.request.start = {-.05, 0};
    bench.request.destination = {.05, 0};
    bench.request.alternatives = 3;
    const auto report = bench.calculate();
    require(report->hasValidatedRoute() && report->candidates.size() == 3, "Missing passages around two islands");
    // Between the islands, around the smaller one and around the other.
    std::vector<double> sides;
    double last = 0;
    for (const auto &route : report->candidates) {
        require(route.distanceNauticalMiles >= last, "Alternatives are out of order");
        last = route.distanceNauticalMiles;
        OGRLineString way, across;
        for (auto p : route.waypoints)
            way.addPoint(p.longitude, p.latitude);
        across.addPoint(-.2, 0);
        across.addPoint(.2, 0);
        const std::unique_ptr<OGRGeometry> crossing(way.Intersection(&across));
        require(crossing && wkbFlatten(crossing->getGeometryType()) == wkbPoint, "An alternative turned back");
        sides.push_back(crossing->toPoint()->getX());
    }
    require(std::abs(sides[0]) < .005 && sides[1] > .02 && sides[1] < .03 && sides[2] < -.03 && sides[2] > -.04,
            "Alternatives follow the same water, or make a detour");
    // The other way is twice as long and costs double outside the fairway. That
    // is still within three times the distance.
    chart.features = {coverage("included", box), RouteBench::depth("water", box, 20, 30), RouteBench::survey("quality", box, 3),
                      feature("west", "LandArea", "LNDARE", rectangle(-.2, -.005, -.005, .005)),
                      feature("east", "LandArea", "LNDARE", rectangle(.005, -.005, .09, .005)),
                      feature("channel", "Fairway", "FAIRWY", rectangle(-.003, -.06, .003, .06))};
    bench.install(chart);
    bench.request.mode = chart_api::chart::RoutingMode::preferredChannels;
    bench.request.alternatives = 2;
    const auto channel = bench.calculate();
    require(channel->hasValidatedRoute() && channel->candidates.size() == 2 &&
                channel->candidates[1].distanceNauticalMiles > 2 * channel->preferred().distanceNauticalMiles &&
                channel->candidates[1].distanceNauticalMiles < 2.2 * channel->preferred().distanceNauticalMiles,
            "Lost an alternative because it is outside the fairway");
}

// An overview draws a bridge without its height. A larger scale chart has it.
void testOverviewBridge(const std::filesystem::path &path) {
    RouteBench bench(path);
    const auto box = rectangle(-.1, -.1, .1, .1);
    auto chart = RouteBench::noaa("US5TESTB", 12000), overview = RouteBench::noaa("US2TESTB", 675000);
    auto deck = feature("deck", "Bridge", "BRIDGE", rectangle(-.0015, -.0001, .0015, .0001));
    deck.sourceAttributes = {{"CATBRG", std::int64_t{1}}, {"VERCLR", 25.}, {"HORCLR", 330.}};
    chart.features = {coverage("included", box), RouteBench::depth("water", box, 9.1, 20), RouteBench::survey("quality", box, 3),
                      feature("west", "LandArea", "LNDARE", rectangle(-.1, -.002, -.0015, .002)),
                      feature("east", "LandArea", "LNDARE", rectangle(.0015, -.002, .1, .002)), deck};
    auto symbol = feature("symbol", "Bridge", "BRIDGE", rectangle(-.0015, -.0002, .0015, .0002));
    symbol.sourceAttributes = {{"CATBRG", std::int64_t{1}}};
    overview.features = {coverage("included", box), RouteBench::depth("water", box, 9.1, 20),
                         RouteBench::survey("quality", box, 3), symbol};
    bench.install(chart);
    bench.install(overview);
    bench.request.start = {-.02, -.03};
    bench.request.destination = {.02, .03};
    const auto report = bench.calculate();
    require(report->hasValidatedRoute() && report->preferred().waypoints.size() > 2 &&
                report->preferred().crossings.size() == 1 && report->preferred().crossings.front().feature.sourceId == "deck",
            "A bridge symbol without a height closed a measured span");
    // Nothing replaces it once the detailed chart has no height either.
    chart.features.back().sourceAttributes = {{"CATBRG", std::int64_t{1}}};
    bench.install(chart);
    require(!bench.calculate()->hasValidatedRoute(), "Passed a bridge of unknown height");
}

// Land with a gap far from the direct line, along a very detailed shore.
void testLongDetour(const std::filesystem::path &path) {
    RouteBench bench(path);
    const auto box = rectangle(-.5, -.7, .5, .7);
    auto chart = RouteBench::noaa("US4TESTB", 45000);
    OGRLinearRing shore;
    // About 80 km of coast with a small cove every 200 m, closed to the north.
    constexpr int coves = 400;
    for (int i = 0; i <= coves; ++i)
        shore.addPoint(-.02 - (i % 2) * .0008, .6 - .9 * i / coves);
    for (int i = coves; i >= 0; --i)
        shore.addPoint(.02 + (i % 2) * .0008, .6 - .9 * i / coves);
    shore.closeRings();
    OGRPolygon peninsula;
    peninsula.addRing(&shore);
    chart.features = {coverage("included", box), RouteBench::depth("water", box, 9.1, 20),
                      RouteBench::survey("quality", box, 3), feature("peninsula", "LandArea", "LNDARE", peninsula),
                      feature("isthmus", "LandArea", "LNDARE", rectangle(-.01, .5, .01, .7))};
    bench.install(chart);
    bench.request.start = {.1, -.15};
    bench.request.destination = {.1, .15};
    const auto report = bench.calculate();
    require(report->hasValidatedRoute(), "No passage around a peninsula");
    const auto &route = report->preferred();
    const auto south = std::ranges::min(route.waypoints, {}, &chart_api::chart::GeoPosition::latitude);
    require(south.latitude < -.3 && south.latitude > -.32 && route.waypoints.size() == 4 &&
                report->statistics.validationPasses == 1 &&
                route.distanceNauticalMiles > 50 && route.distanceNauticalMiles < 57,
            "Poor passage around a peninsula");
    // Soundings of an overview stay in force, and their survey is less exact
    // than the vessel allows. The next proposal already has to avoid them.
    auto overview = RouteBench::noaa("US3TESTB", 180000);
    OGRMultiPoint row;
    for (int i = 0; i < 200; ++i) {
        const OGRPoint point(0, -.3 - 2 * i * metre, 15);
        row.addGeometry(&point);
    }
    auto vague = RouteBench::survey("vague", box, 3);
    vague.sourceAttributes.push_back({"POSACC", 1.});
    overview.features = {coverage("included", box), RouteBench::depth("water", box, 9.1, 20), vague,
                         feature("soundings", "Sounding", "SOUNDG", row)};
    bench.install(overview);
    const auto around = bench.calculate();
    require(around->hasValidatedRoute() && around->statistics.validationPasses <= 2 &&
                std::ranges::min(around->preferred().waypoints, {}, &chart_api::chart::GeoPosition::latitude).latitude <
                    -.3 - 398 * metre,
            "Proposed a passage over soundings with an uncertain position");
    overview.features.pop_back();
    bench.install(overview);
    // The same with a required stop, and with a request for alternatives.
    bench.request.via = {{-.2, .05}};
    const auto stop = bench.calculate();
    require(stop->hasValidatedRoute() && stop->preferred().via == bench.request.via &&
                std::ranges::count(stop->preferred().waypoints, bench.request.via.front()) == 1,
            "No passage around a peninsula with a stop");
    bench.request.via.clear();
    bench.request.alternatives = 3;
    require(bench.calculate()->hasValidatedRoute(), "Asking for alternatives lost the only passage found");
    bench.request.alternatives = 1;
    // A wall right across leaves no passage. That takes no longer.
    chart.features.push_back(feature("wall", "LandArea", "LNDARE", rectangle(-.01, -.7, .01, 0)));
    bench.install(chart);
    const auto walled = bench.calculate();
    require(!walled->hasValidatedRoute() && walled->status == chart_api::chart::RouteStatus::searchLimitReached &&
                walled->issues.size() > 1 && walled->issues.front().reason.starts_with("No way around found") &&
                !walled->issues.front().feature && walled->nearbyWater.empty(),
            "Passage through land, or a failed search that only names the direct line");
}
// A long coast with many inlets that end just before the other side. Only a
// crooked strait farther away leads through, and every map is too coarse for it.
void testDistantStrait(const std::filesystem::path &path) {
    RouteBench bench(path);
    const auto box = rectangle(-.4, -.6, .4, .6);
    const auto cut = [](std::unique_ptr<OGRGeometry> &land, double west, double south, double east, double north) {
        const auto water = rectangle(west, south, east, north);
        land.reset(land->Difference(&water));
    };
    std::unique_ptr<OGRGeometry> coast(rectangle(-.01, -.4, .01, .4).clone());
    for (int i = -9; i <= 9; ++i)
        cut(coast, i % 2 ? -.01 : -.0096, .02 * i, i % 2 ? .0096 : .01, .02 * i + 100 * metre);
    auto chart = RouteBench::noaa("US4TESTB", 45000);
    const auto install = [&](const OGRGeometry &land) {
        chart.features = {coverage("included", box), RouteBench::depth("water", box, 9.1, 20),
                          RouteBench::survey("quality", box, 3), feature("coast", "LandArea", "LNDARE", land)};
        bench.install(chart);
    };
    install(*coast);
    const auto check = [&](double least, double most, const std::string &reason) {
        for (const double from : {-.2, .2}) {
            bench.request.start = {0, from};
            bench.request.destination = {0, -from};
            const auto report = bench.calculate();
            require(report->hasValidatedRoute(), "No passage: " + reason);
            const double distance = report->preferred().distanceNauticalMiles;
            require(distance > least && distance < most && report->statistics.validationPasses == 1,
                    reason + ": " + std::to_string(distance) + " NM after " +
                        std::to_string(report->statistics.validationPasses) + " checks");
        }
    };
    check(53, 55, "Around the end of a closed coast");
    cut(coast, -.01, .23, .002, .23 + 100 * metre);
    cut(coast, .002 - 100 * metre, .23, .002, .236);
    cut(coast, .002 - 100 * metre, .236 - 100 * metre, .01, .236);
    install(*coast);
    check(36, 38, "Missed a strait");
}
// Dams a few metres wide part a canal from the lakes on both sides of it.
void testCanalBetweenLakes(const std::filesystem::path &path) {
    RouteBench bench(path);
    const auto box = rectangle(-.5, -.4, .5, .4);
    std::unique_ptr<OGRGeometry> land(rectangle(-.03, -.3, .03, .3).clone());
    const double side = 35 * metre, dam = 12 * metre;
    for (const auto &water : {rectangle(-.03, -side, .03, side), rectangle(-.028, side + dam, .028, .01),
                              rectangle(-.028, -.01, .028, -side - dam)})
        land.reset(land->Difference(&water));
    auto chart = RouteBench::noaa("US5TESTB", 12000);
    chart.features = {coverage("included", box), RouteBench::depth("water", box, 9.1, 20),
                      RouteBench::survey("quality", box, 3), feature("land", "LandArea", "LNDARE", *land)};
    bench.install(chart);
    for (const double from : {-.35, .35}) {
        bench.request.start = {.05, from};
        bench.request.destination = {.05, -from};
        const auto report = bench.calculate();
        require(report->hasValidatedRoute() && report->preferred().distanceNauticalMiles < 43,
                "Missed a canal between two lakes" +
                    (report->hasValidatedRoute() ? ": " + std::to_string(report->preferred().distanceNauticalMiles) : ""));
    }
}

// A canal looks like a way through until the search has followed it far inside.
void testClosedCanal(const std::filesystem::path &path) {
    RouteBench bench(path);
    const auto box = rectangle(-.5, -.4, .5, .4);
    const double side = 25 * metre;
    // On different rows of the map, so that some have no middle in the water.
    for (const double middle : {0., 25 * metre, 50 * metre}) {
        std::unique_ptr<OGRGeometry> land(rectangle(-.03, -.3, .03, .3).clone());
        for (const auto &water : {rectangle(-.03, middle - side, .0099, middle + side),
                                  rectangle(.01, middle - side, .03, middle + side)})
            land.reset(land->Difference(&water));
        auto chart = RouteBench::noaa("US5TESTB", 12000);
        chart.features = {coverage("included", box), RouteBench::depth("water", box, 9.1, 20),
                          RouteBench::survey("quality", box, 3), feature("land", "LandArea", "LNDARE", *land)};
        bench.install(chart);
        for (const double from : {-.2, .2}) {
            bench.request.start = {.05, from};
            bench.request.destination = {.05, -from};
            const auto report = bench.calculate();
            require(report->hasValidatedRoute() && report->preferred().distanceNauticalMiles < 41 &&
                        report->statistics.searchExpansions < 2'000'000,
                    "Searched a closed canal again and again");
        }
    }
}

// Chart edges can run across the 180 degree meridian in raw coordinates.
void testDateLineDetour(const std::filesystem::path &path) {
    RouteBench bench(path);
    const auto box = rectangle(179.85, -.1, -179.85, .1);
    auto chart = RouteBench::noaa("US5TESTB", 12000);
    chart.features = {coverage("included", box), RouteBench::depth("water", box, 9.1, 20),
                      RouteBench::survey("quality", box, 3),
                      feature("island", "LandArea", "LNDARE", rectangle(179.999, -.002, -179.999, .002))};
    bench.install(chart);
    for (double east : {-1., 1.}) {
        bench.request.start = {0, east * 179.95};
        bench.request.destination = {0, -east * 179.95};
        const auto report = bench.calculate();
        require(report->hasValidatedRoute() && report->preferred().distanceNauticalMiles < 6.1 &&
                    report->preferred().waypoints.size() > 2,
                "No way around an island on the date line");
    }
    // Land across the date line, seen from a place far from it.
    const auto sea = rectangle(178.4, -.1, 178.6, .1);
    chart.features = {coverage("included", sea), RouteBench::depth("water", sea, 9.1, 20),
                      RouteBench::survey("quality", sea, 3),
                      feature("land", "LandArea", "LNDARE", rectangle(178, -.002, -178, .002))};
    bench.install(chart);
    bench.request.start = {-.05, 178.5};
    bench.request.destination = {.05, 178.5};
    require(bench.validate()->status == chart_api::chart::RouteStatus::prohibitedPassage,
            "Missed land that continues across the date line");
}

// Two parts of an area that overlap look like a hole between them.
void testOverlappingLand(const std::filesystem::path &path) {
    RouteBench bench(path);
    const auto box = rectangle(-.04, -.04, .04, .04);
    OGRMultiPolygon land;
    for (const double size : {.02, .03}) {
        const auto part = rectangle(-size, -size, size, size);
        land.addGeometry(&part);
    }
    auto chart = RouteBench::noaa("US5TESTB", 12000);
    chart.features = {coverage("included", box), RouteBench::depth("water", box, 9.1, 20),
                      RouteBench::survey("quality", box, 3), feature("land", "LandArea", "LNDARE", land)};
    bench.install(chart);
    bench.request.start = {0, -.005};
    bench.request.destination = {0, .005};
    require(!bench.validate()->hasValidatedRoute() && !bench.calculate()->hasValidatedRoute(),
            "A route led across land with overlapping parts");
}

// A wide corridor needs larger cells than a short trip.
void testWideCorridor(const std::filesystem::path &path) {
    RouteBench bench(path);
    const auto box = rectangle(-.12, -.06, .12, .06);
    auto chart = RouteBench::noaa("US5TESTB", 12000);
    chart.features = {coverage("included", box), RouteBench::depth("water", box, 9.1, 20),
                      RouteBench::survey("quality", box, 3),
                      feature("island", "LandArea", "LNDARE", rectangle(-.004, -.004, .004, .004)),
                      feature("islet", "LandArea", "LNDARE", rectangle(-.0705, .002, -.0695, .003))};
    bench.install(chart);
    bench.request.start = {0, -.07};
    bench.request.destination = {0, .07};
    for (const double limit : {150., 200., 400.}) {
        bench.request.vessel.crossTrackLimitMeters = limit;
        // The islet is just beyond the corridor.
        bench.request.start.latitude = .002 - (limit + 15) / 110'574;
        const auto report = bench.calculate();
        require(report->hasValidatedRoute() && report->preferred().distanceNauticalMiles < 8.7,
                "No way around an island with a corridor of " + std::to_string(int(limit)) + " m to each side");
    }
}

// No maps reach the poles. The direct way is left.
void testPolarPassage(const std::filesystem::path &path) {
    RouteBench bench(path);
    const auto box = rectangle(9, 86.9, 11, 87.1);
    auto chart = RouteBench::noaa("US5TESTB", 12000);
    chart.features = {coverage("included", box), RouteBench::depth("water", box, 9.1, 20),
                      RouteBench::survey("quality", box, 3)};
    bench.install(chart);
    bench.request.start = {87, 9.9};
    bench.request.destination = {87, 10.1};
    bench.request.alternatives = 3;
    const auto report = bench.calculate();
    require(report->hasValidatedRoute() && report->candidates.size() == 1, "No direct passage near the pole");
    chart.features.push_back(feature("rock", "LandArea", "LNDARE", rectangle(9.99, 86.999, 10.01, 87.001)));
    bench.install(chart);
    require(!bench.calculate()->hasValidatedRoute(), "A passage near the pole crosses a rock");
}

// Features that a failed scan has not delivered are not known.
void testInterruptedOutlines(const std::filesystem::path &path) {
    using namespace chart_api::chart;
    RouteBench bench(path);
    const auto box = rectangle(-.04, -.04, .04, .04);
    auto chart = RouteBench::noaa("US5TESTB", 12000);
    chart.features = {coverage("included", box), RouteBench::depth("water", box, 9.1, 20)};
    bench.install(chart);
    auto outlines = routing::Outlines::open(bench.engine->queries(), RoutingDataPolicy::allAvailable).value();
    const GeoBounds all{-.05, -.05, .05, .05};
    require(!outlines.visit(all, [](const Feature &) { throw std::runtime_error("Interrupted"); }, {}),
            "An interrupted scan succeeded");
    std::atomic<int> found = 0;
    require(outlines.visit(all, [&](const Feature &) { ++found; }, {}) && found > 0,
            "A scan after an interrupted one lost its features");
}

// A round island with thousands of corners.
void testDetailedShore(const std::filesystem::path &path) {
    RouteBench bench(path);
    const auto box = rectangle(-.03, -.03, .03, .03);
    OGRLinearRing shore;
    for (int i = 0; i <= 4000; ++i) {
        const double angle = i % 4000 * std::numbers::pi / 2000, radius = .004 + .0001 * (i % 2);
        shore.addPoint(radius * std::cos(angle), radius * std::sin(angle));
    }
    OGRPolygon island;
    island.addRing(&shore);
    auto chart = RouteBench::noaa("US5TESTB", 12000);
    chart.features = {coverage("included", box), RouteBench::depth("water", box, 9.1, 20),
                      RouteBench::survey("quality", box, 3), feature("island", "LandArea", "LNDARE", island)};
    bench.install(chart);
    bench.request.start = {0, -.015};
    bench.request.destination = {0, .015};
    const auto around = bench.calculate();
    require(around->hasValidatedRoute() && around->statistics.visibilityTests > 10, "No way around a detailed shore");
    bench.request.edgeBudget = 5;
    const auto bounded = bench.calculate();
    require(!bounded->hasValidatedRoute() && bounded->status == chart_api::chart::RouteStatus::searchLimitReached,
            "The search of a detailed shore ignored its budget");
}

void testRecommendedTrack(const std::filesystem::path &path) {
    RouteBench bench(path);
    auto chart = RouteBench::noaa("US5TESTB", 12000);
    const auto box = rectangle(-.04, -.04, .04, .04);
    const auto bank = rectangle(-.001, -.001, .001, .001);
    auto water = box;
    water.addRing(bank.getExteriorRing());
    chart.features = {coverage("included", box), RouteBench::depth("river", water, 9.1, 20),
                      feature("bank", "LandArea", "LNDARE", bank), RouteBench::survey("quality", box, 3)};
    // The two recommended tracks meet exactly. They are encoded in
    // opposite directions and the requested endpoints are interior.
    for (const int sign : {-1, 1}) {
        OGRLineString line;
        line.addPoint(sign * .012, -.001);
        line.addPoint(sign * .004, .003);
        line.addPoint(0, .003);
        auto track = feature(sign < 0 ? "west" : "east", "RecommendedTrack", "RECTRC", line);
        track.sourceAttributes = {{"INFORM", std::string("Follow channel marks")}};
        chart.features.push_back(track);
    }
    bench.install(chart);
    bench.request.start = {0, -.01};
    bench.request.destination = {0, .01};
    for (int i = 0; i < 2; ++i) {
        const auto result = bench.calculate();
        require(result->hasValidatedRoute() && result->preferred().waypoints.size() == 5 &&
                    result->preferred().waypoints[2] == chart_api::chart::GeoPosition{.003, 0} &&
                    result->preferred().waypoints.front() == bench.request.start &&
                    result->preferred().waypoints.back() == bench.request.destination &&
                    writeRouteGpx(result->preferred()).find("Follow channel marks") != std::string::npos,
                "Missed the charted track or its caution");
        std::swap(bench.request.start, bench.request.destination);
    }
    // Both ends between the same two vertices of a track.
    bench.request.start = {0, -.0105};
    bench.request.destination = {.0005, -.0095};
    bench.request.mode = chart_api::chart::RoutingMode::preferredChannels;
    const auto within = bench.calculate();
    require(within->hasValidatedRoute() && within->preferred().distanceNauticalMiles < .08,
            "A charted track led back to its vertex");
    bench.request.mode = chart_api::chart::RoutingMode::balanced;
    bench.request.start = {0, -.01};
    bench.request.destination = {0, .01};
    // The recommended line cannot approve an otherwise blocked passage.
    chart.features.push_back(feature("closed", "LandArea", "LNDARE", rectangle(-.001, -.04, .001, .04)));
    bench.install(chart);
    require(!bench.calculate()->hasValidatedRoute(), "A charted track cut through land");
}

// A berth is often in water that a chart does not vouch for.
void testNearbyWater(const std::filesystem::path &path) {
    RouteBench bench(path);
    const auto box = rectangle(-.04, -.04, .04, .04);
    auto chart = RouteBench::noaa("US5TESTB", 12000);
    // The basin is closer than the river, but there is no way out of it.
    const auto shoal = rectangle(-.012, -.002, -.008, .002), basin = rectangle(-.0114, -.0002, -.0110, .0002);
    auto river = box, flats = shoal;
    river.addRing(shoal.getExteriorRing());
    flats.addRing(basin.getExteriorRing());
    chart.features = {coverage("included", box), RouteBench::depth("river", river, 9.1, 20),
                      RouteBench::depth("flats", flats, 0, 2), RouteBench::depth("basin", basin, 9.1, 20),
                      RouteBench::survey("quality", box, 3)};
    bench.install(chart);
    bench.request.start = {0, -.0109};
    bench.request.destination = {0, .01};
    const auto closed = bench.calculate();
    require(!closed->hasValidatedRoute() && closed->nearbyWater.size() == 1 && closed->nearbyWater.front().point == 0 &&
                closed->issues.front().reason.starts_with("Departure: ") &&
                closed->nearbyWater.front().distanceMeters > 120 && closed->nearbyWater.front().distanceMeters < 200,
            "No usable water offered near a berth");
    bench.request.start = closed->nearbyWater.front().position;
    require(bench.calculate()->hasValidatedRoute(), "Offered water that a route cannot use");
    // The point itself is in the river. Its safety margin extends over
    // the flats. A trip longer than 100 NM must still check the two caps
    // before searching or attempting a very long direct validation.
    bench.request.start = {0, -.00795};
    bench.request.destination = {0, 2};
    bench.request.vessel.crossTrackLimitMeters = 10;
    const auto distant = bench.calculate();
    require(!distant->hasValidatedRoute() && !distant->issues.empty() &&
            distant->issues.front().reason.starts_with("Departure: ") &&
            distant->issues.front().featureDistanceMeters.value_or(0) > 5 &&
            distant->issues.front().featureDistanceMeters.value_or(99) < 6 &&
            distant->issues.front().endpointRadiusMeters.value_or(0) > 10 &&
            distant->statistics.regions == 0, "Long trip lost the shoal beside the departure");
    // Both ends, and a position without any water around.
    bench.request.start = {0, -.0095};
    bench.request.destination = {1, 1};
    const auto both = bench.calculate();
    require(both->nearbyWater.size() == 1 &&
                std::ranges::any_of(both->issues, [](const auto &i) { return i.reason.starts_with("Destination: "); }),
            "Second closed position left out");
}

// Synthetic waterway, not chart data. A narrow winding river turns
// around the Battery well beyond the southernmost endpoint. The straight
// corridor and all of its forward-only portal chains miss this bend.
ChartDataset hudsonBend() {
    auto cell = coarseCell();
    cell.features = {coverage("coverage", rectangle(-74.1,40.65,-73.6,41.25))};
    OGRLineString channel;
    for (auto point : std::initializer_list<GeoPoint>{
        {-73.95,41.19}, {-73.9,41.14}, {-73.89,41.04}, {-73.94,40.86},
        {-74.01,40.75}, {-74.02,40.7}, {-74.005,40.699}, {-73.98,40.71},
        {-73.96,40.75}, {-73.93,40.78}, {-73.89,40.8}, {-73.79,40.805},
        {-73.76,40.85}, {-73.65,40.94}})
        channel.addPoint(point.longitude, point.latitude);
    std::unique_ptr<OGRGeometry> depth(channel.Buffer(.003, 12));
    auto river = feature("river","DepthArea","DEPARE",*depth);
    river.sourceAttributes = {{"DRVAL1",5.0},{"DRVAL2",10.0}};
    cell.features.push_back(std::move(river));
    // A low span closes the shorter branch for this vessel.
    auto shortcut = feature("shortcut","DepthArea","DEPARE",rectangle(-73.942,40.778,-73.928,40.862));
    shortcut.sourceAttributes = {{"DRVAL1",5.0},{"DRVAL2",10.0}};
    cell.features.push_back(std::move(shortcut));
    OGRLineString span;
    span.addPoint(-73.945,40.82);
    span.addPoint(-73.925,40.82);
    auto bridge = feature("low","SpanFixed","SpanFixed",span);
    bridge.sourceAttributes = {{"verticalClearanceFixed.verticalClearanceValue",1.},
                               {"horizontalClearanceFixed.horizontalClearanceValue",2000.}};
    cell.features.push_back(std::move(bridge));
    return cell;
}

void testRouting(const std::filesystem::path& path) {
    namespace api = chart_api::chart;
    using enum api::RouteStatus;
    FeatureStore writer(path);
    auto cell = coarseCell();
    cell.features.clear();
    const auto box = rectangle(-0.03, -0.03, 0.03, 0.03);
    cell.features.push_back(coverage("coverage", box));
    auto water = feature("water", "DepthArea", "DEPARE", box);
    water.sourceAttributes = {{"DRVAL1", 3.0}, {"DRVAL2", 10.0}};
    cell.features.push_back(water);
    writer.replace("local", "test.000", "one", cell);
    api::EngineOptions options;
    options.storage.featureDatabase = path;
    options.storage.cacheDirectory = path.parent_path()/"cache";
    options.storage.navigationDatabase = path.parent_path()/"navigation.sqlite";
    options.network.offline = true;
    auto engine = api::Engine::create(options).value();
    engine->start().value();
    api::RoutingProfile profile{.lengthMeters=10,.beamMeters=3,.draftMeters=2,.airDraftMeters=14,
                                .minimumUnderKeelClearanceMeters=0.5};
    std::vector<api::GeoPosition> points{{0,-.01},{0,.01}};
    auto validate = [&](api::RouteStatus expected) {
        auto result = engine->routing().validate(points,profile).waitForResult();
        if (!result) throw std::runtime_error(result.error().message);
        auto& report = *result.value();
        if (report.status != expected) {
            for (auto& issue : report.issues) std::cerr << issue.reason << '\n';
            throw std::runtime_error("Unexpected routing status "+std::to_string(int(report.status)));
        }
        require(report.hasValidatedRoute() == (expected == validatedCandidate), "Invalid route acceptance");
        engine->processEvents();
        return result.value();
    };
    engine->routing().prepare({-.01,-.01,.01,.01}).value().wait().value();
    require(std::filesystem::exists(options.storage.cacheDirectory/"routing.sqlite"),"Missing routing cache");
    auto direct = validate(validatedCandidate);
    require(!engine->routing().needsRevalidation(direct->preferred()),"Unchanged evidence marked stale");
    engine->routing().saveSession("active",direct->preferred(),0).value();
    auto history=engine->routing().loadPlan("active").value();
    require(history.size()==1 && history.front().activeLeg==0 && history.front().points==points &&
        history.front().sources.front().fingerprint=="one" && history.front().minimumUnderKeelClearanceMeters==1,
        "Lost saved passage evidence");
    auto inspected=engine->routing().inspectSegment(direct->preferred().id,0).value();
    require(inspected.minimumChartedDepthMeters==3 && inspected.sources.size()==1,"Missing segment evidence");
    require(engine->routing().recalculate(direct->preferred(),{0,-.005}).waitForResult().value()->hasValidatedRoute(),
            "Local recalculation failed");
    auto incomplete=engine->routing().calculate({0,-.04},points.back(),profile);
    auto rejection=incomplete.waitForResult().value();
    require(!rejection->hasValidatedRoute() && !engine->routing().explainFailure(incomplete.handle().value().id()).value().empty(),
            "Missing endpoint failure");
    engine->routing().saveProfile("test",profile).value();
    require(engine->routing().profile("test").value().draftMeters==2,"Profile round trip failed");
    {
        auto &routing = engine->routing();
        auto yacht = profile;
        yacht.name = "yacht";
        yacht.minimumLateralClearanceMeters = 1;
        yacht.crossTrackLimitMeters = 5;
        yacht.preferredMode = api::RoutingMode::shortestDistance;
        routing.setActiveProfile(yacht).value();
        auto saved = routing.activeProfile().value();
        auto other = api::Engine::create(options).value();
        other->start().value();
        require(saved.crossTrackLimitMeters==5 && other->routing().activeProfile().value()==saved, "Active vessel not restored");
        other->shutdown();
        auto plan = routing.calculate(points.front(),points.back()).waitForResult().value();
        require(plan->hasValidatedRoute() && plan->preferred().vessel == saved &&
                plan->preferred().intent.mode == yacht.preferredMode, "Active profile not applied");
        auto explicitZero = profile;
        explicitZero.minimumUnderKeelClearanceMeters = 0;
        auto explicitPlan = routing.calculate(points.front(),points.back(),explicitZero).waitForResult().value();
        require(explicitPlan->preferred().vessel == explicitZero, "Explicit zero overridden");
        auto imported = routing.validatePassage(api::readRouteGpx(api::writeRouteGpx(plan->preferred())).value(),{})
                            .waitForResult().value();
        require(imported->preferred().vessel == saved, "GPX verification lost profile");
        auto namedPlan=routing.calculate(points.front(), points.back(), routing.profile("yacht").value())
                            .waitForResult().value();
        yacht.minimumUnderKeelClearanceMeters = 1.5;
        routing.saveProfile("yacht",yacht).value();
        auto edited = routing.activeProfile().value();
        require(edited.profileId==saved.profileId && edited.revision>saved.revision &&
                routing.validity(plan->preferred())==api::RouteValidity::profileChanged,"Stale profile accepted");
        require(!routing.calculate(points.front(),points.back()).waitForResult().value()->hasValidatedRoute(),
                "Edited UKC ignored");
        require(!routing.recalculate(namedPlan->preferred(),points.front()).waitForResult(),
                "Recalculation reused a superseded named profile");
        routing.deleteProfile("yacht").value();
        require(!routing.activeProfile(), "Deleted profile active");
        routing.setActiveProfile("test").value();
        routing.clearActiveProfile().value();
        require(!routing.activeProfile(), "Active selection not cleared");
        api::RoutingRequest trip;
        trip.start=points.front();
        trip.destination=points.back();
        trip.via={{.001,-.003},{.001,.003}};
        trip.vessel=profile;
        trip.mode=api::RoutingMode::fewestTurns;
        trip.dataPolicy=api::RoutingDataPolicy::localCacheOnly;
        auto viaPlan=routing.calculate(trip).waitForResult().value();
        auto checked=routing.revalidate(viaPlan->preferred(),api::UtcTime{}).waitForResult().value();
        require(checked->preferred().via==trip.via,"Revalidation dropped mandatory stops");
        auto remaining=routing.validateRemaining(checked->preferred(),1,{.001,0},api::UtcTime{}).waitForResult().value();
        require(remaining->preferred().via==std::vector{trip.via.back()},"Lost remaining stop");
        auto tidal=profile;
        tidal.requireTides=true;
        require(!routing.reachableArea(points.front(),tidal).waitForResult(),"Reachability bypassed tide requirement");
        auto again=routing.recalculate(checked->preferred(),{.001,0},1,api::UtcTime{}).waitForResult().value();
        require(again->preferred().via==std::vector{trip.via.back()} &&
                again->preferred().intent.mode==trip.mode && again->preferred().dataPolicy==trip.dataPolicy,
                "Lost recalculation intent");
    }
    engine->routing().saveRoute("passage",direct->preferred()).value();
    require(engine->routing().loadRoute("passage").value()==points,"Stored route changed coordinates");
    auto precise=direct->preferred();
    precise.waypoints.back().longitude=.0100000000004;
    require(api::readRouteGpx(api::writeRouteGpx(precise)).value()==precise.waypoints,"Lost GPX precision");
    require(api::readGpx(api::writeRouteGpx(precise)).value().routeDescription.empty(),
            "Ordinary GPX acquired unrelated passage notes");
    require(direct->preferred().minimumUnderKeelClearanceMeters == 1, "Wrong minimum UKC");
    require(api::readRouteGpx(api::writeRouteGpx(direct->preferred())).value() == points, "GPX round trip");
    require(!api::readRouteGpx("<gpx><rte/></gpx>"), "Empty GPX accepted");
    api::RoutingRequest probe;
    probe.start=points.front();
    probe.destination=points.back();
    probe.vessel=profile;
    probe.vessel.cruisingSpeedKnots=6;
    auto estimate=engine->routing().estimate(probe).value();
    require(estimate.directNauticalMiles>1.2 && estimate.stillWaterDuration->count()>720,"Wrong route estimate");
    auto coverageTask=engine->routing().coverage(probe).value();
    coverageTask.operation.wait().value();
    auto survey=coverageTask.result().value();
    require(survey->coverage==api::Coverage::covered && survey->continuousChartedDepth,"Missing corridor coverage");
    probe.destination={0,.04};
    auto required=engine->routing().requiredData(probe).value();
    required.operation.wait().value();
    auto needs=required.result().value();
    require(!needs->continuousChartedDepth && !needs->issues.empty(),"Ignored missing depth coverage");
    auto reach=engine->routing().reachableArea(points.front(),profile,.1,4).waitForResult().value();
    require(reach->candidates.size()==4 && reach->hasValidatedRoute(),"Missing radial passages");
    engine->routing().saveWaypoint("berth",points.front()).value();
    require(engine->routing().waypoint("berth").value()==points.front(),"Waypoint changed");
    require(engine->routing().profiles().value()==std::vector<std::string>{"test"},"Profile list");
    api::RouteEditor editor;
    editor.replace(points).value();
    editor.insert(1,{0.,0.}).value();
    auto tail=editor.split(1).value();
    require(tail.size()==2 && editor.points().size()==2,"Split lost endpoint");
    editor.join(tail).value();
    editor.reverse().value();
    require(editor.points().front()==points.back() && editor.undo() && editor.redo() && editor.undo(),"Edit history");
    editor.erase(1).value();
    require(editor.points()==points && !editor.redo() && !editor.insert(3,{0.,0.}),"Invalid edit allowed");
    {
        auto& store=engine->routing();
        api::RouteDraft draft{"Göta & <A>", {{points.front(),1,"港","anchor","berth"},
            {{0,0},2,"bend",{}, {},15,true}, {points.back(),3,"End"}}};
        editor.apply(draft).value();
        editor.move(1,{0,.001}).value();
        require(!editor.draft().points[1].generated && editor.undo() && editor.draft()==draft,"Pin/undo metadata");
        auto remainder=editor.splitDraft(1).value();
        editor.append(remainder).value();
        require(editor.draft()==draft,"Split lost metadata");
        auto version=store.saveDraft(draft).value();
        require(!store.saveDraft(draft) && store.draft(draft.name).value().draft==draft,"Draft collision or data loss");
        auto copyVersion=store.duplicateDraft(draft.name,"Copy",version).value();
        auto renamed=store.renameDraft("Copy","Another",copyVersion).value();
        auto opened=store.draft("Another").value();
        require(opened.revision==renamed && opened.draft.points==draft.points,"Rename lost keys");
        auto newer=opened.draft;
        newer.points.front().name="newer";
        auto updatedVersion=store.saveDraft(newer,renamed).value();
        require(!store.saveDraft(opened.draft,renamed) && !store.deleteDraft("Another",renamed) &&
                !store.renameDraft("Another","Old",renamed) &&
                store.draft("Another").value().draft==newer,"Stale editor changed newer draft");
        store.deleteDraft("Another",updatedVersion).value();
        auto replacement=store.saveDraft(opened.draft).value();
        require(!store.deleteDraft("Another",updatedVersion),"Replacement reused a deleted revision");
        store.deleteDraft("Another",replacement).value();
        require(!store.draft("Another") && store.drafts().value().size()==1,"Draft deletion");
        store.saveDraft({"Empty",{}}).value();
        require(store.draft("Empty").value().draft.points.empty(),"Empty draft lost");
        store.saveMark(draft.points.front()).value();
        store.saveWaypoint("港", points.back()).value();
        auto marks = store.marks().value();
        auto updated = std::ranges::find(marks, "港", &api::RoutePoint::name);
        require(updated != marks.end() && updated->position == points.back() && updated->symbol == "anchor" &&
                store.draft(draft.name).value().draft == draft, "Coordinate-only update lost mark style or changed a draft");
        auto gpx=api::readGpx(api::writeGpx({draft,store.marks().value()})).value();
        require(gpx.marks.size()==2 && gpx.route.name==draft.name && gpx.route.points[0].name=="港" &&
            !gpx.route.points[1].generated,"GPX names, standalone marks or fresh pins");
        auto empty=api::readGpx(api::writeGpx({{"Empty",{}},{}})).value();
        require(empty.route.name=="Empty" && empty.route.points.empty(),"GPX lost named empty draft");
        auto mixed=std::string("<gpx><wpt lat='99' lon='0'/><rte><rtept lat='1' lon='0'><name>")+
            std::string(257,'a')+"</name></rtept><rtept lat='1' lon='2'/></rte></gpx>";
        require(api::readRouteGpx(mixed).value().size()==2 && !api::readGpx(mixed),
                "Standalone mark or display metadata blocked geometry-only GPX");
        auto many=api::GpxDocument{};
        many.marks.resize(2049, draft.points.front());
        auto bytes=api::writeGpx(many);
        require(bytes.find("<rte>")==std::string::npos && api::readGpx(bytes).value().marks.size()==2049,
                "Route point limit applied to mark library");
        std::vector<api::RoutePoint> imported={{{1,2},0,"Buoy","port"},{{2,3},0,"Buoy"},{{1,4}}};
        store.importMarks(imported).value();
        auto persisted=store.marks().value();
        auto buoy=std::ranges::find(persisted,"Buoy",&api::RoutePoint::name);
        require(persisted.size()==marks.size()+3 && buoy!=persisted.end() && buoy->symbol=="port",
                "Imported marks disappeared or collided");
        imported.back().position.latitude=120;
        require(!store.importMarks(imported) && store.marks().value()==persisted, "Partial GPX import");
        auto destination=path.parent_path()/"draft.gpx";
        api::exportGpx(destination,gpx).value();
        require(!api::exportGpx(destination,empty) &&
                std::filesystem::file_size(destination)==api::writeGpx(gpx).size(),"GPX export replaced a file");
        require(!api::exportGpx(path.parent_path()/"missing"/"draft.gpx",gpx),"Failed GPX write reported success");
    }
    engine->processEvents();
    OGRLineString deck;
    deck.addPoint(0,-.0002);
    deck.addPoint(0,.0002);
    {
        std::vector<GeoPoint> sections(1025,GeoPoint{0,0});
        require(fitsCorridorBudget(sections),"Maximum number of query sections refused");
        sections.back()={1,0};
        require(!fitsCorridorBudget(sections),"Multi-section long leg omitted from query budget");
        sections.push_back({0,0});
        require(!fitsCorridorBudget(sections),"Oversized maneuver accepted");
    }
    auto s57=feature("deck","Bridge","BRIDGE",deck);
    s57.sourceAttributes={{"VERCLR",16.},{"CATBRG",std::int64_t{1}},{"HORCLR",45.}};
    cell.features.push_back(s57);
    writer.replace("local","test.000","s57-span",cell);
    profile.minimumTurningRadiusMeters=25;
    auto straightSpan=validate(validatedCandidate);
    require(straightSpan->preferred().crossings.size()==1 &&
            straightSpan->preferred().corridorRadiusMeters<2, "Straight crossing charged for turning");
    profile.minimumTurningRadiusMeters=0;
    cell.features.back().sourceAttributes.back()={"HORCLR",20.};
    writer.replace("local","test.000","s57-unsited",cell);
    validate(insufficientWidth);
    {
        auto passage=probe;
        passage.destination=points.back();
        auto required=engine->routing().requiredData(passage).value();
        required.operation.wait().value();
        require(std::ranges::any_of(required.result().value()->issues, [](const auto &i){
            return i.status==api::RouteStatus::insufficientWidth;
        }), "Survey accepted a bridge without sufficient span geometry");
    }
    cell.features.back().sourceAttributes.pop_back();
    writer.replace("local","test.000","s57-unknown",cell);
    validate(insufficientEvidence);
    cell.features.pop_back();
    auto span=feature("span","SpanFixed","SpanFixed_Line",deck);
    span.sourceAttributes={{"verticalClearanceFixed.verticalClearanceValue",16.0},
                           {"horizontalClearanceFixed.horizontalClearanceValue",45.0}};
    cell.features.push_back(span);
    writer.replace("local","test.000","span",cell);
    require(engine->routing().needsRevalidation(direct->preferred()),"Chart replacement missed");
    auto fixed=validate(validatedCandidate);
    require(fixed->preferred().minimumOverheadClearanceMeters==2,"Wrong span height");
    auto crossing=probe;
    crossing.destination=points.back();
    crossing.accountForTides=true;
    crossing.departure=api::UtcTime{};
    auto &levels=crossing.conditions.emplace();
    levels.until=*crossing.departure+std::chrono::hours(1);
    levels.soundingDatum="MLLW";
    levels.minimumWaterLevelMeters=.1;
    levels.clearanceDatum="MHW";
    levels.maximumLevelAtCrossingsMeters=.5;
    auto under=engine->routing().calculate(crossing).waitForResult().value();
    require(under->hasValidatedRoute() && under->preferred().minimumOverheadClearanceMeters==1.5,
            "Tide did not reduce overhead clearance");
    levels.maximumLevelAtCrossingsMeters.reset();
    auto bypass=engine->routing().calculate(crossing).waitForResult().value();
    require(bypass->hasValidatedRoute() && bypass->preferred().crossings.empty() &&
            bypass->preferred().waypoints.size()>2,"Missing local bridge data blocked verified detour");
    auto future=crossing;
    future.departure=std::chrono::system_clock::now()+std::chrono::hours(24);
    future.conditions->from=*future.departure;
    future.conditions->until=*future.departure+std::chrono::hours(1);
    future.conditions->maximumLevelAtCrossingsMeters=.5;
    auto plan=engine->routing().calculate(future).waitForResult().value();
    require(plan->hasValidatedRoute() && engine->routing().needsRevalidation(plan->preferred()) &&
            !engine->routing().saveSession("early",plan->preferred(),0),"Premature environmental session");
    levels.maximumLevelAtCrossingsMeters=3.;
    auto around=engine->routing().calculate(crossing).waitForResult().value();
    require(around->hasValidatedRoute() && around->preferred().waypoints.size()>2 &&
            around->preferred().crossings.empty(),"High tide should require a detour");
    cell.features.push_back(feature("pier","PylonBridgeSupport","PYLONS",OGRPoint(0,0)));
    writer.replace("local","test.000","pier",cell);
    validate(prohibitedPassage);
    cell.features.pop_back();
    writer.replace("local","test.000","spanagain",cell);
    profile.airDraftMeters=17;
    validate(insufficientHeight);
    profile.airDraftMeters=14;
    cell.features.back().sourceAttributes={{"verticalClearanceFixed.verticalClearanceValue",16.0},
                                          {"horizontalClearanceFixed.horizontalClearanceValue",2.}};
    writer.replace("local","test.000","narrow",cell);
    validate(insufficientWidth);
    cell.features.back()=feature("opening","SpanOpening","SpanOpening",deck);
    cell.features.back().sourceAttributes={{"VERCOP",25.}};
    writer.replace("local","test.000","opening",cell);
    validate(insufficientEvidence);
    auto accessRequest=crossing;
    accessRequest.vessel.allowOpeningBridges=true;
    accessRequest.vessel.allowLocks=true;
    engine->routing().saveProfile("inland",accessRequest.vessel).value();
    auto inland=engine->routing().profile("inland").value();
    require(inland.allowOpeningBridges && inland.allowLocks,"Lost operating preferences");
    auto &schedule=*accessRequest.conditions;
    schedule.maximumLevelAtCrossingsMeters=.25;
    auto recheck=[&]{
        auto result=engine->routing().validatePassage(points,accessRequest).waitForResult().value();
        engine->processEvents();
        return result;
    };
    auto &permit=schedule.confirmedOpen.emplace_back();
    permit.feature=*validate(insufficientEvidence)->issues.front().feature;
    permit.availableWidthMeters=45.;
    require(!recheck()->hasValidatedRoute(),"Missing charted span width accepted");
    cell.features.back().sourceAttributes.push_back({"HORCLR",45.});
    writer.replace("local","test.000","operating",cell);
    require(!recheck()->hasValidatedRoute(),"Old span confirmation accepted");
    permit.feature=*validate(insufficientEvidence)->issues.front().feature;
    auto open=recheck();
    require(open->hasValidatedRoute() && open->preferred().crossings[0].openingRequired &&
        open->preferred().minimumOverheadClearanceMeters==10.75,"Confirmed open clearance");
    auto active=engine->routing().findDepartureWindows(accessRequest).waitForResult().value();
    require(active->hasValidatedRoute() && active->preferred().crossings.size()==1,"Missing open span window");
    cell.features.back()=feature("lock","LockBasin","LOKBSN",rectangle(-.0003,-.0002,.0003,.0002));
    writer.replace("local","test.000","lock",cell);
    permit.feature=*validate(conditional)->issues.front().feature;
    permit.minimumSillDepthMeters=2.75;
    permit.chamberLengthMeters=65.;
    permit.transitAllowance=std::chrono::minutes(10);
    auto lock=recheck();
    require(lock->hasValidatedRoute() && lock->preferred().locks.size()==1 &&
        *lock->preferred().duration==*open->preferred().duration+permit.transitAllowance &&
        lock->preferred().minimumUnderKeelClearanceMeters==.75,"Lock transit or sill clearance");
    for (auto mode : {api::RoutingMode::avoidLocks, api::RoutingMode::minimumWaitingTime}) {
        auto alternate=accessRequest;
        alternate.mode=mode;
        auto bypass=engine->routing().calculate(alternate).waitForResult().value();
        require(bypass->hasValidatedRoute() && bypass->preferred().locks.empty() &&
                bypass->preferred().waypoints.size()>2,"Available lock bypass not selected");
        engine->processEvents();
    }
    {
        // Only the middle 2.5% of this route needs to change to avoid the lock.
        auto longRoute=accessRequest;
        longRoute.mode=api::RoutingMode::avoidLocks;
        longRoute.start={0,-.024};
        longRoute.destination={0,.024};
        longRoute.via={{0,-.00055},{0,.00055}};
        auto bypass=engine->routing().calculate(longRoute).waitForResult().value();
        require(bypass->hasValidatedRoute() && bypass->preferred().locks.empty() &&
                bypass->preferred().waypoints.size()>4, "Overlap filter discarded short lock bypass");
        engine->processEvents();
    }
    permit.transitAllowance=std::chrono::hours(1);
    require(recheck()->status==missingEnvironmentalData,"Used expired lock confirmation");
    permit.minimumSillDepthMeters=1.9;
    require(recheck()->status==insufficientDepth,"Shallow lock accepted");
    cell.features.back()=feature("cable","CableOverhead","CBLOHD",deck);
    cell.features.back().sourceAttributes={{"VERCSA",12.}};
    writer.replace("local","test.000","cable",cell);
    validate(insufficientHeight);
    cell.features.pop_back();
    writer.replace("local","test.000","plain",cell);
    api::RoutingRequest timed;
    timed.start=points.front();
    timed.destination=points.back();
    timed.vessel=profile;
    timed.vessel.draftMeters=2.75;
    timed.vessel.cruisingSpeedKnots=5;
    timed.departure=api::UtcTime{};
    timed.accountForTides=true;
    auto calculate=[&]{
        auto result=engine->routing().calculate(timed).waitForResult().value();
        engine->processEvents();
        return result;
    };
    require(calculate()->status==missingEnvironmentalData,"Missing water levels accepted");
    api::PassageConditions conditions;
    conditions.until=api::UtcTime{}+std::chrono::hours(1);
    conditions.soundingDatum="MLLW";
    conditions.minimumWaterLevelMeters=.5;
    timed.conditions=conditions;
    auto low=conditions;
    low.minimumWaterLevelMeters=-.5;
    auto windows=engine->routing().findDepartureWindows(timed,{low,conditions}).waitForResult().value();
    require(windows->candidates.size()==1 && windows->preferred().departureWindow->earliest==timed.departure &&
        windows->preferred().departureWindow->latest==conditions.until-*windows->preferred().duration,"Incorrect passage window");
    {
        using enum api::RouteValidity;
        using namespace std::chrono;
        auto &routing=engine->routing();
        auto &r=windows->preferred();
        auto last=r.departureWindow->latest;
        auto late=last+seconds(1);
        require(routing.validityAt(r,conditions.from-seconds(1))==beforeDepartureWindow &&
                routing.canStart(r,last) && routing.validityAt(r,late)==departureWindowExpired &&
                routing.validityAt(r,conditions.until)==environmentalDataExpired,"Invalid departure decision");
        require(routing.remainingValidityAt(r,0,{0,0},late)==current &&
                routing.remainingValidityAt(r,0,points.front(),late)==insufficientRemainingTime,
                "Underway validity used full departure window or ignored delay");
        require(routing.validateRemaining(r,0,{0,0},late).waitForResult().value()->hasValidatedRoute() &&
                !routing.revalidate(r,late).waitForResult().value()->hasValidatedRoute(),
                "Remaining route validation failed");
        require(!routing.recalculate(r,points.front(),0,conditions.from,low).waitForResult().value()->hasValidatedRoute(),
                "Recalculation ignored updated level");
    }
    {
        auto dynamic = timed;
        dynamic.via = {{0,0}};
        dynamic.conditions.reset();
        dynamic.accountForCurrents = true;
        dynamic.environment = [conditions](api::GeoPosition start, api::GeoPosition, double, api::UtcTime when,
                                            std::stop_token) -> api::Result<api::PassageConditions> {
            auto c = conditions;
            if (start.longitude >= 0 && when < api::UtcTime{}+std::chrono::minutes(4))
                return api::Error{api::ErrorCode::unavailable,"Called downstream station before arrival"};
            c.eastCurrentMetersPerSecond = start.longitude < 0 ? 1. : -1.;
            c.northCurrentMetersPerSecond = 0;
            c.minimumWaterLevelMeters = start.longitude < 0 ? .5 : .3;
            return c;
        };
        auto revision=std::make_shared<std::atomic<std::uint64_t>>(7);
        dynamic.forecastRevision=revision;
        dynamic.arrivalUncertainty=std::chrono::seconds(30);
        auto forecast=engine->routing().findDepartureWindows(dynamic).waitForResult().value();
        require(forecast->hasValidatedRoute(),"Missing location-aware forecast");
        auto &r=forecast->preferred();
        require(r.sweepAxis==r.waypoints && r.sweepRadiiMeters==std::vector<double>(2,r.corridorRadiusMeters),
                "Geographic itinerary omitted checked all-heading capsules");
        require(r.legConditions.size()==2 && r.legs.front().speedOverGroundKnots>r.legs.back().speedOverGroundKnots &&
                *r.legs.front().minimumUnderKeelClearanceMeters>*r.legs.back().minimumUnderKeelClearanceMeters &&
                r.departureWindow->latest==conditions.until-*r.duration-dynamic.arrivalUncertainty,"Lost crossing-specific bounds");
        require(!engine->routing().revalidate(r,r.departureWindow->latest+std::chrono::seconds(1))
                 .waitForResult().value()->hasValidatedRoute(),"Delayed leg exceeded forecast interval");
        auto report=r.passageWindow();
        require(report && report->limitingLegs==std::vector<std::size_t>{1} &&
                report->arrivalUncertainty==dynamic.arrivalUncertainty,"Missing limiting forecast leg");
        ++*revision;
        require(engine->routing().validityAt(r,*dynamic.departure)==api::RouteValidity::revalidationRequired,
                "Revised forecast remained eligible");
        dynamic.departureSamples=3;
        dynamic.environment=[conditions](auto start, auto, double, api::UtcTime when, auto)
                -> api::Result<api::PassageConditions> {
            if (when < api::UtcTime{}+std::chrono::minutes(30))
                return api::Error{api::ErrorCode::unavailable,"Closed until 00:30"};
            auto c=conditions;
            c.eastCurrentMetersPerSecond=c.northCurrentMetersPerSecond=0;
            c.speedThroughWaterKnots=start.longitude<0 ? 4. : 5.;
            return c;
        };
        auto scan=engine->routing().findDepartureWindows(dynamic).waitForResult().value();
        require(scan->hasValidatedRoute() && scan->candidates.size()==1 &&
                scan->preferred().departureWindow->earliest==api::UtcTime{}+std::chrono::minutes(30) &&
                std::abs(*scan->preferred().legs.front().speedOverGroundKnots-4.)<1.e-9,
                "Window scan missed later departure or ignored speed constraint");
        using namespace std::chrono;
        dynamic.departureSamples=1;
        dynamic.environment=[conditions](auto start, auto, double, api::UtcTime when, auto)
                -> api::Result<api::PassageConditions> {
            auto c=conditions;
            if (start.longitude>=0) {
                c.from=api::UtcTime{}+minutes(15);
                if (when<c.from) return api::Error{api::ErrorCode::unavailable,"Downstream closed"};
            }
            c.eastCurrentMetersPerSecond=c.northCurrentMetersPerSecond=0;
            return c;
        };
        auto trial=[&] {
            return engine->routing().validatePassage({dynamic.start,{0,0},dynamic.destination},dynamic)
                .waitForResult().value();
        };
        require(!trial()->hasValidatedRoute(),"Waited without a certified holding area");
        dynamic.holdingOptions={{{0,0},100,conditions.from,conditions.until,minutes(20),"Test harbor"},
                                {{0,0},100,conditions.from,conditions.until,minutes(15),"Test harbor"}};
        auto held=trial();
        require(held->hasValidatedRoute(),"Certified wait did not reach later opening");
        auto &plan=held->preferred();
        require(plan.passageWindow()->expectedWaiting==minutes(15) &&
                plan.legs.front().waitAfterArrival->delay==minutes(15) &&
                plan.estimatedArrival==*dynamic.departure+*plan.duration &&
                api::writeRouteGpx(plan).find("scheduled stop")!=std::string::npos &&
                engine->routing().remainingValidityAt(plan,0,dynamic.start,*dynamic.departure)==api::RouteValidity::current,
                "Lost intermediate wait on a non-FIFO itinerary");
        dynamic.holdingOptions.front().radiusMeters=.1;
        dynamic.holdingOptions.back().until=conditions.from+minutes(15);
        require(!trial()->hasValidatedRoute(),"Accepted an undersized or expired holding area");
        // The legs are checked apart, but their cautions stay with the itinerary.
        dynamic.holdingOptions.clear();
        dynamic.environment=[conditions](auto, auto, double, api::UtcTime, auto) -> api::Result<api::PassageConditions> {
            auto c=conditions;
            c.eastCurrentMetersPerSecond=c.northCurrentMetersPerSecond=0;
            return c;
        };
        auto ruled=cell;
        ruled.features.push_back(feature("everywhere","RestrictedArea","RESARE",rectangle(-.02,-.02,.02,.02)));
        ruled.features.back().sourceAttributes={{"RESTRN",std::vector<std::int64_t>{8}},
                                                {"INFORM",std::string("See 33 CFR 1.05-1")}};
        ruled.features.push_back(feature("east","AnchorageArea","ACHARE",
                                         rectangle(dynamic.destination.longitude/2,-.02,.02,.02)));
        ruled.features.back().sourceAttributes={{"RESTRN",std::vector<std::int64_t>{13}}};
        writer.replace("local","test.000","ruled",ruled);
        auto advised=trial();
        require(advised->hasValidatedRoute(),"Cautions closed a forecast itinerary");
        const auto &notes=advised->preferred().advisories;
        require(notes.size()==2 && notes[0].feature->sourceId=="everywhere" && notes[0].leg==0 &&
                notes[1].feature->sourceId=="east" && notes[1].leg==1 && notes[1].position,
                "Lost the cautions of a forecast itinerary");
        writer.replace("local","test.000","plain again",cell);
    }
    {
        auto local=cell;
        local.metadata.depthDatum="24";
        writer.replace("local","test.000","gauge",local);
        auto observed=engine->queries().depthAt({0,0}).value();
        auto origin=observed.features.at(0).depths.at(0).localOrigin;
        require(origin.has_value(),"Missing gauge metadata origin");
        auto gauge=timed;
        gauge.conditions->soundingDatum="24";
        auto check=[&] {
            return engine->routing().validatePassage(points,gauge).waitForResult().value();
        };
        require(!check()->hasValidatedRoute(),"Numeric datum accepted for an unscoped gauge");
        gauge.conditions->soundingGauge=api::GaugeReference{*origin,"River","Fixture authority",{0,0},3000,.25,.1};
        auto good=check();
        require(good->hasValidatedRoute() && std::abs(*good->preferred().minimumWaterDepthMeters-3.65)<1.e-8,
                "Gauge datum or uncertainty ignored");
        gauge.conditions->soundingGauge->radiusMeters=10;
        require(!check()->hasValidatedRoute(),"Out of scope gauge");
        auto needs=engine->routing().requiredData(gauge).value();
        needs.operation.wait().value();
        require(std::ranges::any_of(needs.result().value()->issues, [](const auto &issue) {
            return issue.status==api::RouteStatus::missingEnvironmentalData &&
                   issue.reason=="Outside confirmed gauge reach";
        }),"Data survey missed out of scope gauge");
        gauge.conditions->soundingGauge->radiusMeters=3000;
        gauge.conditions->soundingGauge->origin.fingerprint="other";
        require(!check()->hasValidatedRoute(),"Unrelated gauge generation");
        writer.replace("local","test.000","plain",cell);
        engine->processEvents();
    }
    auto high=calculate();
    require(high->hasValidatedRoute() && high->preferred().minimumUnderKeelClearanceMeters==.75 &&
            high->preferred().estimatedArrival.has_value(),"Tidal lower bound failed");
    {
        using namespace std::chrono;
        auto now=floor<seconds>(system_clock::now());
        hydro::Station station{"local-fixture","Synthetic station",{0,0},hydro::Product::tide};
        hydro::Series series{station,hydro::Kind::prediction,{}};
        for(int i=-1;i<=8;++i) series.samples.push_back({now+minutes(6*i),i==4?.75f:1.f});
        hydro::ingest(options.storage.cacheDirectory,hydro::Product::tide,{station});
        hydro::save(options.storage.cacheDirectory,series);
        auto stationRequest=timed;
        stationRequest.departure=now;
        auto &c=*stationRequest.conditions;
        c.minimumWaterLevelMeters.reset();
        c.from=now;
        c.until=now+minutes(40);
        c.station=api::TideReference{"local-fixture","NOAA",{0,0},4000,.25,0.,{}};
        auto plan=[&]{
            auto value=engine->routing().calculate(stationRequest).waitForResult().value();
            engine->processEvents();
            return value;
        };
        auto bounded=plan();
        require(bounded->hasValidatedRoute() && bounded->preferred().minimumUnderKeelClearanceMeters==.75,
                "Offline tide sample minimum or uncertainty was lost");
        c.station->radiusMeters=500;
        require(!plan()->hasValidatedRoute(),"Station applied outside confirmed area");
        c.station->radiusMeters=4000;
        c.station->id="unavailable";
        require(plan()->status==missingEnvironmentalData,"Substituted unconfirmed nearby station");
        c.station->id=station.id;
        series.samples.erase(series.samples.begin()+5);
        hydro::save(options.storage.cacheDirectory,series);
        require(plan()->status==missingEnvironmentalData,"Interpolated across tide prediction gap");
    }
    timed.accountForCurrents=true;
    timed.conditions->eastCurrentMetersPerSecond=.5;
    timed.conditions->northCurrentMetersPerSecond=0;
    auto fair=calculate();
    require(fair->hasValidatedRoute() && fair->preferred().duration<high->preferred().duration,"Fair current ignored");
    timed.conditions->soundingDatum="MHW";
    require(calculate()->status==missingEnvironmentalData,"Incompatible tide reference accepted");
    timed.conditions->soundingDatum="MLLW";
    timed.conditions->until=api::UtcTime{}+std::chrono::seconds(1);
    require(calculate()->status==missingEnvironmentalData,"Expired water levels accepted");
    profile.draftMeters = 2.6;
    validate(insufficientDepth);
    profile.draftMeters = 2;
    {
        auto region=cell;
        auto ocean=rectangle(-.3,-.2,.3,.2);
        auto depth=feature("water","DepthArea","DEPARE",ocean);
        depth.sourceAttributes=water.sourceAttributes;
        region.features={coverage("coverage",ocean),depth,
            feature("outcrop","LandArea","LNDARE",rectangle(-.002,-.002,.002,.002))};
        writer.replace("local","test.000","regional",region);
        auto longTrip=engine->routing().calculate({0,-.14},{0,.14},profile).waitForResult().value();
        require(longTrip->hasValidatedRoute() && longTrip->statistics.validationPasses==1 &&
                longTrip->preferred().waypoints.size()==3,"Poor passage around an outcrop in open water");
        engine->processEvents();
    }
    {
        auto bend = hudsonBend();
        writer.replace("local","test.000","hudson",bend);
        api::RoutingRequest trip;
        trip.start = {41.19,-73.95};
        trip.destination = {40.94,-73.65};
        trip.vessel = profile;
        trip.vessel.lengthMeters = 8.5344;
        trip.vessel.beamMeters = 2.7432;
        trip.vessel.draftMeters = 1.3716;
        trip.vessel.airDraftMeters = 12.192;
        trip.vessel.minimumTurningRadiusMeters = 0;
        for (int direction = 0; direction < 2; ++direction) {
            auto result = engine->routing().calculate(trip).waitForResult().value();
            require(result->hasValidatedRoute() && result->statistics.regions == 1 &&
                    result->statistics.validationPasses == 1 && result->statistics.visibilityTests <= trip.edgeBudget,
                    "Regional river search failed to reroute around a low bridge");
            const auto &path = result->preferred().waypoints;
            require(path.front() == trip.start && path.back() == trip.destination && path.size() < 40 &&
                    std::ranges::any_of(path, [](auto p){ return p.latitude < 40.71; }) &&
                    engine->routing().validate(path,trip.vessel).waitForResult().value()->hasValidatedRoute(),
                    "River detour cut across land or moved an endpoint");
            engine->processEvents();
            std::swap(trip.start, trip.destination);
        }
        auto rule = feature("condition","RestrictedArea","RESARE",rectangle(-74.1,40.65,-73.6,41.25));
        // No discharge. That is no reason to stay out, but one to mention.
        rule.sourceAttributes = {{"RESTRN", std::vector<std::int64_t>{16}}};
        bend.features.push_back(rule);
        writer.replace("local","test.000","discharge",bend);
        auto allowed = engine->routing().calculate(trip).waitForResult().value();
        require(allowed->hasValidatedRoute() && allowed->unverifiedSketch.empty() &&
                std::ranges::any_of(allowed->preferred().advisories, [](auto &issue) {
                    return issue.feature && issue.feature->sourceId == "condition";
                }), "No-discharge zone closed the river or went unmentioned");
        engine->processEvents();
        // A restriction without any stated rule needs a person to check it.
        bend.features.back().sourceAttributes.clear();
        writer.replace("local","test.000","conditional",bend);
        // The same fixed bridge appears on two charts. The approach
        // chart omits a height and the harbour chart supplies the span.
        auto deck = coarseCell();
        deck.metadata.cell = "US4TESTA";
        deck.features = {feature("fixed","Bridge","BRIDGE",rectangle(-73.92,41.07,-73.86,41.071))};
        deck.features.front().sourceAttributes = {{"CATBRG", std::int64_t{1}}};
        writer.replace("noaa/US4TESTA.zip","","approach",deck);
        auto sketch = [&] { return engine->routing().calculate(trip).waitForResult().value(); };
        require(sketch()->unverifiedSketch.empty(), "Unknown bridge height allowed a sketch");
        engine->processEvents();
        deck.metadata.cell = "US5TESTB";
        deck.metadata.compilationScale = 12000;
        deck.features.front().sourceAttributes.push_back({"VERCLR",42.});
        writer.replace("noaa/US5TESTB.zip","","harbour",deck);
        auto review = sketch();
        require(review->status == conditional && review->candidates.empty() && review->issues.size() == 2 &&
                review->statistics.validationPasses == 2 && review->unverifiedSketch.size() > 2 &&
                review->unverifiedSketch.front() == trip.start && review->unverifiedSketch.back() == trip.destination &&
                std::ranges::any_of(review->unverifiedSketch, [](auto p){ return p.latitude < 40.71; }),
                "Conditional passage lost warnings, missed the bend or became a route");
        engine->processEvents();
        auto missing = bend;
        missing.features.erase(missing.features.begin()); // Depth geometry without M_COVR.
        writer.replace("local","test.000","missing",missing);
        auto uncovered = sketch();
        require(uncovered->candidates.empty() && uncovered->unverifiedSketch.empty() &&
                uncovered->statistics.regions == 0 && std::ranges::any_of(uncovered->issues, [](auto &issue) {
                    return issue.status == incompleteCoverage || issue.status == insufficientEvidence;
                }), "A conditional restriction hid missing endpoint coverage");
        engine->processEvents();
        writer.replace("local","test.000","restored",bend);
        deck.features.front().sourceAttributes = {{"CATBRG",std::int64_t{1}},{"VERCLR",5.}};
        writer.replace("noaa/US5TESTB.zip","","low",deck);
        require(sketch()->unverifiedSketch.empty(), "Low span allowed a sketch");
        engine->processEvents();
        writer.removeOlderMembers("noaa/US5TESTB.zip","retired");
        writer.removeOlderMembers("noaa/US4TESTA.zip","retired");
        bend.features.back().sourceAttributes = {{"RESTRN", std::vector<std::int64_t>{7}}};
        writer.replace("local","test.000","prohibited",bend);
        auto closed = engine->routing().calculate(trip).waitForResult().value();
        require(closed->status == prohibitedPassage && closed->candidates.empty() && closed->unverifiedSketch.empty(),
                "Entry prohibition allowed a proposal");
        engine->processEvents();
    }
    {
        auto waterway=cell;
        auto shelf=feature("shelf","DepthArea","DEPARE",rectangle(-.001,-.0007,.001,.0007));
        shelf.sourceAttributes={{"DRVAL1",2.55},{"DRVAL2",3.0}};
        waterway.features.push_back(shelf);
        writer.replace("local","test.000","shelf",waterway);
        api::RoutingRequest trip;
        trip.start=points.front();
        trip.destination=points.back();
        trip.vessel=profile;
        trip.mode=api::RoutingMode::shortestDistance;
        auto shortTrip=engine->routing().calculate(trip).waitForResult().value();
        trip.mode=api::RoutingMode::balanced;
        auto deepTrip=engine->routing().calculate(trip).waitForResult().value();
        require(shortTrip->hasValidatedRoute() && deepTrip->hasValidatedRoute() &&
                shortTrip->preferred().waypoints.size()==2 && deepTrip->preferred().waypoints.size()>2 &&
                deepTrip->preferred().vessel==profile &&
                deepTrip->preferred().minimumWaterDepthMeters>shortTrip->preferred().minimumWaterDepthMeters,
                "Balanced mode missed deeper bypass or changed the vessel");
        engine->processEvents();
    }
    {
        // The estimate of the distance ahead only saves work. One side of the
        // island is shorter.
        auto lake = rectangle(-.012,-.005,.012,.005);
        auto hole = rectangle(-.001,-.0022,.001,.002);
        lake.addRing(hole.getExteriorRing());
        auto meshCell=cell;
        auto depth=feature("lake","DepthArea","DEPARE",lake);
        depth.sourceAttributes=water.sourceAttributes;
        meshCell.features={coverage("cover",box), depth, feature("island","LandArea","LNDARE",hole)};
        writer.replace("local","test.000","mesh",meshCell);
        api::RoutingRequest sparse;
        sparse.start=points.front();
        sparse.destination=points.back();
        sparse.vessel=profile;
        auto result=engine->routing().calculate(sparse).waitForResult().value();
        require(result->hasValidatedRoute() && result->statistics.searchExpansions>0 &&
                result->preferred().waypoints.size()>2 &&
                engine->routing().validate(result->preferred().waypoints,profile).waitForResult().value()->hasValidatedRoute(),
                "No passage around an island in a lake");
        sparse.algorithm=api::RoutingAlgorithm::dijkstra;
        auto reference=engine->routing().calculate(sparse).waitForResult().value();
        // The corners settle in steps of half a cell of the fine map.
        const double found=result->preferred().distanceNauticalMiles;
        require(reference->hasValidatedRoute() && std::abs(reference->preferred().distanceNauticalMiles-found)<2e-4*found,
                "A* differs from Dijkstra");
        sparse.edgeBudget=1;
        auto bounded=engine->routing().calculate(sparse).waitForResult().value();
        require(!bounded->hasValidatedRoute() && bounded->status==api::RouteStatus::searchLimitReached,
                "Budget exhaustion should be inconclusive");
    }
    auto island = feature("island","LandArea","LNDARE",rectangle(-.001,-.002,.001,.002));
    cell.features.push_back(island);
    writer.replace("local","test.000","two",cell);
    validate(prohibitedPassage);
    api::RoutingRequest request;
    request.start=points.front();
    request.destination=points.back();
    request.vessel=profile;
    request.alternatives=2;
    auto started=std::chrono::steady_clock::now();
    auto generated=engine->routing().calculate(request).waitForResult().value();
    std::cerr << "Routing " << generated->candidates.size() << " candidates in "
              << std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count() << " seconds\n";
    for (auto& issue:generated->issues) std::cerr<<issue.reason<<'\n';
    require(generated->hasValidatedRoute(),"No island detour");
    for (auto& route:generated->candidates) {

        require(route.waypoints.front()==points.front() && route.waypoints.back()==points.back() &&
                route.waypoints.size()>2 && route.distanceNauticalMiles>direct->preferred().distanceNauticalMiles,
                "Detour changed endpoints or crossed island");
        require(engine->routing().validate(route.waypoints,profile).waitForResult().value()->hasValidatedRoute(),
                "Detour failed revalidation");
    }
    engine->routing().savePlan("alternative",*generated).value();
    auto alternatives=engine->routing().loadPlan("alternative").value();
    require(alternatives.size()==2 && alternatives.back().points.size()>2,"Lost saved alternative");
    // From the ends to the corners of the island, and along one side of it. The
    // vessel needs some room there, and a balanced passage takes a little more.
    const double corners=(2*std::hypot(.009,.002)+.002)*60.1;
    auto reference=request;
    reference.alternatives=1;
    reference.mode=api::RoutingMode::shortestDistance;
    for (auto algorithm : {api::RoutingAlgorithm::astar, api::RoutingAlgorithm::dijkstra}) {
        reference.algorithm=algorithm;
        auto shortest=engine->routing().calculate(reference).waitForResult().value();
        const auto length=shortest->hasValidatedRoute() ? shortest->preferred().distanceNauticalMiles : 0;
        require(length>.99*corners && length<1.01*corners && length<=generated->preferred().distanceNauticalMiles &&
                generated->preferred().distanceNauticalMiles<1.03*corners,"A shorter way was missed");
    }
    require(generated->candidates.size()==2, "Opposite island passages missing");
    auto& first=generated->candidates.front();
    auto& second=generated->candidates.back();
    require(first.waypoints[1].latitude * second.waypoints[1].latitude < 0, "Duplicate island alternatives");
    // Each chart covers only one side of the island. Both must be credited.
    for(int sign:{-1,1}) {
        auto patch=cell;
        patch.metadata.cell=sign==1?"NORTH":"SOUTH";
        auto band=rectangle(-.003,.00206*sign-.0004,.003,.00206*sign+.0004);
        patch.features={coverage("patch",band)};
        writer.replace("patch",patch.metadata.cell,"v1",patch);
    }
    auto turns=request;
    turns.mode=api::RoutingMode::fewestTurns;
    auto ranked=engine->routing().calculate(turns).waitForResult().value();
    auto cost=[](const auto& c){return c.distanceNauticalMiles*1852+c.legs.size()*100;};
    require(ranked->candidates.size()==2 && cost(ranked->preferred())<=cost(ranked->candidates.back()),
            "Preferred alternative violates turn objective");
    for(auto id:{"NORTH","SOUTH"})
        require(std::ranges::any_of(ranked->sources,[&](auto &s){return s.cell==id;}),"Alternative source missing");
    writer.removeOlderMembers("patch","v2");
    engine->processEvents();
    auto shoal=feature("shoal","DepthArea","DEPARE",rectangle(-.002,-.005,.002,.005));
    shoal.sourceAttributes={{"DRVAL1",1.5},{"DRVAL2",8.}};
    cell.features.back()=shoal;
    writer.replace("local","test.000","shoal",cell);
    auto deeper=engine->routing().calculate(points.front(),points.back(),profile).waitForResult().value();
    require(deeper->hasValidatedRoute() && deeper->preferred().waypoints.size()>2, "Did not avoid shallow shortcut");
    api::Vessel vessel;
    vessel.lengthMeters=10;
    vessel.beamMeters=3;
    vessel.draftMeters=1;
    vessel.airDraftMeters=14;
    engine->navigation().setVessel(vessel).value();
    auto configured=engine->routing().effectiveProfile().value();
    require(configured.draftMeters==1 && configured.origin==api::ProfileOrigin::navigation &&
            !engine->routing().calculate(points.front(),points.back()).waitForResult(),
            "Unconfigured navigation margins silently accepted");
    configured.name="shallow";
    engine->routing().setActiveProfile(configured).value();
    auto shallow=engine->routing().calculate(points.front(),points.back()).waitForResult().value();
    require(shallow->hasValidatedRoute() && shallow->preferred().waypoints==points, "Configured vessel ignored");
    auto via=engine->routing().calculateVia(points.front(),{{.001,0}},points.back()).waitForResult().value();
    require(via->hasValidatedRoute() && via->preferred().waypoints.size()==3, "Missing via point");
    require(!engine->routing().calculateTo(points.back()).waitForResult(), "Fabricated ownship position");
    api::NavigationState fix;
    fix.position=points.front();
    fix.fix=api::FixQuality::standard;
    fix.timestamp=std::chrono::system_clock::now()-std::chrono::hours(1);
    engine->navigation().update(fix).value();
    require(!engine->routing().calculateTo(points.back()).waitForResult(),"Accepted stale position");
    fix.timestamp=std::chrono::system_clock::now();
    fix.courseOverGroundTrue=90;
    fix.speedOverGroundKnots=5;
    engine->navigation().update(fix).value();
    auto own=engine->routing().calculateTo(points.back()).waitForResult().value();
    require(own->hasValidatedRoute(),"Missing ownship route");
    auto guidance=engine->routing().guidance(own->preferred(),0).value();
    {
        using namespace std::chrono;
        const api::UtcTime noon=sys_days{2026y/December/28}+12h;
        auto timed=own->preferred();
        timed.legs.resize(2);
        auto& one=timed.legs[0];
        one.start={0,179.99};
        auto end=geodesicDirect({179.99,0},90,1852);
        one.end={end.latitude,end.longitude};
        one.distanceNauticalMiles=1;
        one.bearingTrue=90;
        one.waitAfterArrival=api::HoldingOption{one.end,10,noon,noon+4h,10min,"fixture"};
        auto& two=timed.legs[1];
        two.start=one.end;
        two.end={0,end.longitude+.1};
        two.distanceNauticalMiles=5;
        two.speedOverGroundKnots=5;
        timed.distanceNauticalMiles=6;
        auto sample=engine->navigation().snapshot();
        sample.state.timestamp=noon;
        sample.state.speedOverGroundKnots=6;
        sample.state.position=one.start;
        sample.state.courseOverGroundTrue=150;
        auto project=[&]{return api::projectRoute(timed,0,sample,noon);};
        auto state=project();
        require(state.waypointEta==noon+20min && state.destinationEta==noon+90min &&
            std::abs(*state.velocityMadeGoodKnots-3)<1e-5,"12:20 / 13:30 UTC passage timing");
        sample.state.courseOverGroundTrue=180;
        require(!project().waypointEta && !project().destinationEta,"Beam reach invented a live ETA");
        sample.state.courseOverGroundTrue=210;
        require(std::abs(*project().velocityMadeGoodKnots+3)<1e-5 && !project().waypointEta,"Negative VMG lost");
        sample.state.position->latitude=.0001;
        require(*project().crossTrackMeters<-11,"Port XTE");
        sample.state.position->latitude=-.0001;
        require(*project().crossTrackMeters>11,"Starboard XTE");
        sample.state.speedOverGroundKnots.reset();
        require(project().distanceMeters && !project().waypointTtg,"Geometry needs no velocity");
        one.end={.01,179.99};
        sample.state.position=one.start;
        sample.state.courseOverGroundTrue=359;
        require(std::abs(*project().courseError-1)<.001,"Course wrap");
        one.end=one.start;
        require(!project().bearingTrue && !project().distanceMeters,"Duplicate point assigned a bearing");
        one.end={.01,179.99};
        sample.stale=true;
        require(!project().crossTrackMeters && !project().destinationEta,"Stale geometry");
    }
    {
        auto& routing=engine->routing();
        routing.startGuidance(own->preferred().id).value();
        auto active=engine->navigation().snapshot().route;
        require(active && active->leg==0 && active->waypointEta==guidance.arrivalAtWaypoint,"Tracker/guidance disagreement");
        routing.suspendGuidance().value();
        require(!routing.confirmNextLeg(active->revision,active->leg) && engine->navigation().snapshot().route->suspended,"Silent advance");
        routing.resumeGuidance().value();
        auto stale=fix;
        stale.timestamp-=std::chrono::seconds(1);
        require(!engine->navigation().update(stale),"Late fix accepted");
        engine->navigation().clearFix().value();
        require(!engine->navigation().snapshot().route->distanceMeters && !routing.confirmNextLeg(active->revision,active->leg),"Guiding after loss");
        fix.timestamp=std::chrono::system_clock::now();
        engine->navigation().update(fix).value();
        require(engine->navigation().snapshot().route->distanceMeters.has_value(),"No recovery");
        using namespace std::chrono;
        engine->navigation().setFreshness(milliseconds(5)).value();
        auto deadline=steady_clock::now()+seconds(2);
        while(engine->navigation().snapshot().route->distanceMeters && steady_clock::now()<deadline)
            std::this_thread::sleep_for(milliseconds(10));
        require(!engine->navigation().snapshot().route->distanceMeters,"Expiry timer did not clear live values");
        engine->navigation().setFreshness(seconds(10)).value();
        fix.horizontalAccuracyMeters=0;
        fix.timestamp=system_clock::now();
        engine->navigation().update(fix).value();
        const auto oldRevision=active->revision;
        routing.stopGuidance();
        routing.startGuidance(own->preferred().id).value();
        active=engine->navigation().snapshot().route;
        engine->processEvents();
        std::vector<api::RouteNavigationEvent> queue;
        auto ordered=engine->events().subscribe<api::RouteNavigationEvent>([&](auto& e){ queue.push_back(e); });
        for (int i=0;i<66;++i) {
            routing.suspendGuidance().value();
            routing.resumeGuidance().value();
        }
        engine->processEvents();
        require(queue.size()==128 && queue.front().historyLost, "Transition overflow went unreported");
        for(size_t i=0;i<queue.size();++i)
            require(queue[i].historyLost==(i==0) && queue[i].transition==
                    (i%2 ? api::RouteTransition::resumed : api::RouteTransition::suspended), "Transition order");
        unsigned arrived=0,completed=0;
        auto transitions=engine->events().subscribe<api::RouteNavigationEvent>([&](auto& event){
            arrived+=event.transition==api::RouteTransition::arrived;
            completed+=event.transition==api::RouteTransition::completed;
            (void)engine->navigation().snapshot();
        });
        fix.position=own->preferred().legs.front().end;
        fix.timestamp=system_clock::now();
        engine->navigation().update(fix).value();
        require(engine->navigation().snapshot().route->arrived && !engine->navigation().snapshot().route->completed,
                "Arrival silently completed the route");
        engine->navigation().clearFix().value();
        require(!routing.confirmNextLeg(active->revision,active->leg),"Confirmed arrival without position");
        auto uncertain=fix;
        uncertain.timestamp=system_clock::now();
        uncertain.horizontalAccuracyMeters=1000;
        engine->navigation().update(uncertain).value();
        require(!routing.confirmNextLeg(active->revision,active->leg),"Confirmed arrival on an inaccurate fix");
        fix.timestamp=system_clock::now();
        engine->navigation().update(fix).value();
        // The active profile includes live uncertainty. Wait for the background
        // evidence check to clear the temporary accuracy restriction.
        deadline=steady_clock::now()+seconds(3);
        while(!engine->navigation().snapshot().route->arrived && steady_clock::now()<deadline)
            std::this_thread::sleep_for(milliseconds(10));
        require(engine->navigation().snapshot().route->arrived,"Lost accepted arrival at stationary waypoint");
        require(!routing.confirmNextLeg(oldRevision,active->leg) &&
                !routing.confirmNextLeg(active->revision,active->leg+1),"Stale confirmation advanced guidance");
        routing.confirmNextLeg(active->revision,active->leg).value();
        engine->processEvents();
        auto finalState=engine->navigation().snapshot().route;
        require(finalState && finalState->completed && finalState->progress==1 && !finalState->destinationEta &&
                !finalState->velocityMadeGoodKnots && !finalState->crossTrackMeters, "Completion retained live data");
        require(arrived==1 && completed==1 && !routing.confirmNextLeg(active->revision,active->leg),"Repeated arrival or completion");
        fix.position=points.front();
        fix.timestamp=system_clock::now();
        engine->navigation().update(fix).value();
        routing.stopGuidance();
        require(!engine->navigation().snapshot().route,"Stopped route retained");
        auto skewed=fix;
        skewed.timestamp=system_clock::now()+1min;
        skewed.sourceAge=20s;
        engine->navigation().update(skewed).value();
        require(engine->navigation().snapshot().stale,"Future UTC refreshed a stale source");
        engine->navigation().clearFix().value();
        engine->navigation().update(fix).value();
    }

    {
        // A receiver a few metres off, and a boat that turns inside the arrival radius.
        using namespace std::chrono;
        auto& routing=engine->routing();
        api::RoutingProfile boat;
        boat.lengthMeters=10;
        boat.beamMeters=3;
        boat.draftMeters=1;
        boat.airDraftMeters=14;
        boat.horizontalPositionUncertaintyMeters=5;
        const std::vector<api::GeoPosition> bend{points.front(),{.001,0},points.back()};
        auto passage=[&] {
            auto value=routing.validate(bend,boat).waitForResult().value();
            require(value->hasValidatedRoute() && value->preferred().legs.size()==2,"No bent passage");
            return value;
        };
        // Negative distances are measured back from the end of the leg.
        auto sail=[&](std::size_t index,double along,double starboard) {
            const GeoPoint a{bend[index].longitude,bend[index].latitude};
            const GeoPoint b{bend[index+1].longitude,bend[index+1].latitude};
            const auto axis=geodesicInverse(a,b);
            const auto on=geodesicDirect(a,axis.initialBearingDegrees,along<0?axis.distanceMetres+along:along);
            const auto at=geodesicDirect(on,axis.initialBearingDegrees+90,starboard);
            std::this_thread::sleep_for(milliseconds(5)); // Every fix needs its own UTC.
            fix.position=api::GeoPosition{at.latitude,at.longitude};
            fix.courseOverGroundTrue=axis.initialBearingDegrees;
            fix.horizontalAccuracyMeters=3;
            fix.timestamp=system_clock::now();
            engine->navigation().update(fix).value();
        };
        auto live=[&]{return engine->navigation().snapshot().route.value();};
        auto advance=[&]{return bool(routing.confirmNextLeg(live().revision,live().leg));};
        using enum api::RouteValidity;

        auto exact=passage();
        sail(0,100,4);
        require(!routing.startGuidance(exact->preferred().id),"Offset accepted without a cross-track limit");

        boat.crossTrackLimitMeters=10;
        auto wide=passage();
        require(std::abs(wide->preferred().corridorRadiusMeters-exact->preferred().corridorRadiusMeters-10.01)<1e-6,
                "Cross-track limit missing from the checked corridor");
        sail(0,100,12);
        require(!routing.startGuidance(wide->preferred().id),"Started outside the checked corridor");
        sail(0,100,4);
        routing.startGuidance(wide->preferred().id).value();
        for (double offset : {-3.,2.5,-9.,9.,-1.}) {
            sail(0,300,offset);
            require(live().validity==current && std::abs(*live().crossTrackMeters-offset)<.01,"Lost guidance to GPS noise");
            auto report=routing.monitor(wide->preferred(),0,system_clock::now()).value();
            require(!report.offRoute && !report.recalculateSuggested,"Monitor rejected GPS noise");
        }
        sail(0,300,12);
        require(live().validity==revalidationRequired && !advance(),"Accepted an offset beyond the limit");
        sail(0,300,4);
        require(live().validity==current,"No recovery inside the limit");
        routing.suspendGuidance().value();
        routing.resumeGuidance().value();
        sail(0,-40,4);
        require(!live().arrived && !advance(),"Arrived outside the arrival radius");
        sail(0,-18,4);
        require(live().arrived && live().validity==current && !advance(),"Next leg started outside its corridor");
        sail(1,14,4);
        require(live().arrived && live().validity==revalidationRequired,"Expected to have left the first leg");
        require(advance() && live().leg==1 && live().validity==current,"Turn inside the arrival radius blocked the next leg");
        sail(1,-10,-4);
        require(live().arrived && advance() && live().completed,"Offset arrival could not complete the passage");
        routing.stopGuidance();

        fix.position=points.front();
        fix.courseOverGroundTrue=90;
        fix.horizontalAccuracyMeters=0;
        fix.timestamp=system_clock::now();
        engine->navigation().clearFix().value();
        engine->navigation().update(fix).value();
        engine->processEvents();
    }

    require(guidance.timeToWaypoint && guidance.velocityMadeGoodKnots.value()>4.99 &&
            std::abs(guidance.crossTrackMeters)<.01,"Guidance did not use fix");
    {
        auto monitor=engine->routing().monitor(own->preferred(),0,fix.timestamp).value();
        require(monitor.validity==api::RouteValidity::current && !monitor.offRoute && !monitor.recalculateSuggested,
                "Current monitor reported stale guidance");
        bool notified=false;
        auto subscription=engine->events().subscribe<api::RouteValidityChanged>([&](const auto &event){
            notified = event.route==own->preferred().id && event.current==api::RouteValidity::revalidationRequired;
        });
        fix.position=api::GeoPosition{.001,0};
        fix.timestamp=std::chrono::system_clock::now();
        engine->navigation().update(fix).value();
        auto off=engine->routing().monitor(own->preferred(),0,fix.timestamp,monitor.validity).value();
        engine->processEvents();
        require(off.offRoute && off.recalculateSuggested && notified,"Missed off-route notification");
    }
    auto polar=own->preferred();
    auto &leg=polar.legs.front();
    leg.start={60,-60};
    leg.end={60,60};
    auto arc=geodesicInverse({-60,60},{60,60});
    leg.bearingTrue=arc.initialBearingDegrees;
    polar.distanceNauticalMiles=leg.distanceNauticalMiles=arc.distanceMetres/1852;
    auto middle=geodesicDirect({-60,60},arc.initialBearingDegrees,arc.distanceMetres/2);
    fix.position=api::GeoPosition{middle.latitude,middle.longitude};
    fix.timestamp=std::chrono::system_clock::now();
    engine->navigation().update(fix).value();
    auto tangent=engine->routing().guidance(polar,0).value();
    require(std::abs(tangent.desiredTrackTrue-90)<.001,"Geodesic midpoint used initial bearing");
    engine->processEvents();
    cell.features.back() = feature("rock","UnderwaterAwashRock","UWTROC",OGRPoint(.000123,.00002));
    writer.replace("local","test.000","three",cell);
    validate(validatedCandidate); // The rock is 2.2 m abeam, outside the 1.75 m half width.
    profile.minimumLateralClearanceMeters=1;
    validate(prohibitedPassage);
    profile.minimumLateralClearanceMeters=0;
    profile.crossTrackLimitMeters=.3;
    validate(validatedCandidate);
    profile.crossTrackLimitMeters=1; // Room to wander is room the corridor must check.
    validate(prohibitedPassage);
    profile.crossTrackLimitMeters=-1;
    validate(insufficientEvidence);
    profile.crossTrackLimitMeters=0;
    cell.features.back() = feature("wreck","Wreck","WRECKS",OGRPoint(.000111,0));
    writer.replace("local","test.000","wreck",cell);
    validate(prohibitedPassage);
    cell.features.back() = feature("sounding","Sounding","SOUNDG",OGRPoint(0,0,1));
    writer.replace("local","test.000","shallow-observation",cell);
    validate(insufficientDepth);
    cell.features.back() = feature("sounding","Sounding","SOUNDG",OGRPoint(0,0,2.75));
    writer.replace("local","test.000","limiting-observation",cell);
    auto limiting=validate(validatedCandidate);
    require(limiting->preferred().minimumUnderKeelClearanceMeters==.75 &&
        limiting->preferred().legs.front().minimumChartedDepthMeters==2.75,"Limiting point omitted from report");
    cell.features.back() = feature("unsurveyed","UnsurveyedArea","UNSARE",box);
    writer.replace("local","test.000","no-survey",cell);
    validate(insufficientEvidence);
    cell.features.back() = feature("limit","RestrictedArea","RESARE",box);
    cell.features.back().sourceAttributes={{"RESTRN",std::vector<std::int64_t>{7}}};
    writer.replace("local","test.000","closed",cell);
    validate(prohibitedPassage);
    cell.features.back() = feature("lane","Fairway","FAIRWY",box);
    cell.features.back().sourceAttributes={{"TRAFIC",std::int64_t{3}}};
    writer.replace("local","test.000","one-way",cell);
    validate(conditional);
    cell.features.back() = feature("rock","UnderwaterAwashRock","UWTROC",OGRPoint(.000123,.000095));
    writer.replace("local","test.000","abeam",cell);
    validate(validatedCandidate);
    profile.beamMeters=22;
    validate(prohibitedPassage);
    profile.beamMeters=3;
    profile.minimumTurningRadiusMeters=50;
    validate(validatedCandidate);
    auto obstacle=cell.features.back();
    for (double lon : {-.01003,.01003}) {
        cell.features.back()=feature("end","UnderwaterAwashRock","UWTROC",OGRPoint(lon,0));
        writer.replace("local","test.000",lon<0?"stern":"bow",cell);
        validate(prohibitedPassage);
    }
    cell.features.back()=feature("bend","UnderwaterAwashRock","UWTROC",OGRPoint(-.000132,.000132));
    writer.replace("local","test.000","arc",cell);
    auto bend=engine->routing().validate({{0,-.001},{0,0},{.001,0}},profile).waitForResult().value();
    require(bend->status==prohibitedPassage,"Mid-turn collision missed");
    cell.features.back()=feature("corner","UnderwaterAwashRock","UWTROC",OGRPoint(0,0));
    writer.replace("local","test.000","virtual-corner",cell);
    api::RoutingRequest turning;
    turning.vessel=profile;
    turning.vessel.cruisingSpeedKnots=5;
    turning.accountForTides=true;
    turning.departure=std::chrono::system_clock::now();
    turning.conditions.emplace();
    turning.conditions->from=*turning.departure-std::chrono::minutes(1);
    turning.conditions->until=*turning.departure+std::chrono::hours(1);
    turning.conditions->soundingDatum="MLLW";
    turning.conditions->minimumWaterLevelMeters=0;
    auto fillet=engine->routing().validatePassage({{0,-.001},{0,0},{.001,0}},turning).waitForResult().value();
    require(fillet->hasValidatedRoute(),"Tangent arc should miss virtual corner");
    fix.position=api::GeoPosition{0,-.001};
    fix.timestamp=std::chrono::system_clock::now();
    engine->navigation().update(fix).value();
    require(bool(engine->routing().saveSession("fillet",fillet->preferred(),0)),
            "Timed session required steering to a virtual waypoint");
    auto tracking=engine->routing().guidance(fillet->preferred(),0);
    require(!tracking && tracking.error().message.find("Turn tracking")!=std::string::npos,
            "Straight guidance targeted an unverified virtual waypoint");
    cell.features.back()=obstacle;
    writer.replace("local","test.000","abeam-again",cell);
    auto turn=engine->routing().validate({{0,0},{0,.0001},{.001,.0001}},profile).waitForResult().value();
    require(turn->status==insufficientWidth,"Turn with inadequate tangent allowed");
    profile.minimumTurningRadiusMeters=0;
    auto task=engine->routing().reachableArea(points.front(),profile,2,64);
    task.cancel();
    auto stopped=task.waitForResult();
    require(!stopped && stopped.error().code==api::ErrorCode::cancelled,"Cancelled reachability returned a result");
    engine->processEvents();
    cell.features.pop_back();
    cell.features.pop_back();
    cell.features.push_back(feature("deep","Sounding","SOUNDG",OGRPoint(0,0,12)));
    writer.replace("local","test.000","four",cell);
    validate(insufficientEvidence);
    points.back().longitude=.04;
    validate(incompleteCoverage);
    points.back().longitude=.01;
    cell.features.back()=water;
    auto gap=coverage("gap",rectangle(-.001,-.001,.001,.001));
    gap.sourceAttributes={{"categoryOfCoverage",std::int64_t{2}}};
    cell.features.push_back(gap);
    writer.replace("local","test.000","gap",cell);
    validate(incompleteCoverage);
    auto aroundGap=engine->routing().calculate(points.front(),points.back(),profile).waitForResult().value();
    require(aroundGap->hasValidatedRoute() && aroundGap->preferred().waypoints.size()>2,"No detour around excluded coverage");
    cell.features.pop_back();
    // The accuracy is inherited from a spatial survey, not encoded on DEPARE.
    auto accuracy = feature("accuracy","QualityOfBathymetricData","M_QUAL",rectangle(-.003,-.002,.003,.002));
    accuracy.sourceAttributes={{"SOUACC",2.0}};
    cell.features.push_back(accuracy);
    writer.replace("local","test.000","inherited",cell);
    validate(insufficientDepth);
    cell.features.pop_back();
    cell.metadata.depthDatum="24";
    cell.metadata.sourceAttributes={{"DSPM_SDAT",std::int64_t{24}}};
    writer.replace("local","test.000","local-a",cell);
    validate(validatedCandidate);
    auto unrelated=cell;
    unrelated.metadata.cell="SECOND";
    writer.replace("second","second.000","local-b",unrelated);
    validate(insufficientEvidence);
    engine->shutdown();
}

void run(const std::filesystem::path& path) {
    testDisplayDepth();
    auto writer = std::make_shared<FeatureStore>(path);
    writer->replace("coarse", "coarse.000", "c-3-9", coarseCell());
    writer->replace("fine", "fine.000", "f-3-9", fineCell());
    const auto store = std::make_shared<FeatureStore>(path, FeatureStore::Mode::readOnly);
    testUnknownHazardEvidence(*writer, *store);
    testRouteMetadata(*writer, *store);
    testRepeatedCorridorAndLocalDatums(*writer, *store, path);
    testLinkedQuality(*writer, *store);
    testConnectedEdges(*writer, *store);
    testMetricSourceEdges(*writer, *store);
    testInlandReferences(*writer, *store);
    testCursorScope(*store);

    NavigationQuery query;
    query.points = {{179.999, 0.0}};
    const auto hole = queryNavigation(*store, query);
    require(hole.matches.empty() && hole.coverage == NavigationCoverageStatus::uncovered && !hole.coverageGaps.empty(),
            "Chart coverage used the bounding box as geometry");

    query.points = {{179.93, 0.075}};
    require(queryNavigation(*store, query).coverage == NavigationCoverageStatus::uncovered,
        "An explicit no-coverage area remained in the available coverage");

    query.points = {{180, 0.057}};
    const auto info = navigation::geography(*store, {179.975, 0.056});
    require(std::ranges::any_of(info.charts, [](const auto& chart) {
        return chart.soundings.size() == 1 && chart.nearbyMinimum == 5.85 && !chart.areas.empty();
    }), "Geographic summary lost a multipoint sounding or containing area");
    navigation::GeographicCache cached(*store);
    const GeoPoint sample{179.975, 0.056};
    const auto cachedDepth = cached.depth(sample);
    require(cachedDepth == cached.depth(sample) && cachedDepth->charts.size()==info.charts.size(),
            "A repeated position lost its cached depth");
    const auto shore = cached.shore(sample);
    require(shore == cached.shore(sample), "A repeated position lost its cached shore");
    writer->replace("fine", "fine.000", "f-new", fineCell());
    require(cachedDepth != cached.depth(sample) && shore != cached.shore(sample),
            "A published chart replacement did not invalidate the geography cache");
    writer->replace("fine", "fine.000", "f-3-9", fineCell());
    const auto seam = queryNavigation(*store, query);
    require(seam.coverage == NavigationCoverageStatus::covered && seam.coverageSources.size() == 2 &&
        seam.coverageSources.front().metadata.cell == "FINE" && match(seam, "depth").dataset.version.fingerprint == "c-3-9",
        "Dateline coverage missed the outer edges or dropped coarse observations");

    query.kind = NavigationQueryKind::corridor;
    query.points = {{179.93, 0.055}, {-179.89, 0.055}};
    query.radiusMetres = 400;
    query.shallowDepthMetres = 2.0;
    const auto corridor = queryNavigationAsync(store, query).get();
    require(corridor.coverage == NavigationCoverageStatus::partial && corridor.coverageSources.size() == 2,
            "Route gap or overlapping coverage source was missed");
    const auto& depth = match(corridor, "depth");
    require(depth.chartedValues.front().value == -1.2 && depth.chartedValues.front().upperValue == 3.1 &&
        depth.chartedValues.front().datum == "MLLW" &&
        std::ranges::find(depth.roles, NavigationFeatureRole::shallowDepthArea) != depth.roles.end() &&
        std::ranges::find(depth.roles, NavigationFeatureRole::dryingArea) != depth.roles.end(),
        "Charted depth-area bounds or evidence tags changed");
    const auto& wreck = match(corridor, "wreck");
    require(wreck.chartedValues.front().kind == ChartedValueKind::clearanceAtUnknownLeastDepth &&
        wreck.links.front().resolution == LinkResolution::missing,
        "A coarse-cell hazard or its uncertainty was lost beneath finer chart coverage");
    require(match(corridor, "rock").chartedValues.front().kind == ChartedValueKind::unknownDepth &&
        corridor.depth == NavigationDepthStatus::incomplete, "Missing danger depth was not reported");
    require(std::ranges::find(match(corridor, "restricted").roles, NavigationFeatureRole::prohibitedArea) !=
        match(corridor, "restricted").roles.end(), "Charted anchoring, entry or activity prohibition was missed");
    const auto& bridge = match(corridor, "bridge");
    require(bridge.chartedValues.front().datum == "MHW" && bridge.chartedValues.front().value == 21.4,
            "Charted vertical clearance inherited sounding datum");
    const auto& soundings = match(corridor, "soundings").chartedValues;
    require(soundings.size() == 1 && soundings.front().value == 5.85 &&
        soundings.front().position == GeoPoint{179.975, 0.056}, "Individual sounding Z or geometry filter was lost");

    query = {};
    query.kind = NavigationQueryKind::nearest;
    query.points = {{-179.971, 0.055}};
    query.radiusMetres = 300;
    query.featureClass = "BRIDGE";
    const auto nearest = queryNavigation(*store, query);
    const auto& line = match(nearest, "bridge");
    require(line.nearestPoint && line.distanceMetres &&
        std::abs(line.nearestPoint->longitude - -179.97) < 1e-7 && std::abs(*line.distanceMetres - 111.319) < 0.1,
        "Nearest point used a record centroid or bounding box");

    query = {};
    query.kind = NavigationQueryKind::polygon;
    query.points = {{179.91, 0.02}, {-179.91, 0.02}, {-179.91, 0.1}, {179.91, 0.1}};
    query.holes = {{{179.965, 0.05}, {179.985, 0.05}, {179.985, 0.06}, {179.965, 0.06}}};
    query.featureClass = "WRECKS";
    require(queryNavigation(*store, query).matches.empty(), "A polygon query included objects inside its hole");

    query = {};
    query.kind = NavigationQueryKind::polyline;
    query.points = {{179.96, 0.055}, {-179.95, 0.055}};
    query.limit = 1;
    const auto page = queryNavigation(*store, query);
    require(page.matches.size() == 1 && page.next && !page.complete(), "A truncated result offered no continuation");
    query.cursor = page.next;
    const auto next = queryNavigation(*store, query);
    require(next.matches.size() == 1 && next.matches.front().feature.sourceId != page.matches.front().feature.sourceId,
            "Continuation returned the same feature");
    writer->replace("coarse", "coarse.000", "c-3-10", coarseCell());
    const auto stale = queryNavigation(*store, query);
    require(stale.matches.empty() && std::ranges::find(stale.issues, NavigationQueryIssue::catalogueChanged) != stale.issues.end(),
        "Pagination silently crossed a publication");

    query.cursor.reset();
    query.candidateLimit = 1;
    const auto bounded = queryNavigation(*store, query);
    require(bounded.next && std::ranges::find(bounded.issues, NavigationQueryIssue::candidateLimit) != bounded.issues.end() &&
        std::ranges::find(bounded.issues, NavigationQueryIssue::coverageCandidateLimit) != bounded.issues.end(),
        "Feature paging and incomplete coverage must be distinguishable");

    ChartDataset world;
    OGRLineString pathAcrossWorld;
    pathAcrossWorld.addPoint(0, 0);
    pathAcrossWorld.addPoint(100, 0);
    pathAcrossWorld.addPoint(-160, 0);
    world.features.push_back(feature("long-line", "NavigationLine", "NAVLNE", pathAcrossWorld));
    writer->replace("world", "world.000", "w-1-0", world);
    NavigationQuery spanning;
    spanning.kind = NavigationQueryKind::polyline;
    spanning.featureClass = "NAVLNE";
    spanning.points = {{-90, -1}, {0, 0}};
    require(match(queryNavigation(*store, spanning), "long-line").feature.source == "world",
            "Exact intersection lost the overlapping copy of an unwrapped line");
    std::ranges::reverse(spanning.points);
    require(match(queryNavigation(*store, spanning), "long-line").feature.source == "world",
            "Changing query direction changed the relevant world copy");

    ChartDataset ranked;
    ranked.metadata.standard = EncStandard::s101;
    ranked.metadata.depthDatum = "MLLW";
    ranked.metadata.depthUnits = "m";
    const GeoPoint centre{1, 1};
    const auto danger = [&](std::string id, double distance) {
        const auto location = geodesicDirect(centre, 0, distance);
        return feature(std::move(id), "UnderwaterAwashRock", "UWTROC", OGRPoint(location.longitude, location.latitude));
    };
    ranked.features.push_back(danger("twenty-metres", 20));
    auto farther = danger("forty-metres", 40);
    for (unsigned i = 0; i < 512; ++i) {
        farther.sourceAttributes.push_back({"extra-" + std::to_string(i), std::int64_t{i}});
    }
    ranked.features.push_back(std::move(farther));
    ranked.features.push_back(danger("five-metres", 5));

    // This lies between two GEOS buffer vertices near the true radius.
    const auto edge = geodesicDirect(centre, 1.875, 59.995);
    auto sounding = feature("near-radius-sounding", "Sounding", "Sounding", OGRPoint(edge.longitude, edge.latitude, 5.6));
    sounding.attributes.push_back({"sourceVerticalCrs", std::string{"LAT"}});
    ranked.features.push_back(std::move(sounding));
    writer->replace("ranked", "ranked.000", "r-1-0", ranked);

    NavigationQuery rankedSearch;
    rankedSearch.kind = NavigationQueryKind::nearest;
    rankedSearch.points = {centre};
    rankedSearch.radiusMetres = 60;
    rankedSearch.limit = 1;
    rankedSearch.featureClass = "UWTROC";
    rankedSearch.resources = std::make_shared<ResourceManager>(ResourceBudgets{
        .cpuBytes = 192 * 1024, .temporaryBytes = 96 * 1024});
    const auto rankedResults = queryNavigation(*store, rankedSearch);
    require(match(rankedResults, "five-metres").distanceMetres.has_value() &&
        std::ranges::find(rankedResults.issues, NavigationQueryIssue::resourcePressure) == rankedResults.issues.end(),
        "A farther candidate exhausted the heap budget before the closest one was examined");

    rankedSearch.featureClass = "Sounding";
    const auto edgeResults = queryNavigation(*store, rankedSearch);
    const auto& observation = match(edgeResults, "near-radius-sounding").chartedValues.front();
    require(observation.kind == ChartedValueKind::sounding && observation.value == 5.6 &&
        observation.datum == "LAT" && !observation.datumIsDatasetDefault,
        "The true radius or per-sounding datum was replaced by a query approximation");

    std::stop_source source;
    source.request_stop();
    const auto cancelled = queryNavigation(*store, query, source.get_token());
    require(cancelled.matches.empty() && cancelled.issues == std::vector{NavigationQueryIssue::cancelled},
            "A cancelled query returned a complete result");

    std::stop_source queuedStop;
    std::vector<std::future<NavigationQueryResult>> pending;
    const auto lockScan = store->visitSpatialCandidates({-180, -90, 180, 90}, {}, {}, 1, [](const auto&) {},
        [&](const auto&) {
            NavigationQuery request;
            request.points = {{179.9, 0.05}};
            for (unsigned i = 0; i < 25; ++i) {
                pending.push_back(queryNavigationAsync(store, request, queuedStop.get_token()));
            }
            return false;
        });
    require(lockScan.next.has_value() && pending.size() == 25, "The saturation fixture must hold the query connection");
    queuedStop.request_stop();
    std::size_t rejected{};
    for (auto& task : pending) {
        const auto result = task.get();
        rejected += std::ranges::find(result.issues, NavigationQueryIssue::queryQueueUnavailable) != result.issues.end();
    }
    require(rejected > 0, "Query saturation spawned more workers or accepted an unbounded queue");
}

} // namespace

int main(int argc,char** argv) {
    if ((argc==3 || argc==4) && std::string_view(argv[1])=="--routing-fixture") {
        const std::string_view scenario=argc==4?argv[3]:"island";
        const std::filesystem::path path=argv[2];
        if (!std::filesystem::create_directory(path)) return 2;
        if (scenario == "many-charts" || scenario == "depth-stack" || scenario == "soundings" ||
            scenario == "peninsula" || scenario == "small-island" || scenario == "detailed-island") {
            writeRoutingBenchmark(path, scenario);
            return 0;
        }
        if (scenario == "hudson") {
            FeatureStore writer(path/"features.sqlite",FeatureStore::Mode::readWrite,{.shards=4});
            writer.replace("local","test.000","hudson",hudsonBend());
            return 0;
        }
        if(scenario=="relief") writeTestRelief(path);
        const bool regional=scenario=="coastal" || scenario=="north" || scenario=="dateline" || scenario=="relief";
        FeatureStore writer(path/"features.sqlite",FeatureStore::Mode::readWrite,{.shards=regional?4U:1U});
        auto cell=coarseCell();
        cell.features.clear();
        auto box=scenario=="ocean"?rectangle(-3.,-.2,3.,.2):rectangle(-.1,-.1,.1,.1);
        if(scenario=="north") box=rectangle(-1.,79.9,1.,80.1);
        if(scenario=="dateline") box=rectangle(179.85,-.1,-179.85,.1);
        if(scenario=="coastal") box=rectangle(-3.2,-1.,3.2,1.);
        if(scenario=="relief") box=rectangle(-.4,-.3,.4,.3);
        cell.features.push_back(coverage("coverage",box));
        auto water=feature("water","DepthArea","DEPARE",box);
        water.sourceAttributes={{"DRVAL1",3.0},{"DRVAL2",10.0}};
        cell.features.push_back(water);
        if(regional){
            auto island=rectangle(-.003,-.003,.003,.003);
            if(scenario=="north") island=rectangle(-.01,79.998,.01,80.002);
            if(scenario=="dateline") island=rectangle(179.999,-.002,-179.999,.002);
            if(scenario=="relief") island=rectangle(-.01,-.02,.01,.02);
            cell.features.push_back(feature("island","LandArea","LNDARE",island));
        } else if (scenario=="island" || scenario=="tilt" || scenario=="channel") {
            auto island=rectangle(-.001,-.002,.001,.002);
            island.segmentize(.00001);
            cell.features.push_back(feature("island","LandArea","LNDARE",island));
            if(scenario=="channel")
                cell.features.push_back(feature("channel","Fairway","FAIRWY",rectangle(-.008,.0021,.008,.0036)));
        } else if (scenario=="shoal" || scenario=="tide") {
            auto shoal=feature("shoal","DepthArea","DEPARE",rectangle(-.002,-.002,.002,.002));
            shoal.sourceAttributes={{"DRVAL1",scenario=="tide"?2.:1.5},{"DRVAL2",5.}};
            cell.features.push_back(shoal);
        } else if(scenario=="wreck"){
            cell.features.push_back(feature("wreck","Wreck","WRECKS",OGRPoint(0,0)));
        } else if(scenario=="bridge"){
            OGRLineString span;
            span.addPoint(0,-.0015);
            span.addPoint(0,.0015);
            auto bridge=feature("span","SpanFixed","SpanFixed",span);
            bridge.sourceAttributes={{"verticalClearanceFixed.verticalClearanceValue",16.},
                                     {"horizontalClearanceFixed.horizontalClearanceValue",335.}};
            cell.features.push_back(bridge);
        } else if(scenario=="gap"){
            cell.features.push_back(coverage("missing",rectangle(.004,-.02,.02,.02),2));
        } else if(scenario=="narrow") {
            cell.features.push_back(feature("bank-n","LandArea","LNDARE",rectangle(-.00065,.000045,.00065,.0003)));
            cell.features.push_back(feature("bank-s","LandArea","LNDARE",rectangle(-.00065,-.0003,.00065,-.000045)));
        } else if(scenario!="ocean" && scenario!="turn")return 2;
        writer.replace("local","test.000","fixture-v2-"+std::string(scenario),cell);
        return 0;
    }
    auto directory = (std::filesystem::temp_directory_path() / "navigation-queries-XXXXXX").string();
    if (!mkdtemp(directory.data())) return 1;
    int code = 0;
    try {
        testParallelRouteMetadata(std::filesystem::path(directory) / "parallel.sqlite");
        testRoutingShards(std::filesystem::path(directory)/"shards");
        testRoutingPacks(std::filesystem::path(directory)/"cross");
        testRoutingStoreIntegrity(std::filesystem::path(directory)/"pack-integrity");
        testOverviewReferral(std::filesystem::path(directory) / "overview.sqlite");
        testChartedCrossings(std::filesystem::path(directory) / "crossings.sqlite");
        testOptionalDepths(std::filesystem::path(directory) / "depths.sqlite");
        testLongDetour(std::filesystem::path(directory) / "detour.sqlite");
        testBankBesideCorridor(std::filesystem::path(directory) / "bank.sqlite");
        testMooringsInChannel(std::filesystem::path(directory) / "moorings.sqlite");
        testDistantStrait(std::filesystem::path(directory) / "strait.sqlite");
        testCanalBetweenLakes(std::filesystem::path(directory) / "canal.sqlite");
        testDamagedPositions(std::filesystem::path(directory) / "damaged.sqlite");
        testClosedCanal(std::filesystem::path(directory) / "closed-canal.sqlite");
        testOpenWater(std::filesystem::path(directory) / "open-water.sqlite");
        testRoutingModes(std::filesystem::path(directory) / "routing-modes.sqlite");
        testAlternatives(std::filesystem::path(directory) / "alternatives.sqlite");
        testOverviewBridge(std::filesystem::path(directory) / "overview-bridge.sqlite");
        testDateLineDetour(std::filesystem::path(directory) / "meridian.sqlite");
        testOverlappingLand(std::filesystem::path(directory) / "overlap.sqlite");
        testWideCorridor(std::filesystem::path(directory) / "wide.sqlite");
        testPolarPassage(std::filesystem::path(directory) / "pole.sqlite");
        testInterruptedOutlines(std::filesystem::path(directory) / "outlines.sqlite");
        testDetailedShore(std::filesystem::path(directory) / "shore.sqlite");
        testNearbyWater(std::filesystem::path(directory) / "berth.sqlite");
        testRecommendedTrack(std::filesystem::path(directory) / "track.sqlite");
        testRouting(std::filesystem::path(directory) / "routing-test.sqlite");
        testGeographicSummary(std::filesystem::path(directory) / "channel.sqlite");
        testStableSpatialPages(std::filesystem::path(directory) / "pages.sqlite");
        run(std::filesystem::path(directory) / "features.sqlite");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        code = 1;
    }
    std::filesystem::remove_all(directory);
    return code;
}

