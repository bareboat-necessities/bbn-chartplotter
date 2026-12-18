#include "hydro/norway.hpp"
#include <iostream>

int main(int argc, char** argv) {
    using namespace chart::hydro;
    if (argc==2) {
        Request r{Product::tide,{5.320487,60.398046},3,false,4,50000,Provider::norway};
        auto report=prepare(argv[1],r);
        std::cout << report.catalogue << " gauges, " << report.downloaded << " downloads\n";
        r.offline=true;
        auto local=prepare(argv[1],r);
        for (const auto& s : local.stations)
            std::cout << s.station.id << " " << s.station.name << " " << s.samples.size() << " samples\n";
        return local.stations.empty() || local.stations.front().station.id!="BGO";
    }
    auto stations=norwegianStations(R"(<tide><stationinfo>
        <location name="Test" code="TST" latitude="60" longitude="5" type="PERM"/>
        </stationinfo></tide>)");
    if (stations.size()!=1 || stations.front().provider!=Provider::norway) return 1;
    std::string data=R"(<tide><stationdata><location code="TST">
        <data type="prediction" unit="cm" reflevelcode="CD">
        <waterlevel time="2026-12-18T12:00:00+00:00" value="-20" flag="pre"/>
        <waterlevel time="2026-12-18T12:10:00+00:00" value="30" flag="pre"/>
        </data></location></stationdata></tide>)";
    auto v=norwegianLevels(data,"TST");
    if (v.size()!=2 || v[0].value!=-.2f || v[1].value!=.3f) return 1;
    for (std::string key : {"CD","TST","prediction","12:10","cm","+00:00"}) {
        auto bad=data;
        bad[bad.find(key)]='X';
        try { norwegianLevels(bad,"TST"); return 1; } catch (const std::runtime_error&) {}
    }
}
