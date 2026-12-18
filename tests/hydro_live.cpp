#include "hydro/hydro.hpp"
#include <iostream>
int main() {
    using namespace chart::hydro;
    int status{};
    for (auto product : {Product::tide, Product::current}) {
        try {
            Request r{product,{-74.014,40.7},3,false,4};
            auto result = prepare("live-cache",r);
            std::cout << "Catalogue " << result.catalogue << " downloads " << result.downloaded << '\n';
            r.offline = true;
            auto local = prepare("live-cache",r);
            bool observed{}, events{}, subordinate{};
            for (const auto& series : local.stations) {
                if (series.kind==Kind::events) {
                    if (!series.station.subordinate || !series.samples.empty() || series.events.empty()) return 1;
                    subordinate=true;
                }
                observed |= series.observed.has_value();
                events |= !series.events.empty();
                std::cout << "Events " << series.events.size() << " observation " << series.observed.has_value() << " ";
                std::cout << series.station.id << ' ' << series.station.name << " bin " << series.station.bin
                          << " samples " << series.samples.size() << '\n';
            }
            if (local.stations.empty() || !subordinate || !events || (!observed && product==Product::tide)) status = 1;
        } catch (const std::exception& e) {
            std::cerr << e.what() << '\n';
            status = 1;
        }
    }
    return status;
}
