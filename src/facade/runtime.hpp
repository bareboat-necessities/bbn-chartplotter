#pragma once
#include "facade/runtime/viewer_options.hpp"
#include <chart_api/chart/options.hpp>

namespace chart::app {
void applySettings(Options&, chart_api::chart::EngineOptions&, bool explicitShades);
void addRegionalProviders(ChartSources&);
void configureResources(Options&);
enum class SessionPurpose { display, cachedRelief };
Options sessionOptions(chart_api::chart::EngineOptions, std::shared_ptr<ResourceManager> = {},
                       SessionPurpose = SessionPurpose::display);
} // namespace chart::app
