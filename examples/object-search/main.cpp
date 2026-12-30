#include <chart_api/chart/chartplotter.hpp>
#include <iostream>
#include <stdexcept>

using namespace chart_api::chart;

int main(int argc, char** argv) try {
    if (argc != 4)
        throw std::invalid_argument("Usage: object-search CACHE_DIRECTORY LATITUDE LONGITUDE");
    EngineOptions options;
    options.network.offline = true;
    options.storage.cacheDirectory = argv[1];
    auto created = Engine::create(options);
    if (!created)
        throw std::runtime_error(created.error().message);
    auto engine = std::move(created).value();
    engine->start().value();

    ObjectRequest request;
    request.near = {std::stod(argv[2]), std::stod(argv[3])};
    request.kinds = objectKinds(ObjectCategory::lights);
    request.radiusMeters = 10 * 1852;
    auto submitted = engine->queries().findObjectsAsync(std::move(request));
    if (!submitted)
        throw std::runtime_error(submitted.error().message);
    auto& task = submitted.value();
    // A GUI can instead collect the result on QueryCompleted or QueryFailed.
    if (auto done = task.operation.wait(); !done)
        throw std::runtime_error(done.error().message);
    auto found = task.result().value();
    for (const auto& light : found->objects) {
        std::cout << light.distanceMeters << " m  " << light.feature.name << "  " << light.light;
        if (auto detail = engine->queries().feature(light.feature.id))
            std::cout << "  " << detail.value().chart.cell;
        std::cout << '\n';
    }
    if (found->more)
        std::cerr << "Additional matches omitted\n";
    if (found->incomplete)
        std::cerr << "Some charts could not be read\n";
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
