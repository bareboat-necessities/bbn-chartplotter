/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/pack_context.hpp"
#include "scheduler/worker_pool.hpp"
#include "util/gdal_registration.hpp"

#ifdef _WIN32
#include <windows.h>
#include <bit>
#else
#include <sched.h>
#endif

#include <algorithm>
#include <stdexcept>

namespace chart {

namespace {

constexpr unsigned maximumExplicitHeadlessWorkers = 64;

unsigned availableWorkerCount() noexcept {
#ifdef _WIN32
    DWORD_PTR process{}, system{};
    const auto available = GetProcessAffinityMask(GetCurrentProcess(), &process, &system) && process
        ? static_cast<unsigned>(std::popcount(process)) : std::thread::hardware_concurrency();
#else
    cpu_set_t affinity;
    CPU_ZERO(&affinity);
    const auto available = sched_getaffinity(0, sizeof(affinity), &affinity) == 0
        ? static_cast<unsigned>(CPU_COUNT(&affinity)) : std::thread::hardware_concurrency();
#endif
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
    : size_(workerCount(workers, policy)), scheduler_(size_, std::move(resources)) {
    registerGdalDrivers();
    // The viewer leaves a worker free for visible charts during prefetch.
    if (policy == CountPolicy::automaticLimit) scheduler_.reserve(Priority::visibleChart, 1);
    workers_.reserve(size_);
    for (unsigned i = 0; i < size_; ++i) {
        workers_.emplace_back([this](std::stop_token stop) { scheduler_.work(stop); });
    }
}

Scheduler::Job WorkerPool::mounted(Scheduler::Job job) {
    return [mounts = currentPacks(), job = std::move(job)] {
        PackScope scope(mounts);
        job();
    };
}

// Queued jobs still run; the workers join once nothing is left.
WorkerPool::~WorkerPool() { scheduler_.close(); }

} // namespace chart
