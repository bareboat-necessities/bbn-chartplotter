#pragma once

#include <future>
#include <system_error>
#include <vector>

namespace chart {
// Each invocation drains the same work queue. Count the calling thread
// against the budget. If a helper cannot start, the others take its work.
// The async futures join on scope exit, including during exception unwinding.
template <class Work> void runWorkers(unsigned count, const Work& work) {
    std::vector<std::future<void>> helpers;
    for (unsigned i = 1; i < count; ++i) {
        try {
            helpers.push_back(std::async(std::launch::async, work));
        } catch (const std::system_error&) {
            break;
        }
    }
    work();
    for (auto& helper : helpers) helper.get();
}
} // namespace chart
