/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "scheduler/worker_pool.hpp"
#include "scheduler/resource_manager.hpp"
#include "util/gdal_registration.hpp"

#include <sched.h>

#include <algorithm>
#include <stdexcept>

namespace chart {

namespace {

constexpr unsigned maximumExplicitHeadlessWorkers = 64;

unsigned availableWorkerCount() noexcept {
    cpu_set_t affinity;
    CPU_ZERO(&affinity);
    const auto available = sched_getaffinity(0, sizeof(affinity), &affinity) == 0
        ? static_cast<unsigned>(CPU_COUNT(&affinity)) : std::thread::hardware_concurrency();
    return std::max(1U, available);
}

unsigned workerCount(unsigned requested, WorkerPool::CountPolicy policy) {
    if (policy == WorkerPool::CountPolicy::automaticLimit) return std::clamp(requested, 1U, defaultWorkerCount());
    if (requested == 0) return availableWorkerCount();
    if (requested > maximumExplicitHeadlessWorkers) {
        throw std::invalid_argument("Headless preparation accepts at most 64 explicit workers");
    }
    return requested;
}

} // namespace

unsigned defaultWorkerCount() noexcept {
    return std::max(1U, availableWorkerCount() - 1);
}

WorkerPool::WorkerPool(unsigned workers, std::shared_ptr<ResourceManager> resources, CountPolicy policy)
    : size_(workerCount(workers, policy)),
      scheduler_(size_, [resources = std::move(resources)] { return resources && resources->snapshot().pressured(); }) {
    registerGdalDrivers();
    // The viewer leaves a worker free for visible charts during prefetch.
    if (policy == CountPolicy::automaticLimit) scheduler_.reserve(Priority::visibleChart, 1);
    workers_.reserve(size_);
    for (unsigned i = 0; i < size_; ++i) {
        workers_.emplace_back([this](std::stop_token stop) { scheduler_.work(stop); });
    }
}

// Queued jobs still run; the workers join once nothing is left.
WorkerPool::~WorkerPool() { scheduler_.close(); }

} // namespace chart
