/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "scheduler/worker_pool.hpp"
#include "util/gdal_registration.hpp"

#include <sched.h>

#include <algorithm>

namespace chart {

unsigned defaultWorkerCount() noexcept {
    cpu_set_t affinity;
    CPU_ZERO(&affinity);
    const auto available = sched_getaffinity(0, sizeof(affinity), &affinity) == 0
        ? static_cast<unsigned>(CPU_COUNT(&affinity)) : std::thread::hardware_concurrency();
    return available > 1 ? available - 1 : 1;
}

WorkerPool::WorkerPool(unsigned workers)
    : size_(std::clamp(workers, 1U, defaultWorkerCount())), scheduler_(size_) {
    registerGdalDrivers();
    // Prefetch never occupies every worker, so visible work starts at once.
    scheduler_.reserve(Priority::visibleRelief, 1);
    workers_.reserve(size_);
    for (unsigned i = 0; i < size_; ++i) {
        workers_.emplace_back([this](std::stop_token stop) { scheduler_.work(stop); });
    }
}

// Queued jobs still run; the workers join once nothing is left.
WorkerPool::~WorkerPool() { scheduler_.close(); }

} // namespace chart
