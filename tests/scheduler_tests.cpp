#include "scheduler/job_window.hpp"
#include "scheduler/scheduler.hpp"
#include "scheduler/worker_pool.hpp"

#include <sched.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;
using chart::Activity;
using chart::JobWindow;
using chart::Priority;
using chart::Scheduler;
using chart::WorkerPool;

// Visible relief downloads continue during chart prefetch; nearby ones wait for idle.
static_assert(chart::transferMayRun(Activity::visible, Activity::background));
static_assert(!chart::transferMayRun(Activity::visible, Activity::visible));
static_assert(chart::transferMayRun(Activity::background, Activity::idle));
static_assert(!chart::transferMayRun(Activity::background, Activity::background));

struct Outcome {
    std::size_t index{};
    std::exception_ptr error{};
};

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void testWorkerCap() {
    cpu_set_t available;
    CPU_ZERO(&available);
    const unsigned cpus = sched_getaffinity(0, sizeof(available), &available) == 0
        ? static_cast<unsigned>(CPU_COUNT(&available)) : std::thread::hardware_concurrency();
    const unsigned expected = cpus > 1 ? cpus - 1 : 1;
    expect(chart::defaultWorkerCount() == expected, "Workers should leave one available CPU free");
    const WorkerPool overspecified(std::numeric_limits<unsigned>::max());
    expect(overspecified.size() == expected, "Requested workers should be capped by affinity");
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
    expect(overlapped, "Independent jobs should overlap up to the worker budget");
}

void testPriority() {
    Scheduler scheduler(1);
    std::vector<int> order;
    const auto enqueue = [&](Priority priority, int position) {
        scheduler.post(priority, [&order, position] { order.push_back(position); });
    };
    enqueue(Priority::nearbyChart, 7);
    enqueue(Priority::visibleRelief, 5);
    enqueue(Priority::visibleChart, 3);
    enqueue(Priority::shownRelief, 1);
    enqueue(Priority::visibleRelief, 6);
    enqueue(Priority::nearbyChart, 8);
    enqueue(Priority::visibleChart, 4);
    enqueue(Priority::shownRelief, 2);
    scheduler.close();
    scheduler.work();
    expect(order == std::vector{1, 2, 3, 4, 5, 6, 7, 8},
           "The scheduler should run shown relief first and preserve FIFO within each priority");

    bool refused = false;
    try {
        scheduler.post(Priority::visibleChart, [] {});
    } catch (const std::runtime_error&) {
        refused = true;
    }
    expect(refused, "A closed scheduler should refuse new jobs");
}

void testRequeue() {
    Scheduler scheduler(1);
    std::vector<int> order;
    const auto enqueue = [&](Priority priority, int position) {
        scheduler.post(priority, [&order, position] { order.push_back(position); });
    };
    enqueue(Priority::visibleRelief, 2);
    enqueue(Priority::shownRelief, 1);
    enqueue(Priority::visibleChart, 4);
    enqueue(Priority::visibleRelief, 3);
    scheduler.requeue(Priority::visibleRelief, Priority::shownRelief);
    scheduler.close();
    scheduler.work();
    expect(order == std::vector{1, 2, 3, 4}, "Requeued jobs should keep their order behind the target's jobs");
}

// The calling thread acts as a second worker that runs only what may start now.
void runStartable(Scheduler& scheduler) {
    std::stop_source done;
    done.request_stop();
    scheduler.work(done.get_token());
}

void testReservation() {
    Scheduler scheduler(2);
    scheduler.reserve(Priority::shownRelief, 1);
    std::promise<void> release;
    const auto gate = release.get_future().share();
    std::promise<void> started;
    std::vector<std::string> order;
    std::mutex orderMutex;
    const auto record = [&](std::string name) {
        const std::lock_guard lock(orderMutex);
        order.push_back(std::move(name));
    };
    scheduler.post(Priority::nearbyChart, [&, gate] {
        started.set_value();
        gate.wait();
        record("long chart");
    });
    std::jthread worker([&](std::stop_token stop) { scheduler.work(stop); });
    expect(started.get_future().wait_for(5s) == std::future_status::ready, "The first job should start");

    scheduler.post(Priority::visibleChart, [&] { record("chart"); });
    scheduler.post(Priority::shownRelief, [&] { record("relief"); });
    runStartable(scheduler);
    expect(order == std::vector<std::string>{"relief"},
           "The reserved worker should run shown relief and stay free of further chart work");

    scheduler.reserve(Priority::shownRelief, 0);
    runStartable(scheduler);
    expect(order == std::vector<std::string>{"relief", "chart"}, "Releasing the reservation should start the chart");

    scheduler.post(Priority::nearbyChart, [&] { record("prefetch"); });
    scheduler.reserve(Priority::visibleRelief, 1);
    runStartable(scheduler);
    expect(order.size() == 2, "Prefetch should not take the worker kept for visible work");
    release.set_value();
    scheduler.close();
    worker.join();
    expect(order == std::vector<std::string>{"relief", "chart", "long chart", "prefetch"},
           "Held jobs should run once a worker is free");
}

void testSlowJobDoesNotHoldBackLaterJobs() {
    const unsigned workers = std::min(3U, chart::defaultWorkerCount());
    if (workers == 1) return;

    constexpr std::size_t count = 12;
    WorkerPool pool(workers);
    std::promise<void> release;
    const auto gate = release.get_future().share();
    std::atomic<bool> stalled{};
    std::vector<std::size_t> delivered;
    {
        JobWindow<Outcome> batch(pool);
        batch.run(count, {}, [&](std::size_t index) {
            batch.post(index, Priority::visibleChart, [index, gate, &stalled] {
                if (index == 0 && gate.wait_for(5s) != std::future_status::ready) stalled = true;
                return Outcome{index};
            });
            return true;
        }, [&](std::size_t index, Outcome outcome) {
            expect(outcome.index == index && !outcome.error, "A job's result should reach its own index");
            delivered.push_back(index);
            if (delivered.size() == count - 1) release.set_value();
            return true;
        });
    }
    expect(!stalled, "A slow first job should not stop later jobs from being admitted");
    expect(delivered.size() == count && delivered.back() == 0, "Finished jobs should be delivered before a slow one");
}

void testWaitingInputsAndRetries() {
    WorkerPool pool(1);
    std::vector<std::size_t> offered;
    std::vector<std::size_t> delivered;
    bool firstReady = false;
    bool retried = false;
    JobWindow<Outcome> batch(pool, 2);
    batch.run(3, {}, [&](std::size_t index) {
        offered.push_back(index);
        if (index == 0 && !firstReady) return false;
        batch.post(index, Priority::visibleChart, [index]() -> Outcome {
            if (index == 2) throw std::runtime_error("failed");
            return {index};
        });
        return true;
    }, [&](std::size_t index, Outcome outcome) {
        expect((index == 2) == static_cast<bool>(outcome.error), "A job's exception should reach its result");
        delivered.push_back(index);
        firstReady |= index == 1;
        if (index == 2 && !retried) {
            retried = true;
            return false;
        }
        return true;
    });
    expect(offered == std::vector<std::size_t>{0, 1, 0, 2, 2},
           "Inputs that were not ready and rejected results should be offered again in index order");
    expect(delivered == std::vector<std::size_t>{1, 0, 2, 2}, "Every attempt should be delivered once");
}

} // namespace

int main() {
    try {
        testWorkerCap();
        testOverlap();
        testPriority();
        testRequeue();
        testReservation();
        testSlowJobDoesNotHoldBackLaterJobs();
        testWaitingInputsAndRetries();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
