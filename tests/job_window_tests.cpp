/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "scheduler/job_window.hpp"

#include <exception>
#include <iostream>
#include <new>
#include <stdexcept>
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

} // namespace

int main() {
    try {
        testWorkerCannotMoveResult();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
