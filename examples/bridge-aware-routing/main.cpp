#include "../routing-example.hpp"
using namespace example;
int main(int argc, char **argv) try {
    Plan p(argc, argv);
    if (argc != 7)
        throw std::invalid_argument("Append air draft in metres");
    p.request.vessel.airDraftMeters = std::stod(argv[6]);
    p.request.vessel.minimumOverheadClearanceMeters = 1;
    return show(p.engine->routing().calculate(p.request));
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
