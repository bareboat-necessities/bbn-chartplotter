#pragma once
#include "core/coordinates.hpp"
#include <chrono>
#include <stop_token>
#include <string>

namespace chart::hydro {
enum class Product { tide, current };
enum class Kind { prediction, observation, harmonic };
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
};
struct Sample {
    Time utc;
    float value; // metres MLLW for tide, east m/s for currents
    float north{};
};
struct Series {
    Station station;
    Kind kind{};
    std::vector<Sample> samples;
    std::optional<Sample> at(Time utc) const;
};
struct Request {
    Product product{};
    GeoPoint position{};
    unsigned days{3};
    bool offline{};
    unsigned limit{4};
    double radiusMetres{50000};
};
struct Report {
    unsigned catalogue{}, downloaded{};
    std::vector<Series> stations;
};

std::vector<Station> parseCatalogue(std::string_view json, Product);
std::vector<Sample> parsePredictions(std::string_view json, Product);
Report prepare(const std::filesystem::path& cache, Request, std::stop_token = {});
void ingest(const std::filesystem::path& cache, Product product, const std::vector<Station>&);
void save(const std::filesystem::path& cache, const Series&);
}
