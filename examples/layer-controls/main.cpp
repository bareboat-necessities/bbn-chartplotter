#include <chart_api/chart/chartplotter.hpp>
#include <iostream>
using namespace chart_api::chart;
int main() {
    auto e = Engine::create().value();
    e->start().value();
    auto& layers = e->layers();
    layers.enableProvider(Provider::osea).value();
    for (auto& source : layers.providers())
        if (source.enabled)
            std::cout << source.name << '\n';
    layers.hide(Layer::soundings).value();
    auto status = layers.status(Layer::soundings);
    return status.reason == VisibilityReason::disabled ? 0 : 1;
}
