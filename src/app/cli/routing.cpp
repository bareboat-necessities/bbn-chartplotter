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
} // namespace
int routeCommand(int argc, char **argv) {
    EngineOptions options;
    options.network.offline = true;
    RoutingProfile p;
    std::string input, report;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (++i == argc)
            throw std::invalid_argument("Missing routing option value");
        std::string value = argv[i];
        if (arg == "--validate-route")
            input = value;
        else if (arg == "--route-report")
            report = value;
        else if (arg == "--cache-dir")
            options.storage.cacheDirectory = value;
        else if (arg == "--feature-db")
            options.storage.featureDatabase = value;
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
    auto run = [&] {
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
    for (auto &issue : r.issues)
        json["issues"].push_back(issue.reason);
    for (auto &s : r.sources)
        json["sources"].push_back(
            {{"cell", s.cell}, {"fingerprint", s.fingerprint}, {"edition", s.edition}, {"update", s.update}});
    if (r.hasValidatedRoute()) {
        auto &route = r.preferred();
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
