#include "hydro/worker.hpp"
#include "scene.hpp"
#ifdef CHART_API_CHART_QUERIES
#include "navigation/contexts.hpp"
#endif
namespace chart_api::chart {
namespace nav = ::chart::navigation;
struct Environment::Impl {
    detail::Scene& scene;
    explicit Impl(detail::Scene& s) : scene(s) {}
    std::unique_ptr<stations::Worker> water;
#ifdef CHART_API_CHART_QUERIES
    std::unique_ptr<nav::Contexts> contexts;
    struct Entry {
        std::shared_ptr<const nav::Geography> source;
        std::shared_ptr<const LocalDepths> value;
    };
    std::array<Entry, 3> cache;
#endif
};
Environment::Environment(detail::Scene& s) : impl(std::make_unique<Impl>(s)) {
}
Environment::~Environment() = default;
void Environment::stop() noexcept {
#ifdef CHART_API_CHART_QUERIES
    impl->contexts.reset();
    impl->cache = {};
#endif
    impl->water.reset();
}
void Environment::observeStations(std::filesystem::path cache, bool offline, unsigned days, stations::Provider provider,
                                  Wake wake) {
    if (impl->scene.closed)
        return;
    ::chart::PackScope scope(impl->scene.mounts);
    impl->water = std::make_unique<stations::Worker>(std::move(cache), offline, days, provider, std::move(wake));
}
void Environment::request(GeoPoint center, bool tides, bool currents, bool idle, std::optional<GeoPoint> boat) {
    if (impl->water)
        impl->water->request(center, tides, currents, idle, boat);
}
std::shared_ptr<const stations::Scene> Environment::read() const {
    return impl->water ? impl->water->read() : nullptr;
}
bool Environment::pending() const {
    return impl->water && impl->water->pending();
}
bool Environment::evaluationOnly() const {
    return impl->water && impl->water->evaluationOnly();
}
#ifdef CHART_API_CHART_QUERIES
void Environment::observeContexts(std::filesystem::path path, Wake wake) {
    if (impl->scene.closed)
        return;
    ::chart::PackScope scope(impl->scene.mounts);
    impl->contexts = std::make_unique<nav::Contexts>(std::move(path), std::move(wake));
    impl->cache = {};
}
void Environment::submit(Context context, std::optional<GeoPoint> point) {
    if (!impl->contexts || unsigned(context) >= 3)
        return;
    if (context == Context::screenCenter && !evaluationOnly())
        impl->contexts->stations(read());
    impl->contexts->submit(nav::Context(context), point);
}
void Environment::boat(const fixes::Snapshot& fix) {
    if (impl->contexts)
        impl->contexts->boat(fix);
}
LocalConditions Environment::read(Context context) {
    if (!impl->contexts || unsigned(context) >= 3) {
        LocalConditions r{};
        r.unavailable = true;
        return r;
    }
    auto r = impl->contexts->read(nav::Context(context));
    auto& entry = impl->cache[unsigned(context)];
    if (r.details != entry.source) {
        entry = {};
        if (r.details) {
            auto out = std::make_shared<LocalDepths>();
            out->incomplete = r.details->incomplete;
            for (auto& d : r.details->charts) {
                ChartDepths depths{d.chart.metadata.cell, d.soundings, {}, {}, d.nearbyMinimum};
                auto ranges = [](auto& values, auto& target) {
                    for (auto& v : values)
                        target.push_back({v.value, v.upperValue, v.units, v.datum, v.uncertain});
                };
                ranges(d.areas, depths.areas);
                ranges(d.hazards, depths.hazards);
                out->charts.push_back(std::move(depths));
            }
            entry = {r.details, std::move(out)};
        }
    }
    LocalConditions result{r.position,  r.lastKnown, r.fromBoat,    r.fix,  r.sampled,
                           entry.value, {},          r.unavailable, r.water};
    if (auto& s = r.shore) {
        result.shore = ShoreCheck{s->origin, s->updated, {}, s->incomplete};
        if (auto& l = s->land)
            result.shore->land = ShorePoint{l->point, l->metres, l->bearingTrue, l->source.metadata.cell, l->inside};
    }
    return result;
}
#endif
} // namespace chart_api::chart
