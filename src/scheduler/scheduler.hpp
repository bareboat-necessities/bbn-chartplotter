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

// Classes of CPU work, most urgent first.
enum class Priority : unsigned char { visibleChart, visibleRelief, nearbyChart };
inline constexpr std::size_t priorityCount = 3;

// The most urgent work a loader has outstanding, including its downloads.
enum class Activity : unsigned char { idle, background, visible };

// A transfer of the given urgency waits while chart work at least as urgent is outstanding.
[[nodiscard]] constexpr bool transferMayRun(Activity transfer, Activity charts) noexcept {
    return charts < transfer;
}

// Orders queued jobs by priority, first in first out within a priority. Thread safe.
class Scheduler {
public:
    using Job = std::function<void()>;

    // Throws once closed.
    void post(Priority priority, Job job);
    // Waits for the most urgent queued job. Returns nothing once the queue is
    // empty and either the scheduler is closed or stop is requested.
    [[nodiscard]] std::optional<Job> take(std::stop_token stop = {});
    void close();

private:
    std::mutex mutex_;
    std::condition_variable_any ready_;
    std::array<std::deque<Job>, priorityCount> queues_;
    bool closed_{};
};

} // namespace chart
