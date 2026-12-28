#include <chart_api/chart/chartplotter.hpp>
#include <iostream>
using namespace chart_api::chart;
int main(int argc, char** argv) {
    if (argc != 4) {
        std::cerr << "Usage: headless-query features.sqlite latitude longitude\n";
        return 2;
    }
    EngineOptions o;
    o.storage.featureDatabase = argv[1];
    o.network.offline = true;
    auto e = Engine::create(o).value();
    e->start().value();
    auto evidence = e->queries().depthAt({std::stod(argv[2]), std::stod(argv[3])}, 100);
    if (!evidence) {
        std::cerr << evidence.error().message << '\n';
        return 1;
    }
    if (!evidence.value().complete)
        std::cout << "Incomplete data\n";
    bool known = false;
    for (auto& f : evidence.value().features)
        for (auto& d : f.depths) {
            if (!d.value || f.modeled || d.kind != DepthKind::sounding)
                continue;
            std::cout << f.chart.cell << " sounding " << *d.value << " " << d.units << " datum " << d.datum << '\n';
            known = true;
        }
    if (!known)
        std::cout << "No measured depth available\n";
}
