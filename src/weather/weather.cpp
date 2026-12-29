#include "internal.hpp"
#include "overlay_ids.hpp"
#include "facade/scene.hpp"
#include <thread>
#include <list>
#include <algorithm>
#include <cmath>
#ifdef __linux__
#include <sys/resource.h>
#endif

namespace chart_api::chart {
using namespace forecast;
namespace {
using Clock = std::chrono::steady_clock;
constexpr size_t MiB = 1024 * 1024;
Error invalid(const char* text) {
    return {ErrorCode::invalidArgument, text};
}
struct Request {
    std::filesystem::path path;
    std::shared_ptr<forecast::Source> source;
    WeatherRun run;
    Field field{};
    UtcTime valid{};
    bool contours{};
    double light{1};
    bool graphics{}, explicitField{};
};
struct Prepared {
    Request key;
    Frame frame;
    Art art;
    std::string warning;
    size_t bytes{};
};
UtcTime closest(const Series& series, UtcTime target) {
    auto it = series.lower_bound(target);
    if (it == series.end())
        return series.rbegin()->first;
    if (it != series.begin() && target - std::prev(it)->first <= it->first - target)
        --it;
    return it->first;
}
bool matches(const Request& a, const Request& b) {
    return a.source == b.source && a.run == b.run && a.field == b.field && a.valid == b.valid &&
           a.contours == b.contours && a.light == b.light && a.graphics == b.graphics;
}
std::shared_ptr<Prepared> load(Request request, const Cancel& cancel) {
    auto result = std::make_shared<Prepared>();
    result->key = request;
    auto& source = *request.source;
    auto& fields = source.catalogue.at(request.run);
    auto add = [&](Field field) {
        if (!fields.contains(field) || result->frame.contains(field))
            return;
        auto& times = fields.at(field);
        if (!times.contains(request.valid))
            return;
        auto pair = times.at(request.valid);
        auto& m = source.info->messages.at(pair.first);
        auto bytes = size_t(m.width) * m.height * sizeof(float) * (pair.first == pair.second ? 1 : 2);
        check(!cancel(), "Cancelled");
        try {
            check(result->bytes + bytes <= 40 * MiB, "Decoded frame budget reached");
            auto data = decode(source, pair, cancel);
            result->bytes += data->bytes();
            result->frame.emplace(field, std::move(data));
        } catch (const std::runtime_error& e) {
            if (cancel() || field == request.field)
                throw;
            if (result->warning.empty())
                result->warning = m.parameter + ": " + e.what();
        }
    };
    add(request.field);
    if (request.contours)
        add(Field::pressure);
    add(Field::wind);
    for (auto& [f, t] : fields)
        add(f);
    if (request.graphics) {
        result->art = prepare(result->frame, request.field, request.contours, true, request.light, cancel);
        for (auto& item : result->art) {
            if (auto raster = std::get_if<OverlayRaster>(&item.geometry))
                result->bytes += raster->image->rgba.capacity();
            if (auto lines = std::get_if<OverlayPaths>(&item.geometry))
                result->bytes += lines->paths.size() * 80;
        }
    }
    return result;
}
} // namespace
struct Weather::Impl {
    detail::Scene& scene;
    mutable std::mutex mutex;
    std::condition_variable cv;
    std::atomic_uint64_t generation{};
    bool pending{}, closed{}, startPlaying{};
    WeatherState state;
    Request target;
    std::shared_ptr<Prepared> current;
    std::list<std::shared_ptr<Prepared>> cache;
    Clock::time_point deadline{}, retryAt{};
    unsigned rejections{};
    unsigned revision{}, drawn{};
    View view{};
    Point size{};
    size_t count{};
    bool shown{};
    std::jthread worker;
    explicit Impl(detail::Scene& s) : scene(s) {}
    void event(WeatherChanged::Kind kind) {
        scene.bus->publish(WeatherChanged{kind});
        scene.wake();
    }
    void schedule() {
        ++generation;
        pending = state.loading = true;
        state.diagnostic.clear();
        if (!worker.joinable())
            worker = std::jthread([this] { run(); });
        cv.notify_all();
    }
    void timer() {
        deadline = Clock::now() + std::chrono::milliseconds(int(1000 / state.speed));
    }
    void retain(std::shared_ptr<Prepared> frame) {
        cache.remove(frame);
        cache.push_front(frame);
        state.cachedBytes = 0;
        for (auto it = cache.begin(); it != cache.end();) {
            if (state.cachedBytes + (*it)->bytes > 96 * MiB || std::distance(cache.begin(), it) >= 3)
                it = cache.erase(it);
            else {
                state.cachedBytes += (*it)->bytes;
                ++it;
            }
        }
    }
    void run() {
#ifdef __linux__
        setpriority(PRIO_PROCESS, 0, 10);
#endif
        std::unique_lock lock(mutex);
        while (!closed) {
            if (!pending) {
                if (!state.playing) {
                    // Wake a stationary host for up to three admission retries.
                    // A persistent shortage must not keep an idle viewer awake.
                    if (rejections && rejections <= 3 && retryAt != Clock::time_point{}) {
                        const auto when = retryAt;
                        if (cv.wait_until(lock, when) == std::cv_status::timeout && retryAt == when) {
                            retryAt = {};
                            lock.unlock();
                            event(WeatherChanged::display);
                            lock.lock();
                        }
                    } else {
                        cv.wait(lock);
                    }
                    continue;
                }
                const auto tick = deadline;
                if (cv.wait_until(lock, tick) != std::cv_status::timeout)
                    continue;
                if (!state.playing || pending || !current)
                    continue;
                if (state.valid == state.times.back() && !state.loop) {
                    state.playing = false;
                    lock.unlock();
                    event(WeatherChanged::playback);
                    lock.lock();
                    continue;
                }
                step(1, state.loop);
            }
            pending = false;
            auto id = generation.load();
            auto cancelled = [this, id] { return generation != id; };
            Request request = target;
            bool opening = !request.path.empty();
            std::shared_ptr<Prepared> ready;
            if (!opening)
                for (auto& frame : cache)
                    if (matches(frame->key, request))
                        ready = frame;
            lock.unlock();
            try {
                if (opening) {
                    request.source = inventory(request.path, cancelled);
                    request.path.clear();
                    auto& runs = request.source->info->runs;
                    check(!runs.empty(), "No supported GRIB fields or grids");
                    request.run = runs.front();
                    if (request.explicitField) {
                        auto run = std::ranges::find_if(runs, [&](const auto& r) {
                            return request.source->catalogue.at(r).contains(request.field);
                        });
                        check(run != runs.end(), "Unavailable weather field");
                        request.run = *run;
                        request.explicitField = false;
                    }
                    auto& fields = request.source->catalogue.at(request.run);
                    if (!fields.contains(request.field))
                        request.field = fields.begin()->first;
                    const auto& times = fields.at(request.field);
                    request.valid = closest(times, std::chrono::system_clock::now());
                    std::lock_guard guard(mutex);
                    if (startPlaying && request.valid == times.rbegin()->first)
                        request.valid = times.begin()->first;
                }
                if (!ready)
                    ready = load(request, cancelled);
                lock.lock();
                if (cancelled())
                    continue;
                if (opening)
                    cache.clear();
                auto changed = state.field != request.field || state.run != request.run;
                current = ready;
                target = request;
                retain(ready);
                state.inventory = request.source->info;
                state.run = request.run;
                state.field = request.field;
                state.valid = request.valid;
                state.bounds = ready->frame.at(request.field)->meta.bounds;
                auto& fields = request.source->catalogue.at(request.run);
                state.fields.clear();
                state.times.clear();
                for (auto& [f, t] : fields)
                    state.fields.push_back(f);
                for (auto& [t, p] : fields.at(request.field))
                    state.times.push_back(t);
                state.loading = false;
                state.warning = ready->warning;
                state.isobars = request.contours;
                if (opening) {
                    state.playing = startPlaying;
                    startPlaying = false;
                }
                if (state.times.size() == 1)
                    state.playing = false;
                bool started = opening && state.playing;
                timer();
                ++revision;
                cv.notify_all();
                auto next = request;
                auto it = std::ranges::find(state.times, state.valid);
                next.valid = ++it == state.times.end() ? state.times.front() : *it;
                bool prefetch = ready->bytes <= 24 * MiB &&
                                std::ranges::none_of(cache, [&](auto& f) { return matches(f->key, next); });
                lock.unlock();
                event(opening ? WeatherChanged::loaded : changed ? WeatherChanged::field : WeatherChanged::time);
                if (opening)
                    event(WeatherChanged::availability);
                if (started)
                    event(WeatherChanged::playback);
                if (prefetch && !cancelled()) {
                    try {
                        auto future = load(next, cancelled);
                        std::lock_guard guard(mutex);
                        if (!cancelled() && current->bytes + future->bytes <= 96 * MiB) {
                            retain(future);
                            retain(current);
                        }
                    } catch (const std::exception&) { /* Speculative failure: report only if requested. */
                    }
                }
                lock.lock();
            } catch (const std::exception& e) {
                if (!lock.owns_lock())
                    lock.lock();
                if (cancelled())
                    continue;
                state.diagnostic = e.what();
                state.loading = state.playing = startPlaying = false;
                target = current ? current->key : Request{};
                cv.notify_all();
                lock.unlock();
                event(WeatherChanged::failed);
                lock.lock();
            }
        }
    }
    void step(int delta, bool loop = false) {
        if (!target.source)
            return;
        auto& times = target.source->catalogue.at(target.run).at(target.field);
        auto it = times.find(target.valid);
        if (delta == 0)
            it = times.begin();
        else if (delta == 2)
            it = std::prev(times.end());
        else if (delta < 0) {
            if (it != times.begin())
                --it;
        } else if (++it == times.end())
            it = loop ? times.begin() : std::prev(times.end());
        target.valid = it->first;
        schedule();
    }
    void reset() {
        ++generation;
        pending = startPlaying = false;
        rejections = 0;
        retryAt = {};
        current.reset();
        cache.clear();
        target = {};
        state = {};
        ++revision;
        cv.notify_all();
    }
    double light() const {
        auto palette = scene.options.get(&EngineOptions::portrayal).palette;
        return palette == Palette::day ? 1 : palette == Palette::dusk ? .68 : .4;
    }
};
Weather::Weather(detail::Scene& s) : impl(std::make_unique<Impl>(s)) {}
Weather::~Weather() {
    shutdown();
}
void Weather::shutdown() {
    {
        std::lock_guard lock(impl->mutex);
        impl->closed = true;
        impl->reset();
    }
    if (impl->worker.joinable())
        impl->worker.join();
}
Result<std::shared_ptr<const WeatherInventory>> Weather::inspect(const std::filesystem::path& path) {
    try {
        auto source = inventory(path, [] { return false; });
        return std::shared_ptr<const WeatherInventory>(source->info);
    } catch (const std::exception& e) {
        return Error{ErrorCode::corruptData, e.what()};
    }
}
Result<void> Weather::open(const std::filesystem::path& path, std::optional<WeatherField> field) {
    if (path.empty())
        return invalid("Expected local GRIB path");
    {
        std::lock_guard lock(impl->mutex);
        if (impl->closed)
            return Error{ErrorCode::invalidState, "Engine stopped"};
        impl->state.playing = impl->startPlaying = false;
        impl->target = {path,
                        nullptr,
                        {},
                        field.value_or(impl->state.field),
                        {},
                        impl->state.isobars,
                        impl->light(),
                        bool(impl->scene.surface), field.has_value()};
        impl->schedule();
    }
    impl->event(WeatherChanged::loading);
    return {};
}
void Weather::cancel() {
    {
        std::lock_guard lock(impl->mutex);
        ++impl->generation;
        impl->pending = impl->state.loading = impl->state.playing = impl->startPlaying = false;
        impl->target = impl->current ? impl->current->key : Request{};
        impl->cv.notify_all();
    }
    impl->event(WeatherChanged::availability);
}
void Weather::close() {
    {
        std::lock_guard lock(impl->mutex);
        impl->reset();
    }
    impl->event(WeatherChanged::closed);
    impl->event(WeatherChanged::availability);
}
Result<void> Weather::wait() const {
    std::unique_lock lock(impl->mutex);
    impl->cv.wait(lock, [&] { return !impl->state.loading; });
    if (!impl->state.diagnostic.empty())
        return Error{ErrorCode::corruptData, impl->state.diagnostic};
    if (!impl->current)
        return Error{ErrorCode::cancelled, "No active weather file"};
    return {};
}
WeatherState Weather::state() const {
    std::lock_guard lock(impl->mutex);
    auto snapshot = impl->state;
    snapshot.resourceLimited |= snapshot.inventory && impl->scene.weatherGpuLimited;
    return snapshot;
}
Result<void> Weather::setRun(const WeatherRun& run) {
    std::lock_guard lock(impl->mutex);
    auto& t = impl->target;
    if (!t.source || !t.source->catalogue.contains(run))
        return invalid("Unavailable forecast run");
    t.run = run;
    auto& fields = t.source->catalogue.at(run);
    if (!fields.contains(t.field))
        t.field = fields.begin()->first;
    t.valid = closest(fields.at(t.field), t.valid);
    impl->schedule();
    return {};
}
Result<void> Weather::setField(Field f) {
    std::lock_guard lock(impl->mutex);
    auto& t = impl->target;
    if (!t.path.empty()) {
        t.field = f;
        t.explicitField = true;
        impl->schedule();
        return {};
    }
    if (!t.source || !t.source->catalogue.at(t.run).contains(f))
        return invalid("Unavailable weather field");
    t.field = f;
    t.valid = closest(t.source->catalogue.at(t.run).at(f), t.valid);
    impl->schedule();
    return {};
}
Result<void> Weather::seek(UtcTime valid) {
    std::lock_guard lock(impl->mutex);
    auto& t = impl->target;
    if (!t.source)
        return invalid("No GRIB file");
    t.valid = closest(t.source->catalogue.at(t.run).at(t.field), valid);
    impl->schedule();
    return {};
}
void Weather::first() {
    std::lock_guard lock(impl->mutex);
    impl->step(0);
}
void Weather::previous() {
    std::lock_guard lock(impl->mutex);
    impl->step(-1);
}
void Weather::next() {
    std::lock_guard lock(impl->mutex);
    impl->step(1);
}
void Weather::last() {
    std::lock_guard lock(impl->mutex);
    impl->step(2);
}
void Weather::play() {
    {
        std::lock_guard lock(impl->mutex);
        if (!impl->scene.requested[unsigned(Layer::weather)])
            return;
        if (!impl->target.path.empty()) {
            impl->startPlaying = true;
            return;
        }
        if (impl->state.times.size() < 2)
            return;
        if (impl->state.valid == impl->state.times.back())
            impl->step(0);
        impl->state.playing = true;
        impl->timer();
        impl->cv.notify_all();
    }
    impl->event(WeatherChanged::playback);
}
void Weather::pause() {
    {
        std::lock_guard lock(impl->mutex);
        impl->startPlaying = false;
        if (!impl->state.playing)
            return;
        impl->state.playing = false;
        impl->cv.notify_all();
    }
    impl->event(WeatherChanged::playback);
}
void Weather::stop() {
    pause();
    first();
}
Result<void> Weather::setPlaybackSpeed(double speed) {
    if (speed != .5 && speed != 1 && speed != 2 && speed != 4)
        return invalid("Expected forecast speed 0.5, 1, 2 or 4");
    {
        std::lock_guard lock(impl->mutex);
        impl->state.speed = speed;
        impl->timer();
        impl->cv.notify_all();
    }
    impl->event(WeatherChanged::playback);
    return {};
}
void Weather::setLoop(bool loop) {
    {
        std::lock_guard lock(impl->mutex);
        impl->state.loop = loop;
    }
    impl->event(WeatherChanged::playback);
}
Result<void> Weather::setOpacity(double opacity) {
    if (!(opacity >= 0 && opacity <= 1))
        return invalid("Expected opacity from 0 to 1");
    {
        std::lock_guard lock(impl->mutex);
        impl->state.opacity = opacity;
        ++impl->revision;
    }
    impl->event(WeatherChanged::display);
    return {};
}
void Weather::setWindArrows(bool arrows) {
    {
        std::lock_guard lock(impl->mutex);
        impl->state.windArrows = arrows;
        ++impl->revision;
    }
    impl->event(WeatherChanged::display);
}
void Weather::setIsobars(bool contours) {
    std::lock_guard lock(impl->mutex);
    if (impl->target.contours == contours)
        return;
    impl->target.contours = contours;
    if (impl->target.source || impl->state.loading)
        impl->schedule();
    else
        impl->state.isobars = contours;
}
std::vector<WeatherValue> Weather::sample(GeoPosition p) const {
    std::vector<WeatherValue> out;
    std::lock_guard lock(impl->mutex);
    if (impl->current)
        for (auto& [field, data] : impl->current->frame)
            if (auto v = data->sample(p))
                out.push_back(*v);
    return out;
}
Result<std::vector<WeatherValue>> Weather::sample(GeoPosition p, UtcTime time) const {
    Request request;
    {
        std::lock_guard lock(impl->mutex);
        if (!impl->current)
            return invalid("No GRIB file");
        request = impl->current->key;
    }
    std::vector<WeatherValue> out;
    try {
        for (auto& [field, times] : request.source->catalogue.at(request.run)) {
            if (!times.contains(time))
                continue;
            auto data = decode(*request.source, times.at(time), [] { return false; });
            if (auto v = data->sample(p))
                out.push_back(*v);
        }
    } catch (const std::exception& e) {
        return Error{ErrorCode::corruptData, e.what()};
    }
    return out;
}
void Weather::detach() {
    impl->scene.weatherGpuLimited = false;
    std::lock_guard lock(impl->mutex);
    impl->state.resourceLimited = false;
    impl->rejections = 0;
    impl->retryAt = {};
    impl->cv.notify_all();
    impl->count = 0;
    impl->shown = false;
}
void Weather::update() {
    auto& s = impl->scene;
    std::shared_ptr<Prepared> current;
    WeatherState options;
    bool replaceBase{};
    auto view = s.camera.view();
    auto size = s.camera.viewport();
    {
        std::lock_guard lock(impl->mutex);
        bool show = s.requested[unsigned(Layer::weather)] && impl->current && impl->state.opacity > 0;
        if (show && !impl->state.loading && (!impl->target.graphics || impl->target.light != impl->light())) {
            impl->target.graphics = true;
            impl->target.light = impl->light();
            impl->schedule();
        }
        const bool retry = impl->state.resourceLimited && Clock::now() >= impl->retryAt;
        if (show == impl->shown &&
            (!show || (!retry && impl->drawn == impl->revision && view == impl->view && size == impl->size)))
            return;
        replaceBase = !impl->shown || impl->drawn != impl->revision || impl->state.resourceLimited;
        impl->shown = show;
        impl->drawn = impl->revision;
        impl->view = view;
        impl->size = size;
        if (show) {
            current = impl->current;
            options = impl->state;
        }
    }
    OverlayBatch batch;
    size_t index = 0;
    if (current) {
        // The overlay scene reprojects resident geography on camera changes.
        // Only labels and screen-spaced direction symbols need resampling.
        if (replaceBase)
            batch.upsert = current->art;
        else
            index = current->art.size();
        symbols(batch.upsert, current->art, current->frame, options, view, size, current->key.light);
        for (auto& item : batch.upsert) {
            item.id = firstId + index++;
            item.style.opacity = std::holds_alternative<OverlayRaster>(item.geometry)
                                     ? options.opacity
                                     : std::min(1., options.opacity * 2.5);
        }
    }
    for (auto i = index; i < impl->count; i++)
        batch.remove.push_back(firstId + i);
    impl->count = index;
    auto result = s.surface->apply(s, std::move(batch));
    bool limited = !result.rejected.empty();
    if (limited) {
        // OverlayScene normally preserves a rejected replacement. A forecast
        // must never retain objects from a different time or camera pose.
        OverlayBatch stale;
        stale.remove = std::move(result.rejected);
        s.surface->apply(s, std::move(stale));
    }
    bool changed;
    {
        std::lock_guard lock(impl->mutex);
        changed = impl->state.resourceLimited != limited;
        impl->state.resourceLimited = limited;
        // After the timed retries, new host frames may still recover the
        // objects. Rate-limit that work even on a continuously drawing host.
        if (limited) {
            impl->rejections = std::min(4u, impl->rejections + 1);
            auto delay = std::chrono::milliseconds(100 << (2 * (impl->rejections - 1)));
            impl->retryAt = Clock::now() + delay;
        } else {
            impl->rejections = 0;
            impl->retryAt = {};
        }
        if (limited || changed)
            impl->cv.notify_all();
    }
    if (changed)
        impl->event(WeatherChanged::availability);
    s.invalidate();
}
} // namespace chart_api::chart
