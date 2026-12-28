#include <chart_api/chart/chartplotter.hpp>
#include <iostream>
using namespace chart_api::chart;
int main() {
    auto e = Engine::create().value();
    e->start().value();
    auto& graphics = e->overlays();
    auto group = graphics.createGroup("Approach").value();
    auto id = graphics
                  .add(group, {.geometry = OverlayPolyline{{{-74.04, 40.68}, {-74.02, 40.69}, {-74.01, 40.7}}},
                               .style = {.stroke = 0xffd76a08, .lineWidthPixels = 3},
                               .applicationId = "inbound"})
                  .value();
    graphics.setOpacity(group, .8).value();
    graphics.setOrder(group, 20).value();
    e->rendering().update().value();
    std::cout << graphics.snapshot(id).value().applicationId << '\n';
    graphics.removeGroup(group).value();
}
