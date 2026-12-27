#include "../routing-example.hpp"
using namespace example;
int main(int argc, char **argv) try {
    Plan p(argc, argv);
    if (argc != 8)
        throw std::invalid_argument("Append sounding datum and minimum tide in metres for next hour");
    p.request.departure = std::chrono::system_clock::now();
    p.request.accountForTides = true;
    PassageConditions water;
    water.from = *p.request.departure;
    water.until = water.from + std::chrono::hours(1);
    water.soundingDatum = argv[6];
    water.minimumWaterLevelMeters = std::stod(argv[7]);
    p.request.conditions = water;
    return show(p.engine->routing().calculate(p.request));
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
