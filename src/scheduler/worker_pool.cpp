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

WorkerPool::WorkerPool(unsigned workers) {
    registerGdalDrivers();
    workers = std::clamp(workers, 1U, defaultWorkerCount());
    workers_.reserve(workers);
    for (unsigned i = 0; i < workers; ++i) {
        workers_.emplace_back([this](std::stop_token stop) {
            while (auto job = scheduler_.take(stop)) (*job)();
        });
    }
}

// Queued jobs still run; the workers join once the queue is empty.
WorkerPool::~WorkerPool() { scheduler_.close(); }

} // namespace chart
