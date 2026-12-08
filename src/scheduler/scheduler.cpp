#include "scheduler/scheduler.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace chart {

void Scheduler::post(Priority priority, Job job) {
    {
        const std::lock_guard lock(mutex_);
        if (closed_) throw std::runtime_error("Scheduler is closed");
        queues_[static_cast<std::size_t>(priority)].push_back(std::move(job));
    }
    ready_.notify_one();
}

std::optional<Scheduler::Job> Scheduler::take(std::stop_token stop) {
    const auto queued = [this] { return std::ranges::find_if(queues_, [](const auto& queue) { return !queue.empty(); }); };
    std::unique_lock lock(mutex_);
    ready_.wait(lock, stop, [&] { return closed_ || queued() != queues_.end(); });
    const auto queue = queued();
    if (queue == queues_.end()) return std::nullopt;
    auto job = std::move(queue->front());
    queue->pop_front();
    return job;
}

void Scheduler::close() {
    {
        const std::lock_guard lock(mutex_);
        closed_ = true;
    }
    ready_.notify_all();
}

} // namespace chart
