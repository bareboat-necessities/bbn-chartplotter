// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#ifdef __linux__
#include <fstream>
#include <string>
#endif
#include <string_view>

namespace chart::prep {

// Process-wide counters for the single --prepare-cached ENC phase. Timings
// include nested operations and overlapping workers, so they are not additive.
inline std::atomic_bool enabled{};
struct Counter {
    std::string_view name;
    std::atomic_uint64_t calls{}, ns{};
    std::atomic_uint running{};
};
inline Counter extract{"extract"}, fingerprint{"fingerprint"}, lock{"cache-lock"},
    memory{"memory-reserve"}, decode{"decode"}, mesh{"mesh"}, stage{"source-stage"},
    groupSync{"group-sync"}, fileSync{"file-sync"}, directorySync{"directory-sync"}, publish{"publish"},
    activate{"inventory-activate"}, commit{"feature-commit"}, writerWait{"writer-limit-wait"};
inline std::atomic_uint active{}, peak{};

class Timer {
    using Clock = std::chrono::steady_clock;
    Counter* counter_;
    Clock::time_point start_;

public:
    explicit Timer(Counter& counter, bool measure = true)
        : counter_(measure && enabled.load(std::memory_order_relaxed) ? &counter : nullptr),
          start_(counter_ ? Clock::now() : Clock::time_point{}) {
        if (counter_) ++counter_->running;
    }
    Timer(const Timer&) = delete;
    Timer& operator=(const Timer&) = delete;
    ~Timer() {
        if (!counter_) return;
        counter_->ns += std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start_).count();
        ++counter_->calls;
        --counter_->running;
    }
};

struct Session {
#ifdef __linux__
    static std::uint64_t written() {
        std::ifstream io("/proc/self/io");
        std::string name;
        std::uint64_t value;
        while (io >> name >> value) if (name == "write_bytes:") return value;
        return 0;
    }
    std::uint64_t before{};
#endif
    explicit Session(bool profile) {
#ifdef __linux__
        if (profile) before = written();
#endif
        enabled = profile;
    }
    ~Session() {
        if (!enabled.exchange(false)) return;
        std::clog << "ENC stages | summed worker ms (calls)";
        for (auto* c : {&extract, &fingerprint, &lock, &memory, &decode, &mesh, &stage,
                        &fileSync, &directorySync, &groupSync, &publish, &activate, &commit, &writerWait}) {
            std::clog << " | " << c->name << ' ' << c->ns.exchange(0) / 1000000
                      << " (" << c->calls.exchange(0) << ')';
        }
#ifdef __linux__
        const auto after = written();
        if (after >= before) std::clog << " | Linux write_bytes " << after - before;
#endif
        std::clog << " | peak feature writers " << peak.exchange(0) << '\n';
    }
};
} // namespace chart::prep
