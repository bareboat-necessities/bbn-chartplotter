#pragma once
#include <algorithm>
#include <bbn/chart/engine.hpp>
#include <condition_variable>
#include <deque>
#include <mutex>

namespace bbn::chart {
struct Events::Bus {
    struct Slot {
        std::type_index type;
        std::function<void(const void*)> invoke;
    };
    using Wake = std::shared_ptr<std::function<void()>>;
    using Event = std::variant<EngineStarted, OptionsChanged, OperationCompleted, OperationCancelled, OperationFailed>;
    std::mutex mutex;
    std::condition_variable idle;
    std::vector<std::weak_ptr<Slot>> slots;
    std::deque<Event> queue;
    Wake wake;
    unsigned waking{};
    bool closed{};
    std::uint64_t latestRevision{};

    void publish(Event event) {
        Wake notify;
        {
            std::lock_guard lock(mutex);
            if (closed)
                return;
            if (auto change = std::get_if<OptionsChanged>(&event)) {
                if (change->revision <= latestRevision)
                    return;
                latestRevision = change->revision;
                for (auto& item : queue)
                    if (auto pending = std::get_if<OptionsChanged>(&item)) {
                        pending->revision = std::max(pending->revision, change->revision);
                        return;
                    }
            }
            queue.push_back(std::move(event));
            if (queue.size() == 1 && wake) {
                notify = wake;
                ++waking;
            }
        }
        if (notify) {
            try {
                (*notify)();
            } catch (...) {
            }
            std::lock_guard lock(mutex);
            if (!--waking)
                idle.notify_all();
        }
    }
    void close() {
        Wake old;
        std::unique_lock lock(mutex);
        closed = true;
        old = std::move(wake);
        queue.clear();
        slots.clear();
        idle.wait(lock, [&] { return !waking; });
    }
};
} // namespace bbn::chart
