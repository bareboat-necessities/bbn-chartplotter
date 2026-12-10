/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <array>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>

namespace chart {

// Essential chart and safety overlay work always comes before optional terrain.
enum class Priority : unsigned char { criticalOverlay, visibleChart, shownRelief, visibleRelief, nearbyChart };
inline constexpr std::size_t priorityCount = 5;

namespace scheduler_detail {
inline thread_local Priority runningPriority = Priority::visibleChart;
}

[[nodiscard]] inline Priority currentJobPriority() noexcept { return scheduler_detail::runningPriority; }

struct SchedulerSnapshot {
    std::array<std::size_t, priorityCount> queued{};
    unsigned running{};
    unsigned concurrency{};
    unsigned upperConcurrency{};
};

// The most urgent work a loader has outstanding, including its downloads.
enum class Activity : unsigned char { idle, background, visible };

// A transfer of the given urgency waits while chart work at least as urgent is outstanding.
[[nodiscard]] constexpr bool transferMayRun(Activity transfer, Activity charts) noexcept {
    return charts < transfer;
}

// Keep an active batch when it can already finish the incoming view's first
// missing chart. Otherwise admit a new batch in the incoming screen order.
[[nodiscard]] bool restartChartBatch(std::span<const std::string> pending,
    std::span<const std::string> visible, std::size_t activeSlots,
    const std::function<bool(const std::string&)>& resident);

// Runs queued jobs on the threads that call work(), most urgent first and
// first in first out within a priority. A queued job never waits behind a
// less urgent one. Thread safe.
class Scheduler {
public:
    using Job = std::function<void()>;

    explicit Scheduler(unsigned workers, std::function<bool()> pressured = {});

    // Throws when closed or at the queue limit.
    void post(Priority priority, Job job);
    // Moves the jobs queued at one priority behind those queued at another.
    void requeue(Priority from, Priority to);
    // Keeps `workers` of the workers free of jobs less urgent than `priority`,
    // so work at that priority starts without waiting for a long job to end.
    // At least one worker always stays available. Zero releases them.
    void reserve(Priority priority, unsigned workers);
    // Runs jobs on the calling thread. Returns once nothing can start and
    // either the scheduler is closed or stop is requested.
    void work(std::stop_token stop = {});
    void close();
    [[nodiscard]] SchedulerSnapshot snapshot() const;

private:
    [[nodiscard]] std::optional<std::size_t> runnable() const;
    [[nodiscard]] unsigned concurrency() const;

    const unsigned workers_;
    const std::function<bool()> pressured_;
    mutable std::mutex mutex_;
    std::condition_variable_any changed_;
    std::array<std::deque<Job>, priorityCount> queues_;
    std::array<unsigned, priorityCount> running_{};
    std::array<unsigned, priorityCount> reserved_{};
    bool closed_{};
};

} // namespace chart
