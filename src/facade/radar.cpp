#include "scene.hpp"
#include "radar_state.hpp"
#include <cmath>
#include <map>

namespace chart_api::chart {
namespace {
bool valid(RadarStyle s) {
    return s.opacity >= 0 && s.opacity <= 1 && s.palette >= RadarPalette::day && s.palette <= RadarPalette::night;
}
bool visible(RadarStyle s) {
    return s.visible && s.opacity > 0;
}
struct Channel {
    detail::RadarImage image;
    RadarStatus state;
    std::vector<std::uint64_t> sequence;
    std::vector<std::optional<std::int64_t>> times;
    std::vector<bool> pending;
    std::uint64_t newest{};
    unsigned lastAngle{};
    double range{};
    std::optional<RadarTime> next;

    void expire(RadarTime now) {
        if (!next || now < *next) return;
        next.reset();
        for (auto &row : image.rows) {
            if (!row) continue;
            if (row->deadline <= now) {
                state.retainedBytes -= row->samples.size();
                --state.rows;
                ++state.expired;
                row.reset();
            } else if (!next || row->deadline < *next)
                next = row->deadline;
        }
    }
};
} // namespace

struct Radar::Impl {
    detail::Scene &scene;
    std::mutex mutex;
    std::map<std::string, Channel> channels;
    // Keep retired identities bounded, even for a host repeatedly releasing
    // and rediscovering scanners. Reuse always requires a fresh generation.
    std::map<std::string, std::uint64_t> retired;
    std::atomic_bool dirty{};
    bool stopped{};
    explicit Impl(detail::Scene &s) : scene(s) {}
    void notify(bool redraw = true) {
        if (redraw && !dirty.exchange(true)) scene.wake();
        scene.bus->publish(RadarChanged{});
    }
};

Radar::Radar(detail::Scene &s) : impl(std::make_unique<Impl>(s)) {}
Radar::~Radar() = default;

Result<void> Radar::configure(const RadarSource &s, RadarStyle style) {
    if (s.id.empty() || s.id.size() > 512 || !s.generation || s.slots < 4 || s.slots > maxSlots ||
        s.maxSamples < 2 || s.maxSamples > maxSamples || s.legend.empty() || s.legend.size() > 256 ||
        !valid(style) || std::ranges::any_of(s.legend, [](auto c) {
            return c.kind < EchoKind::empty || c.kind > EchoKind::targetBorder ||
                   (c.kind == EchoKind::empty && c.alpha);
        }))
        return Error{ErrorCode::invalidArgument, "Invalid radar identity, grid, legend or style"};
    if (s.slots * s.maxSamples > maxSourceBytes) return Error{ErrorCode::resourceLimit, "Radar grid exceeds 8 MiB"};
    {
        std::lock_guard lock(impl->mutex);
        if (impl->stopped) return Error{ErrorCode::invalidState, "Radar stopped"};
        auto &channels = impl->channels;
        auto previous = impl->retired.find(s.id);
        if (previous != impl->retired.end() && s.generation <= previous->second)
            return Error{ErrorCode::invalidState, "Retired radar generation"};
        if (previous == impl->retired.end() && impl->retired.size() >= 256)
            return Error{ErrorCode::resourceLimit, "Too many distinct radar identities"};
        auto it = channels.find(s.id);
        if (it != channels.end() && s.generation <= it->second.state.generation)
            return Error{ErrorCode::invalidState, "Retired radar generation"};
        if (it == channels.end() && channels.size() >= maxSources)
            return Error{ErrorCode::resourceLimit, "Release another radar source first"};
        Channel c;
        c.image.source = s;
        c.image.style = style;
        c.image.rows.resize(s.slots);
        c.sequence.resize(s.slots);
        c.times.resize(s.slots);
        c.pending.resize(s.slots);
        c.state.generation = s.generation;
        c.state.active = true;
        impl->retired[s.id] = s.generation;
        channels.insert_or_assign(s.id, std::move(c));
    }
    impl->notify();
    return {};
}

Result<void> Radar::submit(const RadarBatch &batch) {
    std::unique_lock lock(impl->mutex);
    auto it = impl->channels.find(batch.id);
    if (impl->stopped || it == impl->channels.end())
        return Error{ErrorCode::invalidState, "Radar source unavailable"};
    auto &c = it->second;
    const auto &s = c.image.source;
    auto reject = [&](const char *why) -> Result<void> {
        ++c.state.rejected;
        lock.unlock();
        impl->notify(false);
        return Error{ErrorCode::invalidArgument, why};
    };
    if (!c.state.active || batch.generation != s.generation) return reject("Inactive radar generation");
    if (batch.spokes.empty() || batch.spokes.size() > maxBatch) return reject("Invalid radar batch size");
    const double range = c.range ? c.range : batch.spokes.front().rangeMeters;
    const auto now = detail::Clock::now();
    for (const auto &row : batch.spokes) {
        if (!row.bearing || !row.antenna || *row.bearing >= s.slots || row.angle >= s.slots ||
            !(range > 0 && range <= 500000) || row.rangeMeters != range ||
            !(std::abs(row.antenna->latitude) <= 85.05112878 && std::abs(row.antenna->longitude) <= 180) ||
            !row.sequence || row.received > now || row.deadline <= row.received || row.samples.size() < 2 ||
            row.samples.size() > s.maxSamples ||
            std::ranges::any_of(row.samples, [&](auto i) { return i >= s.legend.size(); }))
            return reject("Invalid radar registration, range, time or payload");
    }
    c.range = range;
    bool changed = false;
    for (const auto &row : batch.spokes) {
        const unsigned i = *row.bearing;
        if (row.sequence <= c.sequence[i] || (row.unixMillis && c.times[i] && row.unixMillis < c.times[i])) {
            ++c.state.dropped;
            continue;
        }
        c.sequence[i] = row.sequence;
        if (row.unixMillis) c.times[i] = row.unixMillis;
        if (row.deadline <= now) {
            ++c.state.expired;
            continue;
        }
        if (row.sequence > c.newest) {
            const auto delta = (row.angle + s.slots - c.lastAngle) % s.slots;
            if (c.newest && (row.sequence != c.newest + 1 || delta > (s.sparse ? 16u : 1u)))
                ++c.state.gaps;
            else if (c.newest && row.angle < c.lastAngle)
                c.state.lastSweep = row.received;
            c.newest = row.sequence;
            c.lastAngle = row.angle;
            c.state.lastReceipt = row.received;
        }
        // One mailbox per true slot. The renderer takes immutable references
        // under the lock, then works entirely independently of the producer.
        auto &prev = c.image.rows[i];
        if (prev) {
            c.state.retainedBytes -= prev->samples.size();
            if (c.pending[i]) ++c.state.dropped;
        } else
            ++c.state.rows;
        prev = std::make_shared<const RadarSpoke>(row);
        c.pending[i] = true;
        c.state.retainedBytes += row.samples.size();
        if (!c.next || row.deadline < *c.next) c.next = row.deadline;
        changed = true;
    }
    const bool redraw = changed && visible(c.image.style);
    lock.unlock();
    impl->notify(redraw);
    return {};
}

Result<void> Radar::style(const std::string &id, RadarStyle style) {
    if (!valid(style)) return Error{ErrorCode::invalidArgument, "Invalid radar style"};
    {
        std::lock_guard lock(impl->mutex);
        auto it = impl->channels.find(id);
        if (it == impl->channels.end()) return Error{ErrorCode::invalidState, "Unknown radar"};
        if (it->second.image.style == style) return {};
        it->second.image.style = style;
    }
    impl->notify();
    return {};
}

void Radar::invalidate(const std::string &id, std::uint64_t generation, std::string reason) {
    {
        std::lock_guard lock(impl->mutex);
        auto it = impl->channels.find(id);
        if (it == impl->channels.end() || it->second.state.generation != generation || !it->second.state.active)
            return;
        auto &c = it->second;
        c.image = {};
        c.next.reset();
        c.state.active = false;
        c.state.rows = c.state.retainedBytes = 0;
        c.state.reason = reason.substr(0, 256);
    }
    impl->notify();
}
void Radar::release(const std::string &id) {
    {
        std::lock_guard lock(impl->mutex);
        if (!impl->channels.erase(id)) return;
    }
    impl->notify();
}
void Radar::shutdown() {
    std::lock_guard lock(impl->mutex);
    impl->stopped = true;
    impl->channels.clear();
}

RadarStatus Radar::status(const std::string &id) const {
    std::lock_guard lock(impl->mutex);
    auto it = impl->channels.find(id);
    if (it == impl->channels.end()) return {};
    auto result = it->second.state;
    if (it->second.next && *it->second.next <= detail::Clock::now()) {
        const auto now = detail::Clock::now();
        for (auto &row : it->second.image.rows)
            if (row && row->deadline <= now) {
                ++result.expired;
                --result.rows;
                result.retainedBytes -= row->samples.size();
            }
    }
    result.attached = impl->scene.snapshot().attached;
    if (result.lastReceipt)
        result.age =
            std::chrono::duration_cast<std::chrono::milliseconds>(detail::Clock::now() - *result.lastReceipt);
    return result;
}

bool Radar::pending() const {
    return impl->dirty.load();
}

std::optional<RadarTime> Radar::deadline() const {
    std::lock_guard lock(impl->mutex);
    std::optional<RadarTime> next;
    for (auto &[id, c] : impl->channels)
        if (visible(c.image.style) && c.next && (!next || *c.next < *next)) next = c.next;
    return next;
}

std::vector<detail::RadarImage> detail::RadarAccess::take(Radar &radar, RadarTime now) {
    std::vector<RadarImage> result;
    bool expired = false;
    {
        std::lock_guard lock(radar.impl->mutex);
        radar.impl->dirty = false;
        for (auto &[id, c] : radar.impl->channels) {
            const auto before = c.state.expired;
            c.expire(now);
            expired |= before != c.state.expired;
            if (!c.state.rows || !visible(c.image.style)) continue;
            result.push_back(c.image);
            std::fill(c.pending.begin(), c.pending.end(), false);
        }
    }
    if (expired) radar.impl->notify(false);
    std::ranges::sort(result, {}, [](const auto &i) { return i.style.order; });
    return result;
}
void detail::RadarAccess::report(Radar &radar, const std::vector<RadarImage> &images) {
    bool changed = false;
    {
        std::lock_guard lock(radar.impl->mutex);
        for (const auto &image : images) {
            auto it = radar.impl->channels.find(image.source.id);
            if (it == radar.impl->channels.end() || it->second.state.generation != image.source.generation) continue;
            auto &state = it->second.state;
            state.uploadedBytes += image.bytes;
            state.uploadedRows += image.uploads;
            if (image.limited && state.limited != *image.limited) {
                state.limited = *image.limited;
                changed = true;
            }
        }
    }
    if (changed) radar.impl->notify(false);
}
} // namespace chart_api::chart
