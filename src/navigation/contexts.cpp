#include "navigation/contexts.hpp"

namespace chart::navigation {
using namespace std::chrono_literals;

Contexts::Contexts(std::filesystem::path database, std::function<void()> wake)
    : database_(std::move(database)), wake_(std::move(wake)),
      worker_([this](std::stop_token stop) { run(stop); }) {}

Contexts::~Contexts() {
    std::lock_guard lock(mutex_);
    worker_.request_stop();
    ready_.notify_all();
}

ContextResult Contexts::read(Context context) const {
    std::lock_guard lock(mutex_);
    return slots_[static_cast<unsigned>(context)].result;
}

void Contexts::submit(Context context, std::optional<GeoPoint> p) {
    std::lock_guard lock(mutex_);
    auto& slot = slots_[static_cast<unsigned>(context)];
    if (p == slot.result.position) return;
    slot.result.position = p;
    slot.result.sampled = std::chrono::system_clock::now();
    slot.result.details.reset();
    slot.result.unavailable = false;
    slot.pending = p.has_value();
    ready_.notify_one();
}

void Contexts::run(std::stop_token stop) {
    std::unique_ptr<FeatureStore> store;
    std::unique_lock lock(mutex_);
    while (!stop.stop_requested()) {
        auto deadline = Clock::time_point::max();
        Slot* job{};
        const auto now = Clock::now();
        for (unsigned i : {2u, 0u, 1u}) {
            auto& s = slots_[i];
            if (!s.result.position) continue;
            auto due = s.pending ? s.nextQuery : s.nextShore;
            if (due <= now) { job = &s; break; }
            deadline = std::min(deadline, due);
        }
        if (!job) {
            ready_.wait_until(lock, deadline);
            continue;
        }
        const auto p = *job->result.position;
        const bool landDue = now >= job->nextShore;
        job->nextQuery = now + (job == &slots_[1] ? 100ms : 200ms);
        if (landDue) job->nextShore = now + 2min;
        std::shared_ptr<const Geography> details;
        std::shared_ptr<const ShoreResult> shore;
        for (const auto& s : slots_) {
            if (s.result.details && s.result.details->origin == p &&
                std::chrono::system_clock::now() - s.result.details->updated < 1s) details = s.result.details;
            if (s.result.shore && s.result.shore->origin == p && now < s.nextShore && &s != job)
                shore = s.result.shore;
        }
        lock.unlock();
        try {
            if (!store) store = std::make_unique<FeatureStore>(database_, FeatureStore::Mode::readOnly);
            if (!details) details = std::make_shared<Geography>(geography(*store, p, 250, stop));
            if (landDue && !shore && !stop.stop_requested())
                shore = std::make_shared<ShoreResult>(nearestLand(*store, p, stop));
        } catch (const std::exception&) {
            store.reset();
        }
        lock.lock();
        if (landDue && shore) job->result.shore = std::move(shore);
        if (job->result.position == p) {
            job->result.details = std::move(details);
            job->result.unavailable = !job->result.details;
            job->pending = false;
        }
        lock.unlock();
        if (!stop.stop_requested()) wake_();
        lock.lock();
    }
}
}
