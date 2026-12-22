#pragma once
#include "hydro/hydro.hpp"
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

namespace chart::hydro {
struct Scene {
    Report tides, currents;
    std::string error;
};
class Worker {
public:
    Worker(std::filesystem::path cache, bool offline, unsigned days, Provider provider, std::function<void()> wake);
    ~Worker();
    // idle only lets a new pass start. A pass that has started continues
    // until the view moves to another area or the requested products change.
    void request(GeoPoint center, bool tides, bool currents, bool idle, std::optional<GeoPoint> boat = {});
    std::shared_ptr<const Scene> read() const;
    // True while the stations for the latest request are not yet complete.
    bool pending() const;
    bool evaluationOnly() const { return provider_==Provider::canada; }
private:
    void run(std::stop_token);
    bool publish(std::shared_ptr<const Scene>, std::uint64_t revision, bool complete);
    std::filesystem::path cache_;
    bool offline_;
    unsigned days_;
    Provider provider_;
    std::function<void()> wake_;
    mutable std::mutex mutex_;
    std::condition_variable ready_;
    std::stop_source cancel_;
    std::optional<GeoPoint> location_, boat_;
    bool tides_{}, currents_{}, idle_{};
    std::uint64_t revision_{}, complete_{};
    std::chrono::steady_clock::time_point changed_{};
    std::shared_ptr<const Scene> scene_;
    std::jthread thread_;
};
}
