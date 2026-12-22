#include "hydro/hydro.hpp"
#include <iostream>
#include "hydro/supplement.hpp"
#include <thread>
int main(int argc, char** argv) {
    using namespace chart::hydro;
    using namespace std::chrono;
    if (argc==2 && std::string_view(argv[1])=="--subordinate-forecast") {
        std::filesystem::create_directories("live-cache");
        Station station{"1841275","Malakal Harbor",{},Product::tide,0,std::nullopt};
        station.subordinate = true;
        const auto now = floor<seconds>(system_clock::now());
        try {
            auto fetch = [](const std::string& url) {
                std::this_thread::sleep_for(250ms);
                return fetchProduct("live-cache",url,{});
            };
            Station control = station;
            control.id = "1610367";
            const auto reference = forecastEvents(control,now,90,fetch);
            std::cout << control.id << " events=" << reference.size() << '\n';
            try {
                const auto events = forecastEvents(station,now,90,fetch);
                std::cout << station.id << " events=" << events.size() << " last UTC=" << events.back().utc << '\n';
            } catch (const PredictionUnavailable& e) {
                std::cout << station.id << " confirmed unavailable: " << e.what() << '\n';
            }
            return 0;
        } catch (const std::exception& e) {
            std::cerr << station.id << ' ' << e.what() << '\n';
            return 1;
        }
    }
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
