#include <chart_api/chart/chartplotter.hpp>
#include <iostream>
using namespace chart_api::chart;
int main() {
    auto e = Engine::create().value();
    auto ready = e->events().subscribe<EngineStarted>([&](auto&) { e->actions().zoomIn(); });
    auto moved = e->events().subscribe<ViewChanged>(
        [](auto& change) { std::cout << change.view.metersPerPixel << " projected m/px\n"; });
    e->start().value();
    e->processEvents();
    e->processEvents();
    moved.disconnect();
}
