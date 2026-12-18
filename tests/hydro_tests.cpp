#include "hydro/civil_time.hpp"
#include "hydro/hydro.hpp"
#include <iostream>
#include <stdexcept>

int main() {
    using namespace chart::hydro;
    using namespace std::chrono;
    auto check = [](bool ok) { if (!ok) throw std::runtime_error("Hydro fixture failed"); };
    auto stations = parseCatalogue(R"({"count":1,"stations":[{"id":"T","name":"Channel","lng":179.999,"lat":45,"type":"R"}]})",Product::tide);
    auto tide = parsePredictions(R"({"predictions":[{"t":"2026-03-08 06:50","v":"-1.0"},{"t":"2026-03-08 07:00","v":"2.0"}]})",Product::tide);
    auto current = parsePredictions(R"({"current_predictions":{"cp":[{"Time":"2026-01-01 00:00","Speed":1,"Direction":90},{"Time":"2026-01-01 00:10","Speed":1,"Direction":270}]}})",Product::current);
    check(current[0].value>.51 && current[1].value<-.51);
    auto observation = parseObservation(R"({"metadata":{"id":"T"},"data":[{"t":"2026-03-08 06:50","v":"2.1","q":"p","f":"1,0,0,0"}]})","T");
    check(observation.quality=="p" && observation.recent(observation.utc+15min) && !observation.recent(observation.utc+31min));
    auto events = parseEvents(R"({"current_predictions":{"cp":[{"Time":"2026-01-01 00:00","Type":"slack","Velocity_Major":0},{"Time":"2026-01-01 01:50","Type":"ebb","Velocity_Major":-2}]}})",Product::current);
    check(events[0].type==EventType::slack && events[1].type==EventType::ebb && events[1].value < -1);
    Series subordinate{};
    subordinate.kind=Kind::events;
    subordinate.events=events;
    check(!subordinate.at(events.front().utc) && subordinate.nextEvent(events.front().utc)==&subordinate.events[1]);
    check(!subordinate.nextEvent(events.back().utc));
    Series data{stations.front(),Kind::prediction,tide};
    check(data.at(tide[0].utc + 5min)->value == .5 && !data.at(tide[1].utc+1s));
    prepareCivilTime(data,"America/New_York");
    if (!data.offsets.empty()) {
        check(stationClock(data,tide[0].utc,true)=="01:50 EST");
        check(stationClock(data,tide[1].utc,true)=="03:00 EDT");
    }
    auto dir = std::filesystem::temp_directory_path() / ("bbn-hydro-" + std::to_string(steady_clock::now().time_since_epoch().count()));
    ingest(dir,Product::tide,stations);
    Request request{Product::tide,{-179.999,45},2,true};
    save(dir,data);
    check(prepare(dir,request).stations.empty() || data.at(floor<seconds>(system_clock::now())));
    auto now = floor<seconds>(system_clock::now());
    data.samples = {{now-5min,1},{now+5min,2}};
    save(dir,data);
    auto report = prepare(dir,request);
    check(report.catalogue == 1 && report.stations.size()==1 && report.stations.front().station.distance<200);
    check(report.stations.front().at(now)->value == 1.5);
    std::filesystem::remove_all(dir / "hydro/noaa");
    check(prepare(dir,request).stations.empty());
    std::filesystem::remove_all(dir);
    std::cout << "Hydro fixtures passed\n";
}
