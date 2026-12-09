/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "scheduler/worker_pool.hpp"

#include <sched.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;
using chart::Priority;
using chart::WorkerPool;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void testWorkerCap() {
    cpu_set_t available;
    CPU_ZERO(&available);
    const unsigned cpus = sched_getaffinity(0, sizeof(available), &available) == 0
        ? static_cast<unsigned>(CPU_COUNT(&available)) : std::thread::hardware_concurrency();
    const unsigned expected = cpus > 1 ? cpus - 1 : 1;
    expect(chart::defaultWorkerCount() == expected, "Preparation should leave one available CPU free");
    const WorkerPool overspecified(std::numeric_limits<unsigned>::max());
    expect(overspecified.size() == expected, "Requested preparation workers should be capped by affinity");
}

void testOverlap() {
    const unsigned workers = std::min(3U, chart::defaultWorkerCount());
    if (workers == 1) return;

    std::atomic<unsigned> active{};
    WorkerPool pool(workers);
    std::promise<void> release;
    const auto gate = release.get_future().share();
    const auto started = std::make_shared<std::promise<void>>();
    const auto ready = started->get_future();
    std::vector<std::future<void>> work;
    for (unsigned i = 0; i < workers; ++i) {
        work.push_back(pool.submit(Priority::visibleChart, [&, workers, gate, started] {
            if (++active == workers) started->set_value();
            gate.wait();
            --active;
        }));
    }
    const bool overlapped = ready.wait_for(10s) == std::future_status::ready;
    release.set_value();
    for (auto& job : work) job.get();
    expect(overlapped, "Independent preparations should overlap up to the worker budget");
}

void testPriority() {
    std::vector<int> order;
    WorkerPool pool(1);
    std::promise<void> release;
    const auto gate = release.get_future().share();
    const auto started = std::make_shared<std::promise<void>>();
    const auto ready = started->get_future();
    auto blocker = pool.submit(Priority::visibleChart, [gate, started] {
        started->set_value();
        gate.wait();
    });
    expect(ready.wait_for(10s) == std::future_status::ready, "Preparation worker should start promptly");

    std::vector<std::future<void>> tasks;
    const auto enqueue = [&](Priority priority, int position) {
        tasks.push_back(pool.submit(priority, [&, position] { order.push_back(position); }));
    };
    enqueue(Priority::nearbyChart, 5);
    enqueue(Priority::visibleRelief, 3);
    enqueue(Priority::visibleChart, 1);
    enqueue(Priority::visibleRelief, 4);
    enqueue(Priority::nearbyChart, 6);
    enqueue(Priority::visibleChart, 2);
    release.set_value();
    blocker.get();
    for (auto& task : tasks) task.get();
    expect(order == std::vector{1, 2, 3, 4, 5, 6},
           "Preparation should run visible charts first and preserve FIFO within each priority");
}

} // namespace

int main() {
    try {
        testWorkerCap();
        testOverlap();
        testPriority();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
