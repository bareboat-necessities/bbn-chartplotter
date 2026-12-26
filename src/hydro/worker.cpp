#include "charts/pack_context.hpp"
#include <algorithm>
#include "hydro/worker.hpp"
namespace chart::hydro {
using namespace std::chrono_literals;

Worker::Worker(std::filesystem::path cache, bool offline, unsigned days, Provider provider, std::function<void()> wake)
    : cache_(std::move(cache)), offline_(offline), days_(days), provider_(provider), wake_(std::move(wake)),
      thread_([this, mounts=currentPacks()](std::stop_token stop) { PackScope packScope(mounts); run(stop); }) {}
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
bool Worker::pending() const {
    std::lock_guard guard(mutex_);
    return (tides_ || currents_) && complete_ != revision_;
}
void Worker::request(GeoPoint p, bool tides, bool currents, bool idle, std::optional<GeoPoint> boat) {
    auto nearPoint = [](GeoPoint a, GeoPoint b) {
        return std::abs(a.latitude-b.latitude)<.02 &&
               std::abs(std::remainder(a.longitude-b.longitude,360.))<.02;
    };
    if (boat && nearPoint(p,*boat)) boat.reset();
    std::lock_guard guard(mutex_);
    // Chart work starts and stops often while the loader reads ahead.
    // That only delays the next pass and never cancels a running one.
    if (idle != idle_) {
        idle_ = idle;
        ready_.notify_one();
    }
    if (tides == tides_ && currents == currents_ && location_ &&
        nearPoint(p,*location_) && boat.has_value()==boat_.has_value() &&
        (!boat || nearPoint(*boat,*boat_))) return;
    boat_ = boat;
    location_ = p;
    tides_ = tides;
    currents_ = currents;
    ++revision_;
    changed_ = std::chrono::steady_clock::now();
    cancel_.request_stop();
    ready_.notify_one();
}
bool Worker::publish(std::shared_ptr<const Scene> scene, std::uint64_t revision, bool complete) {
    {
        std::lock_guard guard(mutex_);
        if (revision != revision_) return false;
        scene_ = std::move(scene);
        if (complete) complete_ = revision;
    }
    wake_();
    return true;
}
void Worker::run(std::stop_token stop) {
    std::unique_lock lock(mutex_);
    while (!stop.stop_requested()) {
        ready_.wait(lock,[&] { return stop.stop_requested() || (idle_ && (tides_ || currents_)); });
        if (stop.stop_requested()) break;
        auto revision = revision_;
        auto changed = [&] { return revision_ != revision || stop.stop_requested(); };
        // Wait until the view has stayed in one area, counted from the last move.
        if (ready_.wait_until(lock, changed_ + 750ms, changed) || !idle_) continue;
        cancel_ = {};
        auto token = cancel_.get_token();
        auto center = *location_;
        auto boat = boat_;
        bool tides = tides_, currents = currents_;
        // Until a product is replaced, the published scene keeps its previous stations.
        auto next = std::make_shared<Scene>(scene_ ? *scene_ : Scene{});
        next->error.clear();
        lock.unlock();
        auto fetch = [&](GeoPoint p, Product product, Report& report) {
            if (token.stop_requested()) return;
            try {
                Request request{product,p,days_,offline_};
                request.provider = provider_;
                auto local = prepare(cache_,request,token);
                report.catalogue = std::max(report.catalogue, local.catalogue);
                report.downloaded += local.downloaded;
                for (auto& s : local.stations) {
                    if (std::ranges::none_of(report.stations,[&](const Series& prior) {
                        return prior.station.id==s.station.id && prior.station.bin==s.station.bin;
                    })) report.stations.push_back(std::move(s));
                }
            }
            catch (const std::exception& e) { next->error = e.what(); }
        };
        for (const auto product : {Product::tide, Product::current}) {
            const bool tide = product == Product::tide;
            Report report;
            if (tide ? tides : currents) {
                if (boat) fetch(*boat,product,report);
                fetch(center,product,report);
                if (token.stop_requested()) break;
            }
            (tide ? next->tides : next->currents) = std::move(report);
            // Show tides while currents are still downloading.
            if (tide && tides && currents && !publish(std::make_shared<const Scene>(*next),revision,false)) break;
        }
        // A failed or empty download is retried soon, in case the connection returns.
        const bool missing = !offline_ && (!next->error.empty() ||
            (tides && next->tides.stations.empty()) || (currents && next->currents.stations.empty()));
        if (token.stop_requested() || !publish(std::move(next),revision,true)) {
            lock.lock();
            continue;
        }
        lock.lock();
        for (int i=0, refresh=missing ? 2 : 30; i<refresh && !changed(); ++i) {
            if (ready_.wait_for(lock, 1min, changed)) break;
            lock.unlock();
            wake_();
            lock.lock();
        }
    }
}
}
