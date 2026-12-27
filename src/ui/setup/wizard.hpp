#pragma once
#include "../../app/config/profile.hpp"
namespace chart::app::setup {
bool wizard(Profile &, const fs::path &, const api::JobRequest &, Overrides, int step);
bool ready(api::EngineOptions);
} // namespace chart::app::setup
