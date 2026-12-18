#include "navigation/geography.hpp"
#include "navigation/state.hpp"
#include <iostream>
#include <algorithm>
#include <numeric>

// Synthetic embedding example. Run geographic work on an application worker.
int main(int argc, char** argv) try {
    using namespace chart;
    using namespace chart::navigation;
    if (argc<2) {
        std::cerr << "usage: navigation-example cache/features.sqlite [--benchmark]\n";
        return 2;
    }
    NavigationState feed;
    State state{};
    state.position = Position{40.700,-74.014};
    state.headingTrue = 48;
    state.speedMetresPerSecond = 2;
    state.valid = true;
    if (!feed.set(state)) return 1;
    const auto position = feed.get().state.position.value();
    const GeoPoint p{position.longitude,position.latitude};
    FeatureStore store(argv[1],FeatureStore::Mode::readOnly);
    const bool benchmark = argc==3 && std::string_view(argv[2])=="--benchmark";
    auto query = [&](const char* name, auto lookup) {
        const auto start = Clock::now();
        auto first = lookup();
        if (benchmark) {
            using Micros = std::chrono::duration<double,std::micro>;
            const auto initial = Micros(Clock::now()-start).count();
            std::array<double,100> samples{};
            for (auto& elapsed : samples) {
                const auto begin = Clock::now();
                lookup();
                elapsed = Micros(Clock::now()-begin).count();
            }
            std::ranges::sort(samples);
            std::cout << name << " first/median/p95/worst us " << initial << " " <<
                (samples[49]+samples[50])/2 << " " << samples[94] << " " << samples.back()
                << " queries/s " << 1e8/std::accumulate(samples.begin(),samples.end(),0.) << '\n';
        }
        return first;
    };
    const auto charts = query("depth",[&]{ return geography(store,p); });
    std::cout << charts.charts.size() << " covering charts, incomplete " << charts.incomplete << '\n';
    for (const auto& d : charts.charts) if (d.nearbyMinimum)
        std::cout << d.chart.metadata.cell << " nearby minimum " << *d.nearbyMinimum << " "
                  << d.soundings.front().units << " from " << d.soundings.size() << " samples\n";
    const auto shore = query("shore",[&]{ return nearestLand(store,p); });
    if (shore.land) std::cout << "Land " << shore.land->metres << " m, incomplete " << shore.incomplete << '\n';
    else std::cout << "Land unavailable\n";
    if (benchmark) {
        GeographicCache cache(store);
        query("cached depth",[&]{ return cache.depth(p); });
        query("cached shore",[&]{ return cache.shore(p); });
    }
    feed.update([](State& s){ s.valid = false; });
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
