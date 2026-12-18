#include "hydro/prediction.hpp"
#include <stdexcept>
int main() {
    using namespace chart::hydro;
    auto check = [](bool ok) { if (!ok) throw std::runtime_error("current fixture"); };
    Series a{}, b{};
    a.station.product = b.station.product = Product::current;
    a.station.id = "A"; b.station.id = "B";
    a.station.position = {179.999,0}; b.station.position = {-179.999,0};
    a.station.depthMetres = b.station.depthMetres = 2;
    Time time{};
    a.samples = {{time,0,1}}; b.samples = {{time,0,1}};
    CandidateCurrent input[]{{&a,1,true},{&b,1,true}};
    auto result = [&] { return estimate(input,time); };
    check(result().speed == 1 && result().towardsTrue == 0);
    a.samples.front().value = -.01745; b.samples.front().value = .01745;
    check(result().towardsTrue == 0);
    a.samples = {{time,1,0}}; b.samples = {{time,3,0}};
    input[1].distance = 2;
    check(std::abs(*result().speed - 1.4)<1e-6);
    b.samples.front().value = -1;
    check(result().quality == Quality::conflicting && !result().speed);
    input[0].distance = 0;
    check(result().quality == Quality::direct && result().towardsTrue == 90);
    a.samples.front().value = 0;
    check(!result().towardsTrue);
    input[0].distance = 1;
    b.station.depthMetres = 5;
    check(result().quality == Quality::reference);
    b.station.depthMetres = 2;
    b.samples.front().utc += std::chrono::seconds(1);
    check(result().quality == Quality::reference);
    b.samples.front().utc = time;
    input[1].connected = false;
    check(result().quality == Quality::reference);
    input[0].connected = false;
    check(!result().speed && !estimate({},time).speed);
}
