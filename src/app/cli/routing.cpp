#include <chart_api/chart/chartplotter.hpp>
#include <chart_api/chart/radius.hpp>
#include <nlohmann/json.hpp>
#include <charconv>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace chart_api::chart;
double number(std::string_view s) {
    double d{};
    auto end = s.data() + s.size();
    auto r = std::from_chars(s.data(), end, d);
    if (r.ec != std::errc{} || r.ptr != end || !std::isfinite(d))
        throw std::invalid_argument("Invalid routing number");
    return d;
}
UtcTime utc(std::string_view s) {
    long long seconds{};
    auto end = s.data() + s.size();
    auto parsed = std::from_chars(s.data(), end, seconds);
    if (parsed.ec != std::errc{} || parsed.ptr != end || seconds < 0 || seconds > 7258118400LL)
        throw std::invalid_argument("Expected UTC Unix seconds through 2200");
    return UtcTime{std::chrono::seconds(seconds)};
}
GeoPosition position(std::string_view arg) {
    auto sep = arg.find(',');
    if (sep == arg.npos)
        throw std::invalid_argument("Expected longitude,latitude");
    return {number(arg.substr(sep + 1)), number(arg.substr(0, sep))};
}
} // namespace
int routeCommand(int argc, char **argv) {
    EngineOptions options;
    options.network.offline = true;
    RoutingRequest request;
    std::optional<GeoBounds> prepare;
    auto &p = request.vessel;
    bool explicitVessel = false, explicitMode = false, activate = false;
    bool from = false, to = false, offline = false;
    PassageConditions conditions;
    std::optional<UtcTime> until;
    std::string input, report, output, profile, saveProfile;
    std::string_view action = argv[1];
    bool bulk = action == "--prepare-routing-cached" ||
                (action == "--prepare-routing" && (argc == 2 || std::string_view(argv[2]).starts_with("--"))),
         status = action == "--routing-status" || action == "--verify-routing";
    for (int i = bulk || status ? 2 : 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--activate-vessel-profile") {
            activate = true;
            continue;
        }
        explicitVessel |= (arg.starts_with("--minimum-") && arg != "--minimum-water-level") ||
                          arg == "--cross-track-limit" || arg.ends_with("-uncertainty") || arg.ends_with("-allowance");
        explicitMode |= arg == "--routing-mode";
        if (arg == "--accept-noaa-enc") {
            request.acceptNoaaAgreement = true;
            continue;
        }
        if (arg == "--offline") {
            offline = true;
            options.network.offline = true;
            continue;
        }
        if (++i == argc)
            throw std::invalid_argument("Missing routing option value");
        std::string value = argv[i];
        if (arg == "--prepare-routing-radius") {
            auto sep = value.rfind(',');
            if (sep == value.npos)
                throw std::invalid_argument("Expected longitude,latitude,radiusNM");
            auto center = position(value.substr(0, sep));
            auto b =
                ::chart::app::radiusSelectionFor(center.longitude, center.latitude, number(value.substr(sep + 1)), arg)
                    .bounds;
            prepare = GeoBounds{b.west, b.south, b.east, b.north};
        } else if (arg == "--departure-utc")
            request.departure = utc(value);
        else if (arg == "--conditions-until-utc")
            until = utc(value);
        else if (arg == "--sounding-datum")
            conditions.soundingDatum = value;
        else if (arg == "--clearance-datum")
            conditions.clearanceDatum = value;
        else if (arg == "--minimum-water-level") {
            conditions.minimumWaterLevelMeters = number(value);
            request.accountForTides = true;
        } else if (arg == "--maximum-crossing-level") {
            conditions.maximumLevelAtCrossingsMeters = number(value);
            request.accountForTides = true;
        } else if (arg == "--current-east") {
            conditions.eastCurrentMetersPerSecond = number(value);
            request.accountForCurrents = true;
        } else if (arg == "--current-north") {
            conditions.northCurrentMetersPerSecond = number(value);
            request.accountForCurrents = true;
        } else if (arg == "--cruising-speed")
            p.cruisingSpeedKnots = number(value);
        else if (arg == "--prepare-routing") {
            auto first = value.find(',');
            auto sep = first == value.npos ? value.npos : value.find(',', first + 1);
            if (sep == value.npos)
                throw std::invalid_argument("Expected west,south,east,north");
            auto sw = position(value.substr(0, sep)), ne = position(value.substr(sep + 1));
            prepare = GeoBounds{sw.longitude, sw.latitude, ne.longitude, ne.latitude};
        } else if (arg == "--validate-route")
            input = value;
        else if (arg == "--route-from") {
            request.start = position(value);
            from = true;
        } else if (arg == "--route-to") {
            request.destination = position(value);
            to = true;
        } else if (arg == "--route-via")
            request.via.push_back(position(value));
        else if (arg == "--route-export")
            output = value;
        else if (arg == "--route-alternatives") {
            double count = number(value);
            if (count < 1 || count > 5 || std::floor(count) != count)
                throw std::invalid_argument("Expected 1-5 alternatives");
            request.alternatives = static_cast<unsigned>(count);
        } else if (arg == "--routing-visibility-vertices" || arg == "--routing-edge-budget" ||
                   arg == "--routing-portal-budget") {
            auto v = number(value);
            if (!(v > 0 && v <= 10000000 && std::floor(v) == v))
                throw std::invalid_argument("Expected positive integer budget");
            if (arg == "--routing-edge-budget")
                request.edgeBudget = static_cast<unsigned>(v);
            else if (arg == "--routing-portal-budget")
                request.portalBudget = static_cast<unsigned>(v);
            else
                request.visibilityVertexBudget = static_cast<unsigned>(v);
        } else if (arg == "--routing-algorithm") {
            if (value == "dijkstra")
                request.algorithm = RoutingAlgorithm::dijkstra;
            else if (value != "astar")
                throw std::invalid_argument("Expected astar or dijkstra");
        } else if (arg == "--routing-mode") {
            if (value == "shortestDistance")
                request.mode = RoutingMode::shortestDistance;
            else if (value == "fewestTurns")
                request.mode = RoutingMode::fewestTurns;
            else if (value == "preferredChannels")
                request.mode = RoutingMode::preferredChannels;
            else if (value == "greatestClearance")
                request.mode = RoutingMode::greatestClearance;
            else if (value == "fastestPassage")
                request.mode = RoutingMode::fastestPassage;
            else if (value == "avoidOpeningBridges")
                request.mode = RoutingMode::avoidOpeningBridges;
            else if (value == "avoidLocks")
                request.mode = RoutingMode::avoidLocks;
            else if (value == "minimumWaitingTime")
                request.mode = RoutingMode::minimumWaitingTime;
            else if (value != "balanced")
                throw std::invalid_argument("Unknown routing mode");
        } else if (arg == "--minimum-turning-radius")
            p.minimumTurningRadiusMeters = number(value);
        else if (arg == "--route-report")
            report = value;
        else if (arg == "--packs-dir")
            options.storage.packDirectory = value;
        else if (arg == "--routing-data") {
            if (value == "installedOnly")
                request.dataPolicy = RoutingDataPolicy::installedOnly;
            else if (value == "localCacheOnly")
                request.dataPolicy = RoutingDataPolicy::localCacheOnly;
            else if (value == "acquireMissing")
                request.dataPolicy = RoutingDataPolicy::acquireMissing;
            else if (value == "refreshAndAcquire")
                request.dataPolicy = RoutingDataPolicy::refreshAndAcquire;
            else if (value != "allAvailable")
                throw std::invalid_argument("Unknown offline routing data policy");
        } else if (arg == "--cache-dir")
            options.storage.cacheDirectory = value;
        else if (arg == "--disk-cache-mib") {
            const auto limit = number(value);
            if (limit < 32 || limit > 8192 || limit != std::floor(limit))
                throw std::invalid_argument("Expected a disk budget of 32 to 8192 MiB");
            options.storage.diskCacheMiB = static_cast<unsigned>(limit);
        }
        else if (arg == "--feature-db")
            options.storage.featureDatabase = value;
        else if (arg == "--vessel-profile")
            profile = value;
        else if (arg == "--save-vessel-profile")
            saveProfile = value;
        else if (arg == "--vessel-draft")
            p.draftMeters = number(value);
        else if (arg == "--vessel-air-draft")
            p.airDraftMeters = number(value);
        else if (arg == "--vessel-length")
            p.lengthMeters = number(value);
        else if (arg == "--vessel-beam")
            p.beamMeters = number(value);
        else if (arg == "--minimum-ukc")
            p.minimumUnderKeelClearanceMeters = number(value);
        else if (arg == "--minimum-overhead-clearance")
            p.minimumOverheadClearanceMeters = number(value);
        else if (arg == "--minimum-lateral-clearance")
            p.minimumLateralClearanceMeters = number(value);
        else if (arg == "--position-uncertainty")
            p.horizontalPositionUncertaintyMeters = number(value);
        else if (arg == "--chart-position-uncertainty")
            p.chartPositionUncertaintyMeters = number(value);
        else if (arg == "--depth-uncertainty")
            p.depthUncertaintyMeters = number(value);
        else if (arg == "--height-uncertainty")
            p.heightUncertaintyMeters = number(value);
        else if (arg == "--squat-allowance")
            p.squatAllowanceMeters = number(value);
        else if (arg == "--motion-allowance")
            p.motionAllowanceMeters = number(value);
        else if (arg == "--cross-track-limit")
            p.crossTrackLimitMeters = number(value);
        else
            throw std::invalid_argument("Unknown routing option " + std::string(arg));
    }
    if (request.dataPolicy == RoutingDataPolicy::acquireMissing ||
        request.dataPolicy == RoutingDataPolicy::refreshAndAcquire)
        options.network.offline = offline;
    if (!input.empty() && (request.dataPolicy == RoutingDataPolicy::acquireMissing ||
                           request.dataPolicy == RoutingDataPolicy::refreshAndAcquire))
        throw std::invalid_argument("Prepare charts before GPX validation");
    if (request.accountForTides || request.accountForCurrents || until) {
        if (!request.departure || !until || *until <= *request.departure)
            throw std::invalid_argument("Specify --departure-utc and --conditions-until-utc");
        conditions.from = *request.departure;
        conditions.until = *until;
        request.conditions = conditions;
    }
    auto made = Engine::create(options);
    if (!made)
        throw std::runtime_error(made.error().message);
    auto engine = std::move(made).value();
    auto started = engine->start();
    if (!started)
        throw std::runtime_error(started.error().message);
    if (status) {
        auto info = engine->routing().indexStatus(action == "--verify-routing");
        if (!info)
            throw std::runtime_error(info.error().message);
        std::cout << nlohmann::json{{"bytes", info.value().bytes}, {"outlines", info.value().outlines}, {"triangles", info.value().triangles}}.dump() << '\n'
                  << std::flush;
        return std::cout ? 0 : 1;
    }
    if (bulk || prepare) {
        auto op = bulk ? engine->routing().prepareCached() : engine->routing().prepare(*prepare);
        if (!op)
            throw std::runtime_error(op.error().message);
        auto done = op.value().wait();
        if (!done)
            throw std::runtime_error(done.error().message);
        return 0;
    }
    explicitVessel |= p != RoutingProfile{};
    if (!profile.empty() && explicitVessel)
        throw std::invalid_argument("Use either profile or explicit vessel settings");
    if (!explicitVessel) {
        auto loaded = profile.empty() ? engine->routing().effectiveProfile() : engine->routing().profile(profile);
        if (!loaded)
            throw std::runtime_error(loaded.error().message);
        p = loaded.value();
        if (!explicitMode)
            request.mode = p.preferredMode;
    }
    if (!saveProfile.empty()) {
        p.preferredMode = request.mode;
        auto saved = engine->routing().saveProfile(saveProfile, p);
        if (!saved)
            throw std::runtime_error(saved.error().message);
    }
    if (activate) {
        auto selected = engine->routing().setActiveProfile(saveProfile.empty() ? profile : saveProfile);
        if (!selected)
            throw std::runtime_error(selected.error().message);
        p = engine->routing().effectiveProfile().value();
    }
    auto run = [&] {
        if (from && to && input.empty())
            return engine->routing().calculate(request);
        if (input.empty() || from || to || !request.via.empty())
            throw std::invalid_argument("Specify a GPX route or both endpoints");
        std::ifstream file(input, std::ios::binary | std::ios::ate);
        auto size = file.tellg();
        if (size < 0 || size > (8 << 20))
            throw std::runtime_error("Cannot open GPX or file too large");
        std::string content(static_cast<size_t>(size), ' ');
        if (!file.seekg(0).read(content.data(), size))
            throw std::runtime_error("Cannot read GPX");
        auto points = readRouteGpx(content);
        if (!points)
            throw std::invalid_argument(points.error().message);
        return engine->routing().validatePassage(std::move(points).value(), request);
    };
    auto result = run().waitForResult();
    if (!result)
        throw std::runtime_error(result.error().message);
    auto &r = *result.value();
    nlohmann::json json = {{"validated", r.hasValidatedRoute()}, {"status", int(r.status)}};
    json["profile"] = {{"name", p.name}, {"revision", p.revision},
                       {"lengthMeters", p.lengthMeters.value_or(0)}, {"beamMeters", p.beamMeters.value_or(0)},
                       {"draftMeters", p.draftMeters.value_or(0)}, {"airDraftMeters", p.airDraftMeters.value_or(0)},
                       {"minimumUKC", p.minimumUnderKeelClearanceMeters},
                       {"motionMeters", p.motionAllowanceMeters}, {"squatMeters", p.squatAllowanceMeters},
                       {"positionErrorMeters", p.horizontalPositionUncertaintyMeters},
                       {"chartErrorMeters", p.chartPositionUncertaintyMeters},
                       {"heightErrorMeters", p.heightUncertaintyMeters}, {"depthErrorMeters", p.depthUncertaintyMeters},
                       {"minimumOverhead", p.minimumOverheadClearanceMeters},
                       {"minimumLateral", p.minimumLateralClearanceMeters},
                       {"crossTrackLimit", p.crossTrackLimitMeters},
                       {"turningRadius", p.minimumTurningRadiusMeters}};
    json["statistics"] = {{"graphVertices", r.statistics.graphVertices},
                          {"visibilityTests", r.statistics.visibilityTests},
                          {"meshTriangles", r.statistics.meshTriangles},
                          {"searchExpansions", r.statistics.searchExpansions},
                          {"searchRegions", r.statistics.regions},
                          {"validationPasses", r.statistics.validationPasses},
                          {"calculationMilliseconds", r.statistics.elapsed.count()}};
    for (auto g : r.unverifiedSketch)
        json["unverifiedSketchLonLat"].push_back({g.longitude, g.latitude});
    for (auto g : r.gaps)
        json["gapsLonLat"].push_back({g.longitude, g.latitude});
    const auto described = [](const RouteIssue &issue) {
        nlohmann::json diagnostic = {{"reason", issue.reason}, {"status", int(issue.status)}};
        if (!issue.datum.empty())
            diagnostic["datum"] = issue.datum;
        if (issue.requiredMeters)
            diagnostic["requiredMeters"] = *issue.requiredMeters;
        if (issue.availableMeters)
            diagnostic["availableMeters"] = *issue.availableMeters;
        if (issue.uncertaintyMeters)
            diagnostic["uncertaintyMeters"] = *issue.uncertaintyMeters;
        if (issue.endpointRadiusMeters)
            diagnostic["endpointRadiusMeters"] = *issue.endpointRadiusMeters;
        if (issue.featureDistanceMeters)
            diagnostic["featureDistanceMeters"] = *issue.featureDistanceMeters;
        if (issue.leg)
            diagnostic["leg"] = *issue.leg;
        if (issue.position)
            diagnostic["lonLat"] = {issue.position->longitude, issue.position->latitude};
        if (issue.chart) {
            diagnostic["cell"] = issue.chart->cell;
            diagnostic["edition"] = issue.chart->edition;
            diagnostic["update"] = issue.chart->update;
        }
        if (issue.feature) {
            diagnostic["source"] = issue.feature->source;
            diagnostic["member"] = issue.feature->member;
            diagnostic["feature"] = issue.feature->sourceId;
            diagnostic["class"] = issue.feature->type;
            diagnostic["fingerprint"] = issue.feature->fingerprint;
        }
        if (!issue.name.empty())
            diagnostic["name"] = issue.name;
        if (!issue.note.empty())
            diagnostic["note"] = issue.note;
        return diagnostic;
    };
    for (auto &issue : r.issues)
        json["issues"].push_back(described(issue));
    for (auto &place : r.nearbyWater)
        json["nearbyWater"].push_back({{"point", place.point},
                                       {"lonLat", {place.position.longitude, place.position.latitude}},
                                       {"distanceMeters", place.distanceMeters}});
    for (auto &s : r.sources)
        json["sources"].push_back({{"cell", s.cell},
                                   {"fingerprint", s.fingerprint},
                                   {"edition", s.edition},
                                   {"update", s.update},
                                   {"producer", s.producer},
                                   {"source", s.source},
                                   {"member", s.member},
                                   {"datum", s.datum},
                                   {"units", s.units},
                                   {"scale", s.scale}});
    if (r.hasValidatedRoute()) {
        auto &route = r.preferred();
        if (!output.empty()) {
            const auto xml = writeRouteGpx(route);
            const auto points = readRouteGpx(xml);
            if (!points || points.value() != route.waypoints)
                throw std::runtime_error("Cannot round-trip route through GPX");
            std::ofstream gpx(output);
            gpx.exceptions(std::ios::badbit | std::ios::failbit);
            gpx << xml;
            gpx.close();
        }
        for (auto &candidate : r.candidates) {
            nlohmann::json item = {{"distanceNM", candidate.distanceNauticalMiles}};
            for (auto &decision : candidate.overviewReplacements)
                for (auto &id : decision.features)
                    item["overviewReplacements"].push_back(
                        {{"source", id.source},
                         {"fingerprint", id.fingerprint},
                         {"class", id.type},
                         {"feature", id.sourceId},
                         {"detailedCell", decision.detailedChart.cell},
                         {"detailedFingerprint", decision.detailedChart.fingerprint}});
            for (auto &note : candidate.advisories)
                item["advisories"].push_back(described(note));
            if (candidate.duration)
                item["durationSeconds"] = candidate.duration->count();
            if (candidate.estimatedArrival)
                item["arrivalUtc"] =
                    std::chrono::duration_cast<std::chrono::seconds>(candidate.estimatedArrival->time_since_epoch())
                        .count();
            for (auto &span : candidate.crossings)
                item["crossings"].push_back({{"feature", span.feature.sourceId},
                                             {"heightMeters", span.availableHeightMeters},
                                             {"reference", span.clearanceDatum}});
            item["radiusMeters"] = candidate.corridorRadiusMeters;
            if (!candidate.sweepAxis.empty()) {
                item["sweepRadiiMeters"] = candidate.sweepRadiiMeters;
                for (auto point : candidate.sweepAxis)
                    item["sweepAxisLonLat"].push_back({point.longitude, point.latitude});
            }
            item["minimumUKCMeters"] = candidate.minimumUnderKeelClearanceMeters.value();
            for (auto &leg : candidate.legs) {
                nlohmann::json section = {{"distanceNM", leg.distanceNauticalMiles},
                                          {"bearingTrue", leg.bearingTrue},
                                          {"depthMeters", leg.minimumAvailableDepthMeters.value()},
                                          {"minimumUKCMeters", leg.minimumUnderKeelClearanceMeters.value()}};
                if (leg.minimumChartedDepthMeters)
                    section["chartedDepthMeters"] = *leg.minimumChartedDepthMeters;
                if (leg.minimumPassageWidthMeters)
                    section["passageWidthMeters"] = *leg.minimumPassageWidthMeters;
                if (leg.speedOverGroundKnots)
                    section["speedOverGroundKnots"] = *leg.speedOverGroundKnots;
                if (leg.estimatedArrival)
                    section["arrivalUtc"] =
                        std::chrono::duration_cast<std::chrono::seconds>(leg.estimatedArrival->time_since_epoch())
                            .count();
                for (auto &source : leg.sources)
                    section["sourceFingerprints"].push_back(source.fingerprint);
                if (leg.minimumOverheadClearanceMeters)
                    section["minimumOverheadMeters"] = *leg.minimumOverheadClearanceMeters;
                for (auto &source : leg.sources)
                    section["cells"].push_back(source.cell);
                item["legs"].push_back(std::move(section));
            }
            for (auto point : candidate.waypoints)
                item["lonLat"].push_back({point.longitude, point.latitude});
            json["candidates"].push_back(std::move(item));
        }
        json["distanceNM"] = route.distanceNauticalMiles;
        json["minimumWaterDepthMeters"] = route.minimumWaterDepthMeters.value();
        for (auto pt : route.waypoints)
            json["lonLat"].push_back({pt.longitude, pt.latitude});
    }
    if (report.empty()) {
        if (!(std::cout << json.dump(2) << '\n' << std::flush))
            throw std::runtime_error("Cannot write route report to stdout");
    } else {
        std::ofstream out(report);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out << json.dump(2) << '\n';
        out.close();
    }
    return r.hasValidatedRoute() ? 0 : 3;
}
