/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "scheduler/scheduler.hpp"

#include <future>
#include <memory>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace chart {

class ResourceManager;

// Available CPUs less one, and at least one.
[[nodiscard]] unsigned defaultWorkerCount() noexcept;

// Shared CPU budget for chart and relief preparation. Download threads are
// separate. Jobs should check their own cancellation before working.
class WorkerPool {
public:
    // In headless mode, zero uses all available CPUs. A positive count is explicit.
    enum class CountPolicy { automaticLimit, headless };

    explicit WorkerPool(unsigned workers = defaultWorkerCount(), std::shared_ptr<ResourceManager> resources = {},
                        CountPolicy policy = CountPolicy::automaticLimit);
    ~WorkerPool();

    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    [[nodiscard]] unsigned size() const noexcept { return size_; }

    [[nodiscard]] SchedulerSnapshot snapshot() const { return scheduler_.snapshot(); }

    // A posted job owns its error reporting. A submitted callable reports its
    // result or exception through the future. A job sees the chart packs of its
    // caller. The pool can be older than the engine that uses it.
    void post(Priority priority, Scheduler::Job job) { scheduler_.post(priority, mounted(std::move(job))); }
    bool tryPost(Priority priority, Scheduler::Job job) { return scheduler_.tryPost(priority, mounted(std::move(job))); }
    [[nodiscard]] std::optional<Scheduler::JobId> tryPostTracked(Priority priority, Scheduler::Job job) {
        return scheduler_.tryPostTracked(priority, mounted(std::move(job)));
    }
    bool cancelQueued(Scheduler::JobId job) { return scheduler_.cancelQueued(job); }
    bool prioritize(Scheduler::JobId job, Priority priority) { return scheduler_.prioritize(job, priority); }
    void reserve(Priority priority, unsigned workers) { scheduler_.reserve(priority, workers); }

    template <class Work>
    auto submit(Priority priority, Work&& work) -> std::future<std::invoke_result_t<Work>> {
        auto job = std::make_shared<std::packaged_task<std::invoke_result_t<Work>()>>(std::forward<Work>(work));
        auto result = job->get_future();
        post(priority, [job] { (*job)(); });
        return result;
    }

private:
    static Scheduler::Job mounted(Scheduler::Job job);

    const unsigned size_;
    Scheduler scheduler_;
    std::vector<std::jthread> workers_;
};

} // namespace chart
