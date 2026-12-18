#include "hydro/worker.hpp"
namespace chart::hydro {
using namespace std::chrono_literals;

Worker::Worker(std::filesystem::path cache, bool offline, unsigned days, Provider provider, std::function<void()> wake)
    : cache_(std::move(cache)), offline_(offline), days_(days), provider_(provider), wake_(std::move(wake)),
      thread_([this](std::stop_token stop) { run(stop); }) {}
Worker::~Worker() {
    std::lock_guard guard(mutex_);
    thread_.request_stop();
    cancel_.request_stop();
    ready_.notify_all();
}
std::shared_ptr<const Scene> Worker::read() const {
    std::lock_guard guard(mutex_);
    return scene_;
}
void Worker::request(GeoPoint p, bool tides, bool currents, bool idle) {
    std::lock_guard guard(mutex_);
    if (idle == idle_ && tides == tides_ && currents == currents_ && location_ &&
        std::abs(p.latitude-location_->latitude)<.02 &&
        std::abs(std::remainder(p.longitude-location_->longitude,360.))<.02) return;
    idle_ = idle;
    location_ = p;
    tides_ = tides;
    currents_ = currents;
    ++revision_;
    cancel_.request_stop();
    ready_.notify_one();
}
void Worker::run(std::stop_token stop) {
    std::unique_lock lock(mutex_);
    while (!stop.stop_requested()) {
        ready_.wait(lock,[&] { return stop.stop_requested() || (idle_ && (tides_ || currents_)); });
        if (stop.stop_requested()) break;
        auto revision = revision_;
        auto changed = [&] { return revision_ != revision || stop.stop_requested(); };
        if (ready_.wait_for(lock, 750ms, changed)) continue;
        cancel_ = {};
        auto token = cancel_.get_token();
        auto p = *location_;
        bool tides = tides_, currents = currents_;
        lock.unlock();
        auto next = std::make_shared<Scene>();
        auto fetch = [&](Product product, Report& report) {
            if (token.stop_requested()) return;
            try {
                Request request{product,p,days_,offline_};
                request.provider = provider_;
                report = prepare(cache_,request,token);
            }
            catch (const std::exception& e) { next->error = e.what(); }
        };
        if (tides) fetch(Product::tide,next->tides);
        if (currents) fetch(Product::current,next->currents);
        lock.lock();
        if (changed()) continue;
        scene_ = std::move(next);
        lock.unlock();
        wake_();
        lock.lock();
        for (int i=0; i<30 && !changed(); ++i) {
            if (ready_.wait_for(lock, 1min, changed)) break;
            lock.unlock();
            wake_();
            lock.lock();
        }
    }
}
}
