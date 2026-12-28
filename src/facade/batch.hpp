#pragma once
#include "facade/processing/commands.hpp"
#include "scheduler/worker_pool.hpp"
namespace chart::app {
using Display = std::function<void(const Options&,std::shared_ptr<WorkerPool>)>;
int process(chart_api::chart::JobRequest,Display,std::stop_token={},const std::function<void(double)>& progress={});
}
