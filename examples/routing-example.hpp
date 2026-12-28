#pragma once
#include <chart_api/chart/chartplotter.hpp>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace example {
using namespace chart_api::chart;
struct Plan {
    std::unique_ptr<Engine> engine;
    RoutingRequest request;
    Plan(int argc, char **argv, bool database = false, bool packs = false) {
        if (argc < 6)
            throw std::invalid_argument("Expected path start-lon start-lat end-lon end-lat");
        EngineOptions options;
        options.network.offline = true;
        if (database)
            options.storage.featureDatabase = argv[1];
        else if (packs)
            options.storage.packDirectory = argv[1];
        else
            options.storage.cacheDirectory = argv[1];
        auto created = Engine::create(options);
        if (!created)
            throw std::runtime_error(created.error().message);
        engine = std::move(created).value();
        auto started = engine->start();
        if (!started)
            throw std::runtime_error(started.error().message);
        request.start = {std::stod(argv[3]), std::stod(argv[2])};
        request.destination = {std::stod(argv[5]), std::stod(argv[4])};
        request.vessel = {.lengthMeters = 10,
                          .beamMeters = 3,
                          .draftMeters = 2,
                          .airDraftMeters = 14,
                          .minimumUnderKeelClearanceMeters = .5,
                          .cruisingSpeedKnots = 6};
    }
    ~Plan() { engine->shutdown(); }
};
int show(RoutingTask task) {
    auto result = task.waitForResult();
    if (!result)
        throw std::runtime_error(result.error().message);
    for (auto &issue : result.value()->issues) {
        std::cerr << issue.reason;
        if (issue.feature)
            std::cerr << " (" << issue.feature->type << ' ' << issue.feature->sourceId << ')';
        std::cerr << '\n';
    }
    for (auto &route : result.value()->candidates) {
        std::cout << route.distanceNauticalMiles << " NM, " << route.minimumUnderKeelClearanceMeters.value()
                  << " m UKC\n";
        for (auto p : route.waypoints)
            std::cout << p.longitude << ',' << p.latitude << '\n';
    }
    return result.value()->hasValidatedRoute() ? 0 : 3;
}
} // namespace example
