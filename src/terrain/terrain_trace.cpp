/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "terrain/terrain_trace.hpp"

#include <atomic>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <locale>
#include <mutex>
#include <string>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace chart::terrain_trace {
namespace {

struct Event {
    const char* stage;
    TimePoint begin, end;
    std::optional<TerrainTileId> tile;
    std::int64_t value;
    std::uint64_t frame;
    unsigned thread;
};

std::int64_t microseconds(Clock::duration interval) {
    return std::chrono::duration_cast<std::chrono::microseconds>(interval).count();
}

class Trace {
public:
    Trace() : path_(outputPath()) { events_.reserve(4096); }

    ~Trace() {
        try {
            write();
        } catch (...) {
            std::fprintf(stderr, "Could not write terrain trace to %s\n", path_.c_str());
        }
    }

    void append(Event event) noexcept {
        const std::lock_guard lock(mutex_);
        if (events_.size() < 262144) {
            try {
                events_.push_back(event);
                if (events_.size() == 1 || event.begin < origin_) origin_ = event.begin;
                return;
            } catch (const std::bad_alloc&) {
                // Profiling must not interfere with terrain work under memory pressure.
            }
        }
        ++dropped_;
    }

private:
    void write() const {
        std::ofstream out(path_);
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out.imbue(std::locale::classic());
        out << "{\"displayTimeUnit\":\"ms\",\"droppedEvents\":" << dropped_ << ",\"traceEvents\":[\n";
        const auto pid = chart::platform::getpid();
        bool first = true;
        for (const auto& event : events_) {
            if (!first) out << ",\n";
            first = false;
            out << "{\"name\":" << std::quoted(event.stage) << ",\"cat\":\"terrain\",\"ts\":"
                << microseconds(event.begin - origin_) << ",\"pid\":" << pid << ",\"tid\":" << event.thread;
            if (event.end == TimePoint{}) {
                out << ",\"ph\":\"i\",\"s\":\"t\"";
            } else {
                out << ",\"ph\":\"X\",\"dur\":" << microseconds(event.end - event.begin);
            }
            out << ",\"args\":{\"value\":" << event.value;
            if (event.tile) {
                out << ",\"zoom\":" << event.tile->zoom << ",\"x\":" << event.tile->x
                    << ",\"y\":" << event.tile->y;
            }
            if (event.frame) out << ",\"frame\":" << event.frame;
            out << "}}";
        }
        out << "\n]}\n";
        out.close();
    }

    std::string path_;
    std::mutex mutex_;
    std::vector<Event> events_;
    TimePoint origin_{};
    std::uint64_t dropped_{};
};

} // namespace

void record(const char* stage, TimePoint begin, TimePoint end, std::optional<TerrainTileId> tile,
            std::int64_t value, std::uint64_t frame) noexcept {
    try {
        static Trace trace;
        static std::atomic<unsigned> nextThread{1};
        thread_local const unsigned thread = nextThread.fetch_add(1, std::memory_order_relaxed);
        trace.append({stage, begin, end, tile, value, frame, thread});
    } catch (...) {
        // Trace creation is best effort, including during an out-of-memory condition.
    }
}

} // namespace chart::terrain_trace
