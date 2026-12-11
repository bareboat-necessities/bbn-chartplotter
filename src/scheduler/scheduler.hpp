/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>

namespace chart {

class ResourceManager;
namespace resource_detail { struct State; }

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
    unsigned waitingForCapacity{};

    // Lifetime totals. A finished callable may have reported failure through
    // its own result. Elapsed time includes time spent blocked inside jobs.
    unsigned peakRunning{};
    std::size_t finished{};
    std::chrono::steady_clock::duration finishedJobTime{};
};

// The most urgent work a loader has outstanding, including its downloads.
enum class Activity : unsigned char { idle, background, visible };

// A transfer of the given urgency waits while chart work at least as urgent is outstanding.
[[nodiscard]] constexpr bool transferMayRun(Activity transfer, Activity charts) noexcept {
    return charts < transfer;
}

// Keep an active batch if its first remaining chart for the new view is also
// the first chart the new view needs. Cancelled cells cannot rejoin that batch.
[[nodiscard]] bool restartChartBatch(std::span<const std::string> pending,
    std::span<const std::string> visible, const std::function<bool(const std::string&)>& resident,
    const std::function<bool(const std::string&)>& cancelled);

// Runs queued jobs on the threads that call work(), most urgent first and
// first in first out within a priority. A queued job never waits behind a
// less urgent one. Thread safe.
class Scheduler {
public:
    using Job = std::function<void()>;

    explicit Scheduler(unsigned workers, std::shared_ptr<ResourceManager> resources = {});

    // Throws when closed or at the queue limit.
    void post(Priority priority, Job job);
    // Optional work can run inline when the queue is full. A closed scheduler still throws.
    bool tryPost(Priority priority, Job job);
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
    [[nodiscard]] std::optional<std::size_t> runnable(bool& pressureLimited) const;
    [[nodiscard]] unsigned concurrency() const;

    const unsigned workers_;
    const std::shared_ptr<resource_detail::State> resources_;
    std::mutex localMutex_;
    std::mutex& mutex_;
    const std::shared_ptr<std::condition_variable_any> changed_{std::make_shared<std::condition_variable_any>()};
    std::array<std::deque<Job>, priorityCount> queues_;
    std::array<unsigned, priorityCount> running_{};
    std::array<unsigned, priorityCount> reserved_{};
    unsigned waitingForCapacity_{};
    bool closed_{};
    unsigned peakRunning_{};
    std::size_t finished_{};
    std::chrono::steady_clock::duration finishedJobTime_{};
};

} // namespace chart
