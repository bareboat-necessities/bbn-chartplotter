#pragma once
#include "cli/weather.hpp"
#include <chart_api/chart/adapters/session.hpp>
namespace chart::app {
using chart_api::chart::sdl::OverlayBenchmark;
void showOverlayBenchmark(const OverlayBenchmark &);
namespace setup {
struct Profile;
}
bool show(chart_api::chart::sdl::SessionPlan, navigation::NavigationState *feed = nullptr,
          setup::Profile *profile = nullptr, const std::filesystem::path &routePreview = {}, const WeatherOptions& weather = {});
} // namespace chart::app
