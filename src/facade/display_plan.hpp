#pragma once
#include "facade/runtime/viewer.hpp"
#include <bbn/chart/adapters/session.hpp>
namespace chart::app {
bbn::chart::sdl::SessionPlan displayPlan(Options,std::shared_ptr<WorkerPool>);
}
