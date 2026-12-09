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
#include <stop_token>

namespace chart {

// Classes of CPU work, most urgent first. Relief is shown once the view tilts
// into relief mode; before that it is prepared behind the visible charts.
enum class Priority : unsigned char { shownRelief, visibleChart, visibleRelief, nearbyChart };
inline constexpr std::size_t priorityCount = 4;

// The most urgent work a loader has outstanding, including its downloads.
enum class Activity : unsigned char { idle, background, visible };

// A transfer of the given urgency waits while chart work at least as urgent is outstanding.
[[nodiscard]] constexpr bool transferMayRun(Activity transfer, Activity charts) noexcept {
    return charts < transfer;
}

// Runs queued jobs on the threads that call work(), most urgent first and
// first in first out within a priority. A queued job never waits behind a
// less urgent one. Thread safe.
class Scheduler {
public:
    using Job = std::function<void()>;

    explicit Scheduler(unsigned workers);

    // Throws once closed.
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

private:
    [[nodiscard]] std::optional<std::size_t> runnable() const;

    const unsigned workers_;
    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::array<std::deque<Job>, priorityCount> queues_;
    std::array<unsigned, priorityCount> running_{};
    std::array<unsigned, priorityCount> reserved_{};
    bool closed_{};
};

} // namespace chart
