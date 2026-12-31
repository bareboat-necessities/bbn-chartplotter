#pragma once
#include <chart_api/chart/navigation.hpp>
#include <chart_api/chart/processing.hpp>
#ifdef CHART_API_CHART_QUERIES
#include <chart_api/chart/routing.hpp>
#endif
#include <nlohmann/json.hpp>

namespace chart::app::setup {
namespace api = chart_api::chart;
namespace fs = std::filesystem;
using Json = nlohmann::json;
std::string utf8(const fs::path &);
fs::path path(std::string_view);
fs::path defaultFile();
struct Overrides {
    bool network{}, language{}, depth{}, directory{};
};
struct Profile {
    Json data;
    fs::path file; // Where it was read from.
    Profile();
    static Profile read(const fs::path &);
    void save(const fs::path &) const;
    api::Vessel vessel() const;
#ifdef CHART_API_CHART_QUERIES
    api::RoutingProfile routing() const;
#endif
    bool complete() const { return data.at("setup").at("completed"); }
    // Acceptance belongs to the exact text. Changed terms ask again.
    bool acceptedNoaa(std::string_view terms) const;
    void acceptNoaa(std::string_view terms);
    // Save it at once, apart from other changes that may still be cancelled.
    static void rememberNoaa(const fs::path &, std::string_view terms);
    void apply(api::JobRequest &, Overrides) const;
};
bool interactive(const api::JobRequest &);
fs::path directory(const api::EngineOptions &);
double offset(double distance, bool positive, std::optional<double> span);
bool outside(const api::Vessel &);
} // namespace chart::app::setup

namespace chart_api::chart { namespace setup = ::chart::app::setup; }
