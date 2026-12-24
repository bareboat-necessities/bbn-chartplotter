/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "scheduler/worker_pool.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <exception>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <stop_token>
#include <utility>

namespace chart {

// Runs a batch of indexed jobs with at most one in flight per worker. Jobs are
// admitted in index order whenever a slot frees, and results are delivered as
// they finish, lowest finished index first. A slow job therefore occupies one
// slot and never holds back later jobs. Callers that need results in order
// place them by index. A job's exception is stored in Result::error.
template <class Result>
class JobWindow {
    struct Slot {
        std::optional<Result> result;
        std::exception_ptr error;
        bool ready{};
    };
    using Slots = std::map<std::size_t, Slot>;

public:
    // Each admission pass skips at most `lookahead` inputs that are not ready
    // yet, by default as many as there are workers. `limit` keeps the batch
    // from using every worker.
    explicit JobWindow(WorkerPool& pool, std::size_t lookahead = 0, std::size_t limit = 0)
        : pool_(pool), capacity_(limit != 0 ? std::min<std::size_t>(limit, pool.size()) : pool.size()),
          lookahead_(lookahead != 0 ? lookahead : capacity_) {}

    ~JobWindow() { wait(); }

    JobWindow(const JobWindow&) = delete;
    JobWindow& operator=(const JobWindow&) = delete;

    // A stopped run() returns while its last jobs are still running.
    void wait() {
        std::unique_lock lock(mutex_);
        changed_.wait(lock, [&] { return running_ == 0; });
    }

    // An input became ready; offer waiting indices again.
    void wake() {
        const std::lock_guard lock(mutex_);
        ++generation_;
        changed_.notify_all();
    }

    template <class Work>
    void post(std::size_t index, Priority priority, Work work) {
        Slot* slot;
        {
            const std::lock_guard lock(mutex_);
            const auto [position, fresh] = slots_.try_emplace(index);
            if (!fresh) throw std::logic_error("Job window index is already in use");
            slot = &position->second;
            ++running_;
        }
        try {
            pool_.post(priority, [this, slot, work = std::move(work)]() mutable {
                try {
                    slot->result.emplace(work());
                } catch (...) {
                    slot->error = std::current_exception();
                }
                // The coordinator allocated the slot before posting. Once
                // ready, its result and error are owned by the coordinator.
                const std::lock_guard lock(mutex_);
                slot->ready = true;
                --running_;
                ++generation_;
                changed_.notify_all();
            });
        } catch (...) {
            const std::lock_guard lock(mutex_);
            slots_.erase(index);
            --running_;
            changed_.notify_all();
            throw;
        }
    }

    // Finishes an admitted index without running a job.
    void complete(std::size_t index, Result result) {
        const std::lock_guard lock(mutex_);
        if (!slots_.try_emplace(index, Slot{std::move(result), {}, true}).second) {
            throw std::logic_error("Job window index is already in use");
        }
        ++generation_;
        changed_.notify_all();
    }

    // submit(index) returns false for an input that is not ready; it is
    // offered again after wake(). Otherwise it must post or complete the
    // index exactly once. deliver(index, result) returns false to submit the
    // index again. Callbacks run on the calling thread.
    template <class Submit, class Deliver>
    void run(std::size_t count, std::stop_token stop, Submit submit, Deliver deliver) {
        std::set<std::size_t> waiting;
        std::size_t fresh = 0;
        std::size_t inFlight = 0;
        std::size_t delivered = 0;
        while (delivered < count && !stop.stop_requested()) {
            const auto generation = currentGeneration();
            auto retry = waiting.begin();
            for (std::size_t skipped = 0; inFlight < capacity_ && skipped < lookahead_ &&
                                          !stop.stop_requested();) {
                const bool isFresh = retry == waiting.end();
                if (isFresh && fresh == count) break;
                const auto index = isFresh ? fresh : *retry;
                if (submit(index)) {
                    ++inFlight;
                    if (isFresh) ++fresh;
                    else retry = waiting.erase(retry);
                } else {
                    ++skipped;
                    if (isFresh) waiting.insert(waiting.end(), fresh++);
                    else ++retry;
                }
            }
            typename Slots::node_type ready;
            {
                std::unique_lock lock(mutex_);
                const auto first = std::ranges::find_if(slots_, [](const auto& item) { return item.second.ready; });
                if (first == slots_.end()) {
                    changed_.wait(lock, stop, [&] { return generation_ != generation; });
                    continue;
                }
                ready = slots_.extract(first);
            }
            --inFlight;
            auto& slot = ready.mapped();
            if (deliver(ready.key(), slot.result ? std::move(*slot.result) : failed(std::move(slot.error)))) {
                ++delivered;
            } else {
                waiting.insert(ready.key());
            }
        }
    }

private:
    static Result failed(std::exception_ptr error) {
        Result result{};
        result.error = std::move(error);
        return result;
    }

    std::size_t currentGeneration() {
        const std::lock_guard lock(mutex_);
        return generation_;
    }

    WorkerPool& pool_;
    const std::size_t capacity_;
    const std::size_t lookahead_;
    std::mutex mutex_;
    std::condition_variable_any changed_;
    Slots slots_;
    std::size_t running_{};
    std::size_t generation_{};
};

} // namespace chart
