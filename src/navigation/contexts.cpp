#include "charts/pack_context.hpp"
#include "navigation/contexts.hpp"
#include "charts/world_coastline.hpp"
#include "charts/pack_inventory.hpp"
#include "cache/cache_lock.hpp"

namespace chart::navigation {
using namespace std::chrono_literals;

Contexts::Contexts(std::filesystem::path database, std::function<void()> wake)
    : database_(std::move(database)), wake_(std::move(wake)),
      worker_([this, mounts=currentPacks()](std::stop_token stop) { PackScope packScope(mounts); run(stop); }) {}

Contexts::~Contexts() {
    std::lock_guard lock(mutex_);
    worker_.request_stop();
    for (auto& s : slots_) s.obsolete.request_stop();
    ready_.notify_all();
}

ContextResult Contexts::read(Context context) const {
    std::unique_lock lock(mutex_);
    auto result = slots_.at(static_cast<unsigned>(context)).result;
    const auto boat = slots_[static_cast<unsigned>(Context::boat)].result.position;
    lock.unlock();
    if (boat && result.position && *boat != *result.position)
        result.fromBoat = geodesicInverse(*boat,*result.position);
    return result;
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
    auto& slot = slots_.at(static_cast<unsigned>(context));
    slot.result.lastKnown.reset();
    slot.result.fix = Fix::absent;
    setPosition(slot,p);
}

void Contexts::boat(const Snapshot& sample, Clock::time_point now) {
    std::lock_guard lock(mutex_);
    auto& slot = slots_[static_cast<unsigned>(Context::boat)];
    auto& result = slot.result;
    result.fix = sample.fix(now);
    const auto& p = sample.state.position;
    std::optional<GeoPoint> active;
    if (result.fix == Fix::absent) result.lastKnown.reset();
    else if (result.fix == Fix::lost || result.fix == Fix::stale) {
        if (result.position) result.lastKnown = result.position;
        else if (!result.lastKnown && p) result.lastKnown = GeoPoint{p->longitude,p->latitude};
    } else if (p) {
        active = GeoPoint{p->longitude,p->latitude};
        result.lastKnown.reset();
    }
    setPosition(slot,active);
}

void Contexts::setPosition(Slot& slot, std::optional<GeoPoint> p) {
    if (p && !(std::abs(p->latitude)<=90 && std::abs(p->longitude)<=180)) p.reset();
    if (p && p->longitude==180) p->longitude=-180;
    if (p == slot.result.position) return;
    slot.obsolete.request_stop();
    slot.result.position = p;
    slot.result.sampled = std::chrono::system_clock::now();
    slot.result.details.reset();
    slot.result.water.reset();
    slot.result.unavailable = false;
    slot.pending = p.has_value();
    ready_.notify_one();
}

void Contexts::run(std::stop_token stop) {
    struct RegionReader {
        std::filesystem::path root;
        CacheLock lease;
        FeatureStore store;
        GeographicCache cache;
        RegionReader(const std::filesystem::path& path, std::stop_token stop)
            : root(path), lease(std::filesystem::path(path) += ".lease", stop, LOCK_SH),
              store(path / "features.sqlite", FeatureStore::Mode::readOnly,
                    {.pageCacheKiB = 512, .inventory = path / "chart-inventory.sqlite"}), cache(store) {}
    };
    std::list<std::shared_ptr<RegionReader>> readers;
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
        job->obsolete = std::stop_source{};
        const auto request = job->obsolete.get_token();
        const bool landDue = now >= job->nextShore;
        job->nextQuery = now + (job == &slots_[1] ? 100ms : 200ms);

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
            if (!details) details = cache->depth(p,request);
            if (landDue && !shore && !stop.stop_requested())
                shore = std::make_shared<ShoreResult>(nearestLand(*store,p,stop));
        } catch (const std::exception&) {
            cache.reset();
            store.reset();
        }
        // Keep independent feature snapshots. Query only regions intersecting
        // the position and retain at most two readers across cursor movement.
        std::shared_ptr<RegionReader> hydroReader;
        const auto roots = vectorPackRoots();
        std::erase_if(readers, [&](const auto& reader) {
            return std::ranges::find(roots, reader->root) == roots.end();
        });
        std::shared_ptr<Geography> merged;
        for (const auto& root : roots) {
            if (request.stop_requested()) break;
            if (!packIntersects(root, p.longitude, p.latitude, p.longitude, p.latitude)) continue;
            try {
                constexpr auto delta = 0.00001;
                if (packInventory(root)->candidates("installed", {p.longitude-delta, p.latitude-delta,
                        p.longitude+delta, p.latitude+delta}, {}, InventoryCoverage::none).empty()) continue;
                const auto it = std::ranges::find_if(readers, [&](const auto& r) { return r->root == root; });
                if (it != readers.end()) readers.splice(readers.begin(), readers, it);
                else {
                    if (readers.size() >= 2) readers.pop_back();
                    readers.push_front(std::make_shared<RegionReader>(root, request));
                }
                auto& reader = readers.front();
                const auto result = reader->cache.depth(p, request);
                if (!result->charts.empty()) {
                    if (!hydroReader && (!details || details->charts.empty())) hydroReader = reader;
                    if (!merged) merged = std::make_shared<Geography>(details && !details->charts.empty() ?
                                                                    *details : *result);
                    for (const auto& d : result->charts) {
                        if (std::ranges::none_of(merged->charts, [&](const auto& present) {
                            return present.chart.version == d.chart.version ||
                                (!d.chart.metadata.cell.empty() && present.chart.metadata.cell == d.chart.metadata.cell);
                        })) merged->charts.push_back(d);
                    }
                    merged->incomplete |= result->incomplete;
                    if (result->coverage == NavigationCoverageStatus::covered) merged->coverage = result->coverage;
                }
                if (landDue && !request.stop_requested()) {
                    auto other = reader->cache.shore(p,request);
                    if (other->land && (!shore || !shore->land || other->land->metres < shore->land->metres))
                        shore = std::move(other);
                }
            } catch (const std::exception&) {
                // A retiring region must not suppress another installed chart.
                if (merged) merged->incomplete = true;
            }
        }
        if (merged) details = std::move(merged);
        try {
            if (scene && !water && !request.stop_requested())
                water = std::make_shared<Water>(waterAt(hydroReader ? &hydroReader->store : store.get(),scene,p,
                    std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()),request));
            if (landDue && (!shore || !shore->land) && (!details || details->charts.empty()) && !stop.stop_requested())
                shore = std::make_shared<ShoreResult>(coarseShore(p,worldCoastline()));
        } catch (const std::exception&) {
            // Retain any independent chart observations when a fallback is unavailable.
        }
        lock.lock();
        if (landDue) {
            job->nextShore = Clock::now()+2min;
            if (shore) job->result.shore = std::move(shore);
        }
        if (!request.stop_requested() && job->result.position == p && stations_==scene) {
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
