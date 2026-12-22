#pragma once
#include "core/coordinates.hpp"
#include <chrono>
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

class StationIndex {
public:
    explicit StationIndex(const std::filesystem::path& cache);
    ~StationIndex();
    std::vector<Station> nearby(Request) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

unsigned prepareCanada(const std::filesystem::path& cache, std::stop_token stop = {});
std::vector<Station> canadianStations(std::string_view csv);
unsigned prepareHarmonics(const std::filesystem::path& cache, const std::filesystem::path& tcd, Request);
std::vector<Station> parseCatalogue(std::string_view json, Product);
ObservedLevel parseObservation(std::string_view json, std::string_view station);
std::vector<Event> parseEvents(std::string_view json, Product, bool subordinate = false);
struct PredictionUnavailable : std::runtime_error { using std::runtime_error::runtime_error; };
std::vector<Sample> parsePredictions(std::string_view json, Product);
Report prepare(const std::filesystem::path& cache, Request, std::stop_token = {});
void ingest(const std::filesystem::path& cache, Product product, const std::vector<Station>&);
void save(const std::filesystem::path& cache, const Series&);
}
