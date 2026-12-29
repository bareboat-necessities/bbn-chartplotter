#pragma once
#include <chart_api/chart/engine.hpp>
#include <set>
namespace chart::app {
struct WeatherOptions {
    std::filesystem::path file;
    std::optional<chart_api::chart::WeatherField> field;
    std::optional<chart_api::chart::UtcTime> time;
    bool first{}, last{}, info{}, play{}, loop{}, fit{}, arrows{true}, isobars{};
    double speed{1}, opacity{.4};
    std::set<std::string> seen;
    bool parse(int& i, int argc, char** argv);
    void apply(chart_api::chart::Engine&) const;
    void report() const;
};
} // namespace chart::app
