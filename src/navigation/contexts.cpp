#include "navigation/contexts.hpp"
#include "charts/world_coastline.hpp"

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

void Contexts::stations(std::shared_ptr<const hydro::Scene> scene) {
    std::lock_guard lock(mutex_);
    const auto now = Clock::now();
    if (stations_==scene && (!scene || now < refresh_)) return;
    stations_ = std::move(scene);
    refresh_ = now+55s;
    for (auto& slot : slots_) if (slot.result.position) slot.pending = true;
    ready_.notify_one();
}

void Contexts::submit(Context context, std::optional<GeoPoint> p) {
    std::lock_guard lock(mutex_);
    auto& slot = slots_[static_cast<unsigned>(context)];
    if (p == slot.result.position) return;
    slot.result.position = p;
    slot.result.sampled = std::chrono::system_clock::now();
    slot.result.details.reset();
    slot.result.water.reset();
    slot.result.unavailable = false;
    slot.pending = p.has_value();
    ready_.notify_one();
}

void Contexts::run(std::stop_token stop) {
    std::unique_ptr<FeatureStore> store;
    std::optional<GeographicCache> cache;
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
        const auto scene = stations_;
        const bool landDue = now >= job->nextShore;
        job->nextQuery = now + (job == &slots_[1] ? 100ms : 200ms);
        if (landDue) job->nextShore = now + 2min;
        std::shared_ptr<const Geography> details;
        std::shared_ptr<const ShoreResult> shore;
        std::shared_ptr<const Water> water;
        for (const auto& s : slots_) {
            if (s.result.details && s.result.details->origin == p &&
                std::chrono::system_clock::now() - s.result.details->updated < 1s) details = s.result.details;
            if (s.result.position == p && s.result.water && s.result.water->source == scene &&
                std::chrono::system_clock::now()-s.result.water->evaluated < 30s) water = s.result.water;
            if (s.result.shore && s.result.shore->origin == p && now < s.nextShore && &s != job &&
                std::chrono::system_clock::now()-s.result.shore->updated < 1s)
                shore = s.result.shore;
        }
        lock.unlock();
        try {
            if (!store) {
                store = std::make_unique<FeatureStore>(database_, FeatureStore::Mode::readOnly);
                cache.emplace(*store);
            }
            if (!details) details = cache->depth(p,stop);
            if (landDue && !shore && !stop.stop_requested())
                shore = cache->shore(p,stop);
        } catch (const std::exception&) {
            cache.reset();
            store.reset();
        }
        try {
            if (scene && !water && !stop.stop_requested())
                water = std::make_shared<Water>(waterAt(store.get(),scene,p,
                    std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()),stop));
            if (landDue && (!shore || !shore->land) && (!details || details->charts.empty()) && !stop.stop_requested())
                shore = std::make_shared<ShoreResult>(coarseShore(p,worldCoastline()));
        } catch (const std::exception&) {
            // Retain any independent chart observations when a fallback is unavailable.
        }
        lock.lock();
        if (landDue && shore) job->result.shore = std::move(shore);
        if (job->result.position == p && stations_==scene) {
            job->result.water = std::move(water);
            job->result.details = std::move(details);
            job->result.unavailable = !job->result.details;
            job->pending = false;
        }
        lock.unlock();
        if (!stop.stop_requested() && wake_) wake_();
        lock.lock();
    }
}
}
