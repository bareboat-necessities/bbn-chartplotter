/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "scheduler/job_window.hpp"
#include "charts/cached_preparation.hpp"

#include <atomic>
#include <chrono>
#include <exception>
#include <iostream>
#include <new>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Result {
    Result() = default;
    explicit Result(int number) : number(number) {}
    Result(Result&& other) {
        if (rejectWorkerMove) throw std::bad_alloc{};
        number = other.number;
        error = std::move(other.error);
    }
    Result& operator=(Result&&) = default;

    static inline thread_local bool rejectWorkerMove{};
    int number{};
    std::exception_ptr error;
};

void testCachedAdmission() {
    constexpr std::size_t mib = 1U << 20;
    expect(chart::cachedPreparationBudget(192 * mib, 40, 16ULL << 30) == 1024 * mib,
           "Large headless pools must scale the automatic preparation budget");
    expect(chart::cachedPreparationBudget(192 * mib, 40, 4ULL << 30) == 512 * mib,
           "Automatic preparation exceeded the physical memory allowance");
    expect(chart::cachedPreparationBudget(192 * mib, 40, 0) == 192 * mib,
           "Unknown physical memory changed the baseline");

    // Keep a quarter of the pool free for the viewer even with a deep idle queue.
    chart::CachedPreparationWindow idle(128 * mib, true);
    for (int i = 0; i < 3; ++i) expect(idle.admit(10 * mib), "Idle decoder admission was too restrictive");
    expect(!idle.admit(10 * mib), "Idle mesh work consumed the viewport reserve");
    idle.release(10 * mib);
    expect(idle.admit(10 * mib), "A completed idle mesh did not return its slot");

    chart::WorkerPool workers(40, {}, chart::WorkerPool::CountPolicy::headless);
    chart::CachedPreparationWindow memory(192 * mib);
    chart::JobWindow<Result> window(workers);
    unsigned active = 0, peak = 0, completed = 0;
    const auto bytes = [](std::size_t index) { return (index == 12 ? 200 : 10) * mib; };
    window.run(192, {}, [&](std::size_t i) {
        if (!memory.admit(bytes(i))) return false;
        peak = std::max(peak, ++active);
        if (i == 12) expect(active == 1, "Oversize cell did not run alone");
        window.post(i, chart::Priority::visibleChart, [i] {
            if (i == 12) throw std::runtime_error("oversize");
            return Result(1);
        });
        return true;
    }, [&](std::size_t i, Result result) {
        memory.release(bytes(i));
        --active;
        ++completed;
        expect(bool(result.error) == (i == 12), "Unexpected cell result");
        return true;
    });
    expect(peak == 4 && active == 0 && completed == 192, "Incorrect cached admission or lost cells");
}

void testWorkerCannotMoveResult() {
    chart::WorkerPool workers(1);
    chart::JobWindow<Result> window(workers);
    std::size_t seen = 0;
    window.run(2, {}, [&](std::size_t index) {
        window.post(index, chart::Priority::visibleChart, [index] {
            Result::rejectWorkerMove = index == 0;
            return Result(42);
        });
        return true;
    }, [&](std::size_t index, Result result) {
        ++seen;
        if (index == 0) {
            expect(result.error != nullptr, "Failed result transfer must reach the coordinator");
            try {
                std::rethrow_exception(result.error);
            } catch (const std::bad_alloc&) {
                return true;
            }
        }
        expect(result.number == 42 && !result.error, "The next preparation must still complete");
        return true;
    });
    expect(seen == 2, "The window must finish every admitted index");
}

// A batch can leave workers free for a view that needs them.
void testJobLimit() {
    chart::WorkerPool workers(4, {}, chart::WorkerPool::CountPolicy::headless);
    for (const int limit : {2, 9, 0}) {
        const int allowed = limit == 2 ? 2 : 4;
        std::atomic_int active{}, peak{};
        std::size_t seen = 0;
        chart::JobWindow<Result> window(workers, 0, limit);
        window.run(40, {}, [&](std::size_t index) {
            window.post(index, chart::Priority::visibleChart, [&] {
                const int now = ++active;
                for (int last = peak; last < now && !peak.compare_exchange_weak(last, now);) {}
                // Hold the first jobs until all permitted workers have one.
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                while (peak < allowed && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                --active;
                return Result(1);
            });
            return true;
        }, [&](std::size_t, Result) { return ++seen, true; });
        expect(seen == 40 && peak <= allowed, "A batch ran more jobs than its limit");
        expect(peak == allowed, "A batch did not use the workers that it may");
    }
}

} // namespace

int main() {
    try {
        testCachedAdmission();
        testWorkerCannotMoveResult();
        testJobLimit();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
