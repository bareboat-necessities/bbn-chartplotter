#pragma once

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>

namespace chart::navigation {

using Clock = std::chrono::steady_clock;
using Seconds = std::chrono::duration<double>;
enum class Quality { standard, degraded, differential, enhanced };
enum class Fix { absent, lost, stale, degraded, recent, enhanced };

enum class Mode { north, course, heading, manual };
enum class Overlay {
    units, overzoom, compass, gps, ownship, predictor, headingLine, accuracy, outline,
    tides, currents, information, landLine, depths, count
};

// Each setting has its own revision. Reissuing a request after manual
// interaction applies it again without resetting unrelated viewer settings.
template<class T> struct RequestValue {
    T value{};
    std::uint64_t revision{};
    void set(T v) { value = v; ++revision; }
    bool consume(const RequestValue& next, T& destination) {
        if (revision == next.revision) return false;
        *this = next;
        destination = value;
        return true;
    }
};
struct DisplayRequests {
    std::array<RequestValue<bool>, static_cast<unsigned>(Overlay::count)> visible{};
    RequestValue<bool> follow;
    RequestValue<Mode> orientation;
    RequestValue<double> smoothingSeconds, lookAheadSeconds;
};

struct Position {
    double latitude;
    double longitude;
    std::optional<std::chrono::sys_time<std::chrono::milliseconds>> utc{};
    Seconds ageAtReceipt{};
};

struct State {
    std::optional<Position> position;
    std::optional<bool> valid;
    std::optional<Quality> quality;
    std::optional<float> speedMetresPerSecond, courseTrue, headingTrue, headingMagnetic, variationEast;
    std::optional<float> accuracyMetres, lengthMetres, beamMetres, antennaForwardMetres, antennaStarboardMetres;

    std::optional<double> heading() const {
        if (headingTrue) return *headingTrue;
        if (headingMagnetic && variationEast) return std::fmod(360.0 + *headingMagnetic + *variationEast, 360.);
        return {};
    }
};

struct Snapshot {
    State state{};
    Clock::time_point received{};
    std::uint64_t generation{};
    Seconds staleAfter{10};

    std::optional<Seconds> age(Clock::time_point now) const {
        if (!state.position) return {};
        return state.position->ageAtReceipt + Seconds(now - received);
    }
    Fix fix(Clock::time_point now) const {
        if (state.valid == false) return Fix::lost;
        if (!state.position) return Fix::absent;
        if (*age(now) >= staleAfter) return Fix::stale;
        if (state.quality == Quality::degraded) return Fix::degraded;
        if (state.quality == Quality::enhanced || state.quality == Quality::differential) return Fix::enhanced;
        return Fix::recent;
    }
};

class NavigationState {
public:
    bool set(State value, Clock::time_point now = Clock::now()) {
        std::lock_guard lock(mutex_);
        return publish(value, true, now);
    }

    // Edit a private copy. The callback must not re-enter this object.
    template<class Edit>
    bool update(Edit edit, Clock::time_point now = Clock::now()) {
        std::lock_guard lock(mutex_);
        auto next = current_.state;
        edit(next);
        const auto& p = current_.state.position;
        const auto& q = next.position;
        const bool changed = bool(p) != bool(q) || (p && (p->latitude != q->latitude ||
            p->longitude != q->longitude || p->utc != q->utc || p->ageAtReceipt != q->ageAtReceipt));
        return publish(next, changed, now);
    }

    void clear() {
        std::lock_guard lock(mutex_);
        current_.state = {};
        watermark_.reset();
        ++current_.generation;
    }

    bool setFreshness(Seconds limit) {
        if (!(limit.count() > 0 && std::isfinite(limit.count()))) return false;
        std::lock_guard lock(mutex_);
        current_.staleAfter = limit;
        ++current_.generation;
        return true;
    }

    Snapshot get() const {
        std::lock_guard lock(mutex_);
        return current_;
    }
    void setFollowOwnship(bool follow) {
        std::lock_guard lock(mutex_);
        requests_.follow.set(follow);
    }
    bool setOrientationMode(Mode mode) {
        if (static_cast<unsigned>(mode)>static_cast<unsigned>(Mode::manual)) return false;
        std::lock_guard lock(mutex_);
        requests_.orientation.set(mode);
        return true;
    }
    bool setOverlayVisible(Overlay overlay, bool visible) {
        auto i = static_cast<unsigned>(overlay);
        if (i>=requests_.visible.size()) return false;
        std::lock_guard lock(mutex_);
        requests_.visible[i].set(visible);
        return true;
    }
    bool setDisplayTiming(Seconds smoothing, Seconds lookAhead) {
        if (!(smoothing.count()>=0 && smoothing.count()<=60 &&
              lookAhead.count()>=0 && lookAhead.count()<=3600)) return false;
        std::lock_guard lock(mutex_);
        requests_.smoothingSeconds.set(smoothing.count());
        requests_.lookAheadSeconds.set(lookAhead.count());
        return true;
    }
    bool tryRead(Snapshot& out, DisplayRequests* requests = nullptr) const {
        std::unique_lock lock(mutex_, std::try_to_lock);
        if (!lock) return false;
        out = current_;
        if (requests) *requests = requests_;
        return true;
    }

private:
    bool publish(State& s, bool refresh, Clock::time_point now) {
        for (auto v : {s.speedMetresPerSecond, s.accuracyMetres, s.lengthMetres, s.beamMetres})
            if (v && (!std::isfinite(*v) || *v < 0)) return false;
        for (auto v : {s.courseTrue, s.headingTrue, s.headingMagnetic})
            if (v && !(*v >= 0 && *v < 360)) return false;
        for (auto v : {s.antennaForwardMetres, s.antennaStarboardMetres, s.variationEast})
            if (v && !std::isfinite(*v)) return false;
        if (s.variationEast && std::abs(*s.variationEast) > 180) return false;
        if (auto& p = s.position) {
            if (!(std::abs(p->latitude) <= 90 && std::abs(p->longitude) <= 180 &&
                  p->ageAtReceipt.count() >= 0 && std::isfinite(p->ageAtReceipt.count()))) return false;
            if (p->longitude == 180) p->longitude = -180;
            if (p->utc && watermark_ && *p->utc < *watermark_) return false;
            if (p->utc && watermark_ && *p->utc == *watermark_ && current_.state.position &&
                current_.state.position->utc == p->utc) refresh = false;
            if (p->utc) watermark_ = p->utc;
        }
        current_.state = s;
        if (refresh) current_.received = now;
        ++current_.generation;
        return true;
    }

    mutable std::mutex mutex_;
    Snapshot current_;
    DisplayRequests requests_;
    std::optional<std::chrono::sys_time<std::chrono::milliseconds>> watermark_;
};
}
namespace chart_api::chart { namespace fixes = ::chart::navigation; }
