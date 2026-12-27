#include "../routing-example.hpp"
using namespace example;
int main(int argc, char **argv) try {
    Plan p(argc, argv);
    auto &v = p.request.vessel;
    Vessel vessel;
    vessel.lengthMeters = v.lengthMeters;
    vessel.beamMeters = v.beamMeters;
    vessel.draftMeters = v.draftMeters;
    vessel.airDraftMeters = v.airDraftMeters;
    p.engine->navigation().setVessel(vessel).value();
    return show(p.engine->routing().calculate(p.request.start, p.request.destination));
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
