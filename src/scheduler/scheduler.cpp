/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "scheduler/scheduler.hpp"
#include "scheduler/resource_manager.hpp"

#include <algorithm>
#include <exception>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <syncstream>
#include <utility>

namespace chart {

bool restartChartBatch(std::span<const std::string> pending, std::span<const std::string> visible,
                       const std::function<bool(const std::string&)>& resident,
                       const std::function<bool(const std::string&)>& cancelled) {
    const auto next = std::ranges::find_if_not(visible, resident);
    if (next == visible.end()) return false;
    const auto first = std::ranges::find_if(pending, [&](const std::string& cell) {
        return std::ranges::find(visible, cell) != visible.end() && !resident(cell) && !cancelled(cell);
    });
    return first == pending.end() || *first != *next;
}

Scheduler::Scheduler(unsigned workers, std::shared_ptr<ResourceManager> resources)
    : workers_(std::max(1U, workers)), resources_(resources ? resources->state_ : nullptr),
      mutex_(resources_ ? resources_->mutex : localMutex_) {
    if (resources_) {
        const std::lock_guard lock(mutex_);
        auto& schedulers = resources_->schedulers;
        std::erase_if(schedulers, [](const auto& wake) { return wake.expired(); });
        schedulers.push_back(changed_);
    }
}

unsigned Scheduler::concurrency() const {
    // A release cannot race the pressure check and the start of a wait.
    return resources_ && resources_->snapshot.pressured() ? std::max(1U, workers_ / 2) : workers_;
}

SchedulerSnapshot Scheduler::snapshot() const {
    const std::lock_guard lock(mutex_);
    SchedulerSnapshot result{{}, std::accumulate(running_.begin(), running_.end(), 0U),
                             concurrency(), workers_, waitingForCapacity_};
    for (std::size_t i = 0; i < queues_.size(); ++i) result.queued[i] = queues_[i].size();
    result.peakRunning = peakRunning_;
    result.finished = finished_;
    result.finishedJobTime = finishedJobTime_;
    return result;
}

void Scheduler::post(Priority priority, Job job) {
    if (!tryPost(priority, std::move(job))) throw std::runtime_error("Preparation queue is full");
}

bool Scheduler::tryPost(Priority priority, Job job) {
    return tryPostTracked(priority, std::move(job)).has_value();
}

std::optional<Scheduler::JobId> Scheduler::tryPostTracked(Priority priority, Job job) {
    JobId id{};
    {
        const std::lock_guard lock(mutex_);
        if (closed_) throw std::runtime_error("Scheduler is closed");
        const auto queued = std::accumulate(queues_.begin(), queues_.end(), std::size_t{},
                                            [](std::size_t n, const auto& queue) { return n + queue.size(); });
        // Each batch can post one job per worker. Leave room for coexisting
        // chart, relief, and catalogue work while bounding producer mistakes.
        if (queued >= 4 * static_cast<std::size_t>(workers_) + 16) return std::nullopt;
        id = ++nextJobId_;
        queues_[static_cast<std::size_t>(priority)].push_back({id, std::move(job)});
    }
    changed_->notify_one();
    return id;
}

bool Scheduler::cancelQueued(JobId job) {
    Job removed;
    {
        const std::lock_guard lock(mutex_);
        for (auto& queue : queues_) {
            const auto found = std::ranges::find(queue, job, &QueuedJob::id);
            if (found == queue.end()) continue;
            removed = std::move(found->work);
            queue.erase(found);
            break;
        }
    }
    if (removed) changed_->notify_all();
    return static_cast<bool>(removed);
}

bool Scheduler::prioritize(JobId job, Priority priority) {
    {
        const std::lock_guard lock(mutex_);
        auto& target = queues_[static_cast<std::size_t>(priority)];
        for (auto& queue : queues_) {
            const auto found = std::ranges::find(queue, job, &QueuedJob::id);
            if (found == queue.end()) continue;
            if (&target == &queue) return true;
            target.push_back(std::move(*found));
            queue.erase(found);
            changed_->notify_all();
            return true;
        }
    }
    return false;
}

void Scheduler::requeue(Priority from, Priority to) {
    {
        const std::lock_guard lock(mutex_);
        auto& source = queues_[static_cast<std::size_t>(from)];
        auto& target = queues_[static_cast<std::size_t>(to)];
        if (&source == &target || source.empty()) return;
        std::ranges::move(source, std::back_inserter(target));
        source.clear();
    }
    changed_->notify_all();
}

void Scheduler::reserve(Priority priority, unsigned workers) {
    {
        const std::lock_guard lock(mutex_);
        reserved_[static_cast<std::size_t>(priority)] = workers;
    }
    changed_->notify_all();
}

// The most urgent queued job may start unless it would occupy a worker kept
// for more urgent work. Every reservation it passes also binds the less urgent
// jobs, so when it cannot start, none can.
std::optional<std::size_t> Scheduler::runnable(bool& pressureLimited) const {
    const auto queued = std::ranges::find_if(queues_, [](const auto& queue) { return !queue.empty(); });
    if (queued == queues_.end()) return std::nullopt;
    const auto capacity = closed_ ? workers_ : concurrency();
    const auto running = std::accumulate(running_.begin(), running_.end(), 0U);
    if (running >= capacity) {
        pressureLimited = running < workers_;
        return std::nullopt;
    }
    const auto priority = static_cast<std::size_t>(queued - queues_.begin());
    unsigned lessUrgent = 0;
    for (auto level = priorityCount - 1; level > 0; --level) {
        lessUrgent += running_[level];
        const auto available = std::max(1U, capacity - std::min(capacity, reserved_[level - 1]));
        if (level <= priority && lessUrgent >= available) return std::nullopt;
    }
    return priority;
}

void Scheduler::work(std::stop_token stop) {
    std::unique_lock lock(mutex_);
    for (;;) {
        std::optional<std::size_t> next;
        bool gated = false;
        changed_->wait(lock, stop, [&] {
            bool pressureLimited = false;
            next = runnable(pressureLimited);
            if (pressureLimited != gated) {
                if (pressureLimited) ++waitingForCapacity_;
                else --waitingForCapacity_;
                gated = pressureLimited;
            }
            return next.has_value() || closed_;
        });
        if (gated) --waitingForCapacity_;
        if (!next) return;
        auto job = std::move(queues_[*next].front().work);
        queues_[*next].pop_front();
        ++running_[*next];
        peakRunning_ = std::max(peakRunning_, std::accumulate(running_.begin(), running_.end(), 0U));
        lock.unlock();
        const auto started = std::chrono::steady_clock::now();
        const auto previous = std::exchange(scheduler_detail::runningPriority, static_cast<Priority>(*next));
        try {
            job();
        } catch (const std::exception& failure) {
            std::osyncstream(std::cerr) << "Background job failed: " << failure.what() << '\n';
        } catch (...) {
            std::osyncstream(std::cerr) << "Background job failed\n";
        }
        scheduler_detail::runningPriority = previous;
        job = {};
        const auto elapsed = std::chrono::steady_clock::now() - started;
        lock.lock();
        --running_[*next];
        ++finished_;
        finishedJobTime_ += elapsed;
        if (std::ranges::any_of(queues_, [](const auto& queue) { return !queue.empty(); })) changed_->notify_all();
    }
}

void Scheduler::close() {
    {
        const std::lock_guard lock(mutex_);
        closed_ = true;
    }
    changed_->notify_all();
}

} // namespace chart
