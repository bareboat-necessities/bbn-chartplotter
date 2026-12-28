#include <chart_api/chart/chartplotter.hpp>
#include <iostream>
using namespace chart_api::chart;
int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "Usage: chart-inspector features.sqlite name\n";
        return 2;
    }
    EngineOptions o;
    o.storage.featureDatabase = argv[1];
    auto e = Engine::create(o).value();
    e->start().value();
    auto hits = e->queries().search({.text = argv[2]});
    if (!hits) {
        std::cerr << hits.error().message << '\n';
        return 1;
    }
    for (auto& h : hits.value()) {
        auto f = e->queries().feature(h.id);
        if (!f)
            continue;
        std::cout << h.cell << " " << h.objectClass << " " << h.name << '\n';
        for (auto& a : f.value().attributes)
            std::cout << "  " << a.name << " = " << a.value << '\n';
    }
}
