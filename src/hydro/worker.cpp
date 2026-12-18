#include <algorithm>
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
void Worker::request(GeoPoint p, bool tides, bool currents, bool idle, std::optional<GeoPoint> boat) {
    auto nearPoint = [](GeoPoint a, GeoPoint b) {
        return std::abs(a.latitude-b.latitude)<.02 &&
               std::abs(std::remainder(a.longitude-b.longitude,360.))<.02;
    };
    if (boat && nearPoint(p,*boat)) boat.reset();
    std::lock_guard guard(mutex_);
    if (idle == idle_ && tides == tides_ && currents == currents_ && location_ &&
        nearPoint(p,*location_) && boat.has_value()==boat_.has_value() &&
        (!boat || nearPoint(*boat,*boat_))) return;
    boat_ = boat;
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
        auto center = *location_;
        auto boat = boat_;
        bool tides = tides_, currents = currents_;
        lock.unlock();
        auto next = std::make_shared<Scene>();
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
        auto area = [&](GeoPoint p) {
            if (tides) fetch(p,Product::tide,next->tides);
            if (currents) fetch(p,Product::current,next->currents);
        };
        if (boat) area(*boat);
        area(center);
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
