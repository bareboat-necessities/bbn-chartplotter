#include <bbn/chart/chartplotter.hpp>
#include <nlohmann/json.hpp>
#include <charconv>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace bbn::chart;
double number(std::string_view s) {
    double d{};
    auto end = s.data() + s.size();
    auto r = std::from_chars(s.data(), end, d);
    if (r.ec != std::errc{} || r.ptr != end || !std::isfinite(d))
        throw std::invalid_argument("Invalid routing number");
    return d;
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
    bool from = false, to = false;
    std::string input, report, output, profile, saveProfile;
    std::string_view action = argv[1];
    bool bulk = action == "--prepare-routing-cached",
         status = action == "--routing-status" || action == "--verify-routing";
    for (int i = bulk || status ? 2 : 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--offline") {
            options.network.offline = true;
            continue;
        }
        if (++i == argc)
            throw std::invalid_argument("Missing routing option value");
        std::string value = argv[i];
        if (arg == "--prepare-routing") {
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
        } else if (arg == "--routing-mode") {
            if (value == "shortestDistance")
                request.mode = RoutingMode::shortestDistance;
            else if (value == "fewestTurns")
                request.mode = RoutingMode::fewestTurns;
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
            else if (value != "allAvailable")
                throw std::invalid_argument("Unknown offline routing data policy");
        } else if (arg == "--cache-dir")
            options.storage.cacheDirectory = value;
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
        else
            throw std::invalid_argument("Unknown routing option " + std::string(arg));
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
        std::cout << nlohmann::json{{"bytes", info.value().bytes}, {"outlines", info.value().outlines}}.dump() << '\n';
        return 0;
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
    if (!profile.empty()) {
        if (p.lengthMeters || p.draftMeters || p.airDraftMeters || p.beamMeters || p.minimumTurningRadiusMeters ||
            p.minimumUnderKeelClearanceMeters || p.minimumOverheadClearanceMeters || p.minimumLateralClearanceMeters)
            throw std::invalid_argument("Use either profile or explicit vessel settings");
        auto loaded = engine->routing().profile(profile);
        if (!loaded)
            throw std::runtime_error(loaded.error().message);
        p = loaded.value();
    }
    if (!saveProfile.empty()) {
        auto saved = engine->routing().saveProfile(saveProfile, p);
        if (!saved)
            throw std::runtime_error(saved.error().message);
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
        return engine->routing().validate(std::move(points).value(), p);
    };
    auto result = run().waitForResult();
    if (!result)
        throw std::runtime_error(result.error().message);
    auto &r = *result.value();
    nlohmann::json json = {{"validated", r.hasValidatedRoute()}, {"status", int(r.status)}};
    json["statistics"] = {{"graphVertices", r.statistics.graphVertices},
                          {"visibilityTests", r.statistics.visibilityTests},
                          {"searchRegions", r.statistics.regions},
                          {"validationPasses", r.statistics.validationPasses},
                          {"calculationMilliseconds", r.statistics.elapsed.count()}};
    for (auto &issue : r.issues) {
        nlohmann::json diagnostic = {{"reason", issue.reason}, {"status", int(issue.status)}};
        if (issue.feature) {
            diagnostic["feature"] = issue.feature->sourceId;
            diagnostic["class"] = issue.feature->type;
            diagnostic["fingerprint"] = issue.feature->fingerprint;
        }
        json["issues"].push_back(std::move(diagnostic));
    }
    for (auto &s : r.sources)
        json["sources"].push_back(
            {{"cell", s.cell}, {"fingerprint", s.fingerprint}, {"edition", s.edition}, {"update", s.update}});
    if (r.hasValidatedRoute()) {
        auto &route = r.preferred();
        if (!output.empty()) {
            std::ofstream gpx(output);
            gpx.exceptions(std::ios::badbit | std::ios::failbit);
            gpx << writeRouteGpx(route);
            gpx.close();
        }
        for (auto &candidate : r.candidates) {
            nlohmann::json item = {{"distanceNM", candidate.distanceNauticalMiles}};
            item["radiusMeters"] = candidate.corridorRadiusMeters;
            item["minimumUKCMeters"] = candidate.minimumUnderKeelClearanceMeters.value();
            for (auto &leg : candidate.legs) {
                nlohmann::json section = {{"distanceNM", leg.distanceNauticalMiles},
                                          {"bearingTrue", leg.bearingTrue},
                                          {"depthMeters", leg.minimumAvailableDepthMeters.value()},
                                          {"minimumUKCMeters", leg.minimumUnderKeelClearanceMeters.value()}};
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
    if (report.empty())
        std::cout << json.dump(2) << '\n';
    else {
        std::ofstream out(report);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out << json.dump(2) << '\n';
        out.close();
    }
    return r.hasValidatedRoute() ? 0 : 3;
}
