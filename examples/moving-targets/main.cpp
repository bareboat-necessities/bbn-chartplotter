#include <chart_api/chart/chartplotter.hpp>
#include <iostream>
using namespace chart_api::chart;
int main() {
    auto e = Engine::create().value();
    e->start().value();
    auto& graphics = e->overlays();
    auto group = graphics.createGroup("Simulated traffic").value();
    std::vector<OverlayId> targets;
    for (int i = 0; i < 1000; ++i)
        targets.push_back(graphics.add(group, {.geometry = OverlaySymbol{{-74, 40}}}).value());
    for (int tick = 0; tick < 100; ++tick) {
        MovingTargets batch;
        for (unsigned i = 0; i < targets.size(); ++i)
            batch.update(targets[i], {40 + i * .001, -74 + tick * .0001}, 90);
        graphics.submit(std::move(batch)).value();
        e->rendering().update().value();
        e->processEvents();
    }
    std::cout << targets.size() << " targets moved\n";
}
