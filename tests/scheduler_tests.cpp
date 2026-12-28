/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "scheduler/resource_manager.hpp"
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

void testPackContext() {
    WorkerPool pool(1);
    const auto original = chart::currentPacks();
    const auto viewer = std::make_shared<chart::pack_roots_detail::Registry>();
    auto query = [&] { return pool.submit(Priority::visibleChart, [] { return chart::currentPacks(); }); };
    std::future<chart::PackContext> submitted;
    {
        chart::PackScope scope(viewer);
        submitted = query();
    }
    expect(submitted.get() == viewer, "Preparation lost the submitting viewer's installed packs");
    expect(query().get() == original, "Preparation leaked the previous viewer's installed packs");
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

void testHeadlessWorkerCount() {
    auto workers = std::async(std::launch::async, [] {
        // Limit this thread and any workers it starts to at most two CPUs.
        cpu_set_t available;
        CPU_ZERO(&available);
        if (sched_getaffinity(0, sizeof(available), &available) == 0) {
            cpu_set_t restricted;
            CPU_ZERO(&restricted);
            for (int cpu = 0; cpu < CPU_SETSIZE && CPU_COUNT(&restricted) < 2; ++cpu) {
                if (CPU_ISSET(cpu, &available)) CPU_SET(cpu, &restricted);
            }
            if (CPU_COUNT(&restricted) > 0 && sched_setaffinity(0, sizeof(restricted), &restricted) == 0) {
                expect(WorkerPool(8).size() == 1, "The viewer should still leave a CPU free when possible");
                expect(WorkerPool(0, {}, WorkerPool::CountPolicy::headless).size() ==
                           static_cast<unsigned>(CPU_COUNT(&restricted)),
                       "Automatic headless preparation should use all available CPUs");
            }
        }
        return WorkerPool(8, {}, WorkerPool::CountPolicy::headless).size();
    });
    expect(workers.get() == 8, "Headless preparation should honor its explicit worker count");
}

void testOverlap(unsigned workers, Priority priority, WorkerPool::CountPolicy policy) {
    if (workers == 1) return;

    std::atomic<unsigned> active{};
    WorkerPool pool(workers, {}, policy);
    std::promise<void> release;
    const auto gate = release.get_future().share();
    const auto started = std::make_shared<std::promise<void>>();
    const auto ready = started->get_future();
    std::vector<std::future<void>> work;
    for (unsigned i = 0; i < workers; ++i) {
        work.push_back(pool.submit(priority, [&, workers, gate, started] {
            if (++active == workers) started->set_value();
            gate.wait();
            --active;
        }));
    }
    const bool overlapped = ready.wait_for(10s) == std::future_status::ready;
    const auto snapshot = pool.snapshot();
    release.set_value();
    for (auto& job : work) job.get();
    expect(overlapped, "Independent preparations should overlap up to the worker budget");
    expect(snapshot.running == workers && snapshot.peakRunning == workers && snapshot.finished == 0,
           "A gated batch should report the actual overlap before any job finishes");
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
    enqueue(Priority::firstVisibleChart, 0);
    enqueue(Priority::criticalOverlay, -1);
    release.set_value();
    blocker.get();
    for (auto& task : tasks) task.get();
    expect(order == std::vector{-1, 0, 1, 2, 3, 4, 5, 6},
           "Preparation should run visible charts first and preserve FIFO within each priority");
}

void testOptionalWorkAtQueueLimit() {
    chart::Scheduler scheduler(1);
    unsigned executed = 0;
    auto job = [&] { ++executed; };
    unsigned accepted = 0;
    while (accepted < 100 && scheduler.tryPost(Priority::visibleChart, job)) ++accepted;
    expect(accepted > 0 && accepted < 100, "Optional work should stop at the queue limit");
    bool requiredRejected = false;
    try { scheduler.post(Priority::visibleChart, job); }
    catch (const std::runtime_error&) { requiredRejected = true; }
    expect(requiredRejected, "Required submissions must report a full queue");
    scheduler.close();
    bool closedRejected = false;
    try { scheduler.tryPost(Priority::visibleChart, job); }
    catch (const std::runtime_error&) { closedRejected = true; }
    expect(closedRejected, "A closed queue must report shutdown even for optional work");
    scheduler.work();
    expect(executed == accepted, "Only accepted jobs should run");
    const auto settled = scheduler.snapshot();
    expect(settled.running == 0 && settled.peakRunning == 1 && settled.finished == accepted,
           "A drained scheduler should retain peak overlap and completed job totals");
}

void testResourceReservations() {
    using chart::ResourceKind;
    chart::ResourceManager memory({105, 40, 60, 200});
    auto chart = memory.tryReserve(ResourceKind::decodedChart, 65);
    auto job = memory.tryReserve(ResourceKind::preparation, 40);
    auto texture = memory.tryReserve(ResourceKind::gpuTexture, 60);
    auto disk = memory.tryReserve(ResourceKind::disk, 150);
    expect(chart && job && texture && disk, "Separate budget domains should admit allocations");
    expect(!memory.tryReserve(ResourceKind::decodedChart, 1), "Decoded charts must leave preparation headroom");
    expect(!memory.tryReserve(ResourceKind::download, 1), "Temporary memory also consumes CPU budget");
    expect(!memory.tryReserve(ResourceKind::gpuStaging, 1), "Staging shares the Vulkan budget");
    expect(!memory.tryReserve(ResourceKind::disk, 51), "Disk cache should respect its own budget");
    expect(memory.snapshot().temporaryBytes == 40 && memory.snapshot().rejected == 4,
           "Resource status should explain rejected allocations");

    std::stop_source stop;
    stop.request_stop();
    expect(!memory.reserve(ResourceKind::completedResult, 1, stop.get_token()),
           "Cancelled work must not block waiting for memory");
    expect(!memory.reserve(ResourceKind::preparation, 41, {}), "An oversized job must fail promptly");
    chart.reset();
    expect(!memory.tryReserve(ResourceKind::decompression, 6), "Temporary work should respect its own cap");
    auto transferred = std::move(*job);
    job.reset();
    expect(memory.snapshot().cpuBytes == 40, "Moving a reservation must preserve its single charge");
    const auto release = memory.snapshot().releaseSequence;
    transferred.shrink(35);
    transferred.shrink(40);
    expect(transferred.bytes() == 35 && memory.snapshot().temporaryBytes == 35 &&
               memory.snapshot().releaseSequence == release + 1,
           "Shrinking must release only the excess and never grow the reservation");
    auto other = memory.tryReserve(ResourceKind::decompression, 5);
    expect(other.has_value(), "Shrinking must make the released capacity available");
    other.reset();
    transferred.reset();
    auto next = memory.reserve(ResourceKind::completedResult, 40, {});
    expect(next && memory.snapshot().cpuBytes == 40, "Retirement must make resources available again");
    next->reclassify(ResourceKind::decodedChart);
    const auto stats = memory.snapshot();
    expect(stats.bytes[static_cast<std::size_t>(ResourceKind::completedResult)] == 0 &&
           stats.bytes[static_cast<std::size_t>(ResourceKind::decodedChart)] == 40 && stats.peakCpuBytes == 105,
           "Queue-to-resident transfers must preserve one allocation charge and its peak");
}

void testSharedMemoryAndAdaptiveConcurrency() {
    using chart::ResourceKind;
    auto memory = std::make_shared<chart::ResourceManager>(chart::ResourceBudgets{100, 20, 100, 200, 110});
    auto chart = memory->tryReserve(ResourceKind::decodedChart, 70);
    expect(chart.has_value(), "An essential chart may use the resident headroom");
    expect(!memory->tryReserve(ResourceKind::decodedChart, 1, Priority::nearbyChart),
           "Speculative work must yield the reserved resident headroom");
    expect(!memory->tryReserve(ResourceKind::gpuTexture, 41),
           "Unified CPU and Vulkan charges must respect their joint capacity");
    auto gpu = memory->tryReserve(ResourceKind::gpuTexture, 40);
    expect(gpu.has_value(), "Joint capacity should admit a fitting texture");
    expect(!memory->reserve(ResourceKind::preparation, 1, {}, Priority::visibleChart, 1ms),
           "A timed reservation must finish when resources remain pinned");
    const auto pressure = memory->snapshot();
    expect(pressure.pending == 0 && pressure.peakPending == 1,
           "A finished reservation wait should remain visible in the peak count");
    const WorkerPool pool(4, memory);
    expect(pool.snapshot().concurrency == std::max(1U, pool.size() / 2),
           "Pressure must reduce preparation concurrency");
    chart.reset();
    gpu.reset();
    expect(pool.snapshot().concurrency == pool.size(), "Concurrency should recover after release");
}

bool awaitState(const auto& ready) {
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!ready()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::yield();
    }
    return true;
}

void testCapacityWake(bool cancelReservation) {
    using chart::ResourceKind;
    auto memory = std::make_shared<chart::ResourceManager>(chart::ResourceBudgets{100, 20, 100, 200});
    auto texture = memory->tryReserve(ResourceKind::gpuTexture, cancelReservation ? 70 : 80);
    expect(texture.has_value(), "The initial GPU charge should fit");
    std::jthread waiter;
    if (cancelReservation) {
        waiter = std::jthread([&](std::stop_token stop) {
            static_cast<void>(memory->reserve(ResourceKind::gpuTexture, 40, stop));
        });
        expect(awaitState([&] { return memory->snapshot().pending != 0; }),
               "The blocked reservation should raise pressure below the byte limit");
    }

    WorkerPool pool(2, memory, WorkerPool::CountPolicy::headless);
    std::promise<void> release;
    const auto started = std::make_shared<std::promise<void>>();
    const auto gate = release.get_future().share();
    auto active = pool.submit(Priority::visibleChart, [gate, started] {
        started->set_value();
        gate.wait();
    });
    expect(started->get_future().wait_for(2s) == std::future_status::ready, "The first worker should run under pressure");
    auto next = pool.submit(Priority::visibleChart, [] {});
    const bool blocked = awaitState([&] { return pool.snapshot().waitingForCapacity == 1; });
    if (cancelReservation) waiter.request_stop();
    else texture->shrink(79);
    const bool resumed = next.wait_for(2s) == std::future_status::ready;
    release.set_value();
    active.get();
    next.get();
    expect(blocked, "The second worker should initially wait for capacity");
    expect(resumed, "Relieving pressure must wake a queued worker before the running job finishes");
}

void testViewportReprioritization() {
    const std::vector<std::string> pending{"A", "B", "C", "D"};
    const std::vector<std::string> stillNeeded{"A", "B", "D"};
    const std::vector<std::string> zoomed{"C", "A", "B"};
    const std::vector<std::string> withoutOldCenter{"C", "A", "D"};
    const std::vector<std::string> panned{"new", "B", "C"};
    const std::vector<std::string> residentView{"A"};
    const auto resident = [](const std::string& cell) { return cell == "A"; };
    const auto neverCancelled = [](const std::string&) { return false; };
    const auto cancelled = [](const std::string& cell) { return cell == "C"; };
    expect(!chart::restartChartBatch(pending, stillNeeded, resident, neverCancelled),
           "Keep the batch when its first needed chart still leads");
    expect(chart::restartChartBatch(pending, zoomed, resident, neverCancelled),
           "Restart in screen order when a different chart takes priority");
    expect(!chart::restartChartBatch(pending, withoutOldCenter, resident, neverCancelled),
           "An offscreen chart can be cancelled while the new center stays in the batch");
    expect(chart::restartChartBatch(pending, withoutOldCenter, resident, cancelled),
           "A chart cancelled in an earlier view must be requested again");
    expect(chart::restartChartBatch(pending, panned, resident, neverCancelled),
           "A newly visible center must preempt preparation for the old view");
    expect(!chart::restartChartBatch(pending, residentView, resident, neverCancelled),
           "A fully resident view needs no replacement batch");
}

} // namespace

int main() {
    try {
        testPackContext();
        testWorkerCap();
        testHeadlessWorkerCount();
        testOverlap(std::min(3U, chart::defaultWorkerCount()), Priority::visibleChart,
                    WorkerPool::CountPolicy::automaticLimit);
        testOverlap(2, Priority::shownRelief, WorkerPool::CountPolicy::headless);
        testPriority();
        testOptionalWorkAtQueueLimit();
        testResourceReservations();
        testSharedMemoryAndAdaptiveConcurrency();
        testCapacityWake(false);
        testCapacityWake(true);
        testViewportReprioritization();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
