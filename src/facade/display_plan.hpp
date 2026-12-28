#pragma once
#include "facade/runtime/viewer.hpp"
#include <chart_api/chart/adapters/session.hpp>
namespace chart::app {
chart_api::chart::sdl::SessionPlan displayPlan(Options,std::shared_ptr<WorkerPool>);
}
