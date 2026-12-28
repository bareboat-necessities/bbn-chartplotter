#include "navigation/state.hpp"
#include "hydro/prediction.hpp"
#include <iostream>
#include <format>

using namespace chart;
using namespace std::chrono;

template<class F> void measure(const char* name, int n, F run) {
    std::vector<double> timings;
    timings.reserve(n);
    double sum{};
    for (int i=-1; i<n; ++i) {
        auto start = steady_clock::now();
        sum += run(i);
        const double us = duration<double,std::micro>(steady_clock::now()-start).count();
        if (i<0) std::cout << std::format("{} first {:.3f} us, ",name,us);
        else timings.push_back(us);
    }
    std::ranges::sort(timings);
    std::cout << std::format("warm p50 {:.3f}, p95 {:.3f}, max {:.3f} us, check {:.2f}\n",
        timings[n/2],timings[n*95/100],timings.back(),sum);
}
int main() {
    auto cache = std::filesystem::temp_directory_path() /
        std::format("chart_api-bench-{}",steady_clock::now().time_since_epoch().count());
    navigation::NavigationState api;
    navigation::State state{};
    state.position = navigation::Position{40.7,-74};
    navigation::Snapshot frame;
    measure("Publish and read",100000,[&](int i) {
        state.courseTrue = float((i+360)%360);
        if (!api.set(state) || !api.tryRead(frame)) throw std::runtime_error("state");
        return frame.generation;
    });
    using namespace hydro;
    std::vector<Station> stations;
    for (int i=0; i<4000; ++i) {
        Station s{};
        s.id = std::to_string(i); s.name = "Station "+s.id;
        s.position = {-74.+(i%100)*0.1,40.7+(i/100)*.1};
        s.depthMetres=2;
        stations.push_back(s);
    }
    auto start = steady_clock::now();
    ingest(cache,Product::tide,stations);
    std::cout << "4000 stations in " << duration<double,std::milli>(steady_clock::now()-start).count() << " ms\n";
    auto now = floor<seconds>(system_clock::now());
    Series a{stations[0],Kind::prediction,{}};
    for (int i=0; i<576; ++i)
        a.samples.push_back({now+minutes(10*i),float(std::sin(i*.08)),.1F});
    for (int i=0; i<4; ++i) {
        a.station = stations[i];
        a.samples.front().value = float(i);
        save(cache,a);
    }
    {
        StationIndex index(cache);
        measure("Station search",5000,[&](int i) {
            auto result = index.nearby({Product::tide,{-74.+(i%5)*.0001,40.7},3,true});
            if (result.size()!=4) throw std::runtime_error("station");
            return result.size();
        });
    }
    measure("Offline tide preparation",500,[&](int i) {
        auto r = prepare(cache,{Product::tide,{-74.+(i%5)*.0001,40.7},3,true});
        if (r.stations.size()!=4) throw std::runtime_error("offline");
        return r.stations.size();
    });
    a.station.product = Product::current;
    auto b = a;
    b.station.id = "other"; b.station.position.longitude += .01;
    CandidateCurrent input[]{{&a,300,true},{&b,350,true}};
    measure("Current estimate",100000,[&](int i) {
        return *estimate(input,now+seconds(i+1)).speed;
    });
    measure("Tide lookup and extrema",10000,[&](int i) {
        a.station.product = Product::tide;
        return tide(a,now+seconds(i+1))->now.value;
    });
    for (auto& entry : std::filesystem::recursive_directory_iterator(cache))
        if (entry.is_regular_file()) std::cout << entry.path().filename() << ' ' << entry.file_size() << '\n';
    std::filesystem::remove_all(cache);
}
