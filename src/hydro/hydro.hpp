#pragma once
#include "core/coordinates.hpp"
#include "facade/include/chart_api/chart/stations.hpp"
namespace chart::hydro {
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
