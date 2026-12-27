#include "../routing-example.hpp"
using namespace example;
int main(int argc, char **argv) try {
    Plan p(argc, argv);
    // Use a previously confirmed vessel or the explicit example profile.
    auto active = p.engine->routing().activeProfile();
    if (!active && active.error().code == ErrorCode::unavailable)
        return show(p.engine->routing().calculate(p.request));
    return show(p.engine->routing().calculate(p.request.start, p.request.destination));
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
