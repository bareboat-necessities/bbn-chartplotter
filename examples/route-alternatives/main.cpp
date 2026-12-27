#include "../routing-example.hpp"
using namespace example;
int main(int argc, char **argv) try {
    Plan p(argc, argv);
    p.request.alternatives = 3;
    return show(p.engine->routing().calculate(p.request));
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
