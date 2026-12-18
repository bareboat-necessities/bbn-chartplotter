#include "hydro/hydro.hpp"
#include <iostream>
int main(int argc,char** argv) {
    using namespace chart::hydro;
    using namespace std::chrono;
    if (argc!=2) return 2;
    const auto count = prepareCanada("sample");
    std::cout << "Canadian stations " << count << std::endl;
    Request request{Product::tide,{-74.014,40.7},3,true};
    request.provider = Provider::xtide;
    std::cout << "Harmonics " << prepareHarmonics("sample",argv[1],request) << std::endl;
    const auto local = prepare("sample",request);
    request.offline = false;
    request.provider = Provider::noaa;
    const auto official = prepare("sample",request);
    if (local.stations.empty() || official.stations.empty()) return 1;
    const auto& a = local.stations.front();
    const auto& b = official.stations.front();
    std::cout << a.station.name << " vs " << b.station.name << std::endl;
    if (chart::geodesicInverse(a.station.position,b.station.position).distanceMetres>1000) return 1;
    double sum{}, maximum{};
    unsigned n{};
    for (const auto& sample : b.samples) {
        if (auto value = a.at(sample.utc)) {
            const double error = std::abs(value->value-sample.value);
            sum += error*error;
            maximum = std::max(maximum,error);
            ++n;
        }
    }
    if (!n) return 1;
    std::cout << "Samples " << n << " RMSE " << std::sqrt(sum/n) << " m, max " << maximum << " m\n";
    return maximum > .15;
}
