/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "scheduler/scheduler.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace chart {

Scheduler::Scheduler(unsigned workers) : workers_(std::max(1U, workers)) {}

void Scheduler::post(Priority priority, Job job) {
    {
        const std::lock_guard lock(mutex_);
        if (closed_) throw std::runtime_error("Scheduler is closed");
        queues_[static_cast<std::size_t>(priority)].push_back(std::move(job));
    }
    changed_.notify_one();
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
    changed_.notify_all();
}

void Scheduler::reserve(Priority priority, unsigned workers) {
    {
        const std::lock_guard lock(mutex_);
        reserved_[static_cast<std::size_t>(priority)] = workers;
    }
    changed_.notify_all();
}

// The most urgent queued job may start unless it would occupy a worker kept
// for more urgent work. Every reservation it passes also binds the less urgent
// jobs, so when it cannot start, none can.
std::optional<std::size_t> Scheduler::runnable() const {
    const auto queued = std::ranges::find_if(queues_, [](const auto& queue) { return !queue.empty(); });
    if (queued == queues_.end()) return std::nullopt;
    const auto priority = static_cast<std::size_t>(queued - queues_.begin());
    unsigned lessUrgent = 0;
    for (auto level = priorityCount - 1; level > 0; --level) {
        lessUrgent += running_[level];
        const auto available = std::max(1U, workers_ - std::min(workers_, reserved_[level - 1]));
        if (level <= priority && lessUrgent >= available) return std::nullopt;
    }
    return priority;
}

void Scheduler::work(std::stop_token stop) {
    std::unique_lock lock(mutex_);
    for (;;) {
        std::optional<std::size_t> next;
        changed_.wait(lock, stop, [&] { return (next = runnable()).has_value() || closed_; });
        if (!next) return;
        auto job = std::move(queues_[*next].front());
        queues_[*next].pop_front();
        ++running_[*next];
        lock.unlock();
        job();
        job = {};
        lock.lock();
        --running_[*next];
        if (std::ranges::any_of(queues_, [](const auto& queue) { return !queue.empty(); })) changed_.notify_all();
    }
}

void Scheduler::close() {
    {
        const std::lock_guard lock(mutex_);
        closed_ = true;
    }
    changed_.notify_all();
}

} // namespace chart
