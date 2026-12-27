#pragma once
#include "facade/runtime/viewer_options.hpp"
#include <bbn/chart/options.hpp>

namespace chart::app {
void applySettings(Options&, bbn::chart::EngineOptions&, bool explicitShades);
void configureResources(Options&);
enum class SessionPurpose { display, cachedRelief };
Options sessionOptions(bbn::chart::EngineOptions, std::shared_ptr<ResourceManager> = {},
                       SessionPurpose = SessionPurpose::display);
} // namespace chart::app
