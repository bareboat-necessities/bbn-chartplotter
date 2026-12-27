#include "../routing-example.hpp"
using namespace example;
int main(int argc, char **argv) try {
    Plan p(argc, argv, true);
    return show(p.engine->routing().calculate(p.request.start, p.request.destination, p.request.vessel));
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
