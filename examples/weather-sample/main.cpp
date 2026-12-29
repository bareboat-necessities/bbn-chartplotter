#include <chart_api/chart/engine.hpp>
#include <iostream>
#include <stdexcept>

using namespace chart_api::chart;

void require(Result<void> r) {
    if (!r) throw std::runtime_error(r.error().message);
}

int main(int argc, char** argv) try {
    if (argc != 4) throw std::invalid_argument("Usage: weather-sample FILE LAT LON");
    auto engine = std::move(Engine::create()).value();
    require(engine->start());
    auto& weather = engine->weather();
    require(weather.open(argv[1]));
    require(weather.wait()); // Blocking is appropriate in this console program.
    for (auto value : weather.sample({std::stod(argv[2]), std::stod(argv[3])})) {
        auto scale = weatherScale(value.field);
        std::cout << scale.name << " " << value.value << " " << scale.unit;
        if (value.directionTrue) std::cout << " " << *value.directionTrue << "°T";
        std::cout << '\n';
    }
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
