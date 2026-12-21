/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/feature_store/statement.hpp"
#include "scheduler/resource_manager.hpp"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <future>
#include <thread>

namespace chart::feature_store_detail {

// One queue per managed feature connection. Callers keep source leases and
// reservations through completion. A task never waits for a chart-pool job.
class FeatureWriter {
    using Task = std::packaged_task<FeatureStore::StageResult()>;
    struct Job { Priority priority; Task task; };
    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::deque<Job> queue_;
    bool closing_{};
    // Runs on the writer thread once no task arrived for a short while.
    // A shared transaction can stay open across consecutive tasks until then.
    std::function<void()> idle_;
    std::thread thread_{[this] {
        bool settled = true;
        for (;;) {
            std::unique_lock lock(mutex_);
            const auto ready = [&] { return closing_ || !queue_.empty(); };
            if (settled) {
                changed_.wait(lock, ready);
            } else if (!changed_.wait_for(lock, lingerTime, ready)) {
                lock.unlock();
                idle_();
                settled = true;
                continue;
            }
            if (queue_.empty()) {
                lock.unlock();
                if (!settled) idle_();
                return;
            }
            auto job = std::move(queue_.front());
            queue_.pop_front();
            lock.unlock();
            changed_.notify_all();
            job.task();
            settled = !idle_;
        }
    }};

public:
    static constexpr std::chrono::milliseconds lingerTime{200};
    explicit FeatureWriter(std::function<void()> idle = {}) : idle_(std::move(idle)) {}
    ~FeatureWriter() {
        {
            std::lock_guard lock(mutex_);
            closing_ = true;
        }
        changed_.notify_all();
        thread_.join();
    }

    FeatureStore::StageResult submit(Task task, std::stop_token stop, const FeatureStore::WhileQueued& work) {
        const auto priority = currentJobPriority();
        auto done = task.get_future();
        {
            std::unique_lock lock(mutex_);
            changed_.wait(lock, stop, [&] { return queue_.size() < 64; });
            checkStop(stop);
            const auto at = std::ranges::find_if(queue_, [&](const Job& job) { return job.priority > priority; });
            queue_.insert(at, Job{priority, std::move(task)});
        }
        changed_.notify_all();
        // The task borrows the producer's encoded rows. Even failed
        // portrayal must keep them alive until the last SQLite step.
        try {
            if (work) work();
        } catch (...) {
            done.wait();
            throw;
        }
        return done.get();
    }
};

} // namespace chart::feature_store_detail
