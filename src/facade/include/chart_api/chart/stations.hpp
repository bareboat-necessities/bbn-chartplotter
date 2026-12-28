#pragma once
#include "coordinates.hpp"
#include <chrono>
#include <array>
#include <filesystem>
#include <memory>
#include <optional>
#include <algorithm>
#include <stop_token>
#include <stdexcept>
#include <string>

namespace chart::hydro {
enum class Product { tide, current };
enum class Provider { noaa, canada, xtide, norway };
enum class Kind { prediction, observation, harmonic, events };
using Time = std::chrono::sys_seconds;

struct Station {
    std::string id, name;
    GeoPoint position;
    Product product{};
    int bin{};
    std::optional<double> depthMetres;
    bool subordinate{};
    double distance{};
    double bearing{};
    std::string reference{};
    Provider provider{};
};
struct Sample {
    Time utc;
    float value; // metres above station datum for tide, east m/s for currents
    float north{};
};
struct ObservedLevel {
    Time utc;
    float metres;
    std::string quality, flags;
    bool recent(Time time) const { return time >= utc && time - utc <= std::chrono::minutes(30); }
};
enum class EventType { high, low, slack, flood, ebb };
struct Event {
    Time utc;
    EventType type;
    float value; // metres or signed major-axis m/s
};
struct CivilOffset { Time begin, end; std::chrono::seconds offset; std::string label; };
struct Series {
    Station station;
    Kind kind{};
    std::vector<Sample> samples;
    std::optional<ObservedLevel> observed{};
    std::vector<Event> events{};
    std::vector<CivilOffset> offsets{};
    const Event* nextEvent(Time t) const {
        auto e=std::ranges::upper_bound(events,t,{},&Event::utc);
        return e==events.end() ? nullptr : &*e;
    }
    std::optional<Sample> at(Time utc) const;
};
struct Request {
    Product product{};
    GeoPoint position{};
    unsigned days{3};
    bool offline{};
    unsigned limit{4};
    double radiusMetres{50000};
    Provider provider{};
};
struct Report {
    unsigned catalogue{}, downloaded{};
    std::vector<Series> stations;
};

}
namespace chart_api::chart { namespace stations = ::chart::hydro; }
namespace chart::hydro {
struct Scene {
    Report tides, currents;
    std::string error;
};
}
