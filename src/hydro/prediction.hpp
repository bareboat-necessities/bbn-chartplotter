#pragma once

#include "hydro/hydro.hpp"
#include <numbers>
#include <span>

namespace chart::hydro {
enum class Quality { unavailable, direct, reference, estimate, conflicting };
struct Contribution {
    const Station* station{};
    double weight{};
    Time time{};
    double distanceMetres{};
    Kind kind{};
};
struct Velocity {
    Quality quality{};
    std::optional<double> speed, towardsTrue;
    std::array<Contribution,2> sources{};
};
struct Limits {
    double rangeMetres{5000};
    double maximumDepthDifference{1};
    double slackMetresPerSecond{0.025};
};
struct CandidateCurrent {
    const Series* data;
    double distance;
    bool connected;
};

// Results borrow station metadata from the series. Off-station interpolation
// requires explicit positive connectivity evidence for each contributor.
inline Velocity estimate(std::span<const CandidateCurrent> candidates, Time utc, Limits limits = {}) {
    Velocity out;
    const CandidateCurrent *first{}, *second{};
    auto usable = [&](const CandidateCurrent& c) {
        return c.data && c.data->station.product == Product::current &&
            c.distance >= 0 && c.distance <= limits.rangeMetres &&
            (c.connected || c.distance == 0) && c.data->at(utc).has_value();
    };
    for (const auto& c : candidates)
        if (usable(c) && (!first || c.distance < first->distance)) first = &c;
    if (!first) return out;
    const auto& a = first->data->station;
    if (first->distance > 0 && a.depthMetres) for (const auto& c : candidates) {
        if (!usable(c) || c.data->kind != first->data->kind) continue;
        const auto& b = c.data->station;
        if (b.id == a.id || !b.depthMetres || std::abs(*b.depthMetres-*a.depthMetres) > limits.maximumDepthDifference ||
            b.position == a.position || (!a.reference.empty() && (a.reference == b.reference || a.reference == b.id)) ||
            b.reference == a.id) continue;
        if (!second || c.distance < second->distance) second = &c;
    }
    const auto u = *first->data->at(utc);
    double east = u.value, north = u.north;
    out.quality = first->distance == 0 ? Quality::direct : Quality::reference;
    out.sources[0] = {&a,1,utc,first->distance,first->data->kind};
    if (second) {
        const double r = first->distance / second->distance;
        const double w = 1./(1.+r*r);
        const auto v = *second->data->at(utc);
        out.sources[0].weight = w;
        out.sources[1] = {&second->data->station,1-w,utc,second->distance,second->data->kind};
        const auto s1 = std::hypot(east,north), s2 = std::hypot(double(v.value),double(v.north));
        if (std::min(s1,s2) > limits.slackMetresPerSecond && east*v.value+north*v.north < -0.5*s1*s2) {
            out.quality = Quality::conflicting;
            return out;
        }
        east = w*east + (1-w)*v.value;
        north = w*north + (1-w)*v.north;
        out.quality = Quality::estimate;
    }
    out.speed = std::hypot(east,north);
    if (*out.speed > limits.slackMetresPerSecond)
        out.towardsTrue = std::fmod(std::atan2(east,north)*180/std::numbers::pi+360,360.);
    return out;
}

struct Tide {
    Sample now{};
    bool rising{};
    std::optional<Sample> previousHigh, previousLow, nextHigh, nextLow;
};
inline std::optional<Tide> tide(const Series& s, Time time) {
    auto value = s.at(time);
    if (!value || s.station.product != Product::tide || s.kind == Kind::observation) return {};
    Tide t{};
    t.now = *value;
    auto before = s.at(time-std::chrono::minutes(5));
    auto after = s.at(time+std::chrono::minutes(5));
    t.rising = after.value_or(*value).value > before.value_or(*value).value;
    if (!s.events.empty()) {
        for (auto e : s.events) {
            const bool high = e.type == EventType::high;
            if (!high && e.type != EventType::low) continue;
            auto& target = e.utc <= time ? (high ? t.previousHigh : t.previousLow) : (high ? t.nextHigh : t.nextLow);
            if (!target || e.utc <= time) target = Sample{e.utc,e.value};
        }
        return t;
    }
    for (std::size_t i=1; i+1<s.samples.size(); ++i) {
        auto v = s.samples[i];
        const float left = s.samples[i-1].value, right = s.samples[i+1].value;
        const bool high = v.value > left && v.value >= right;
        if (!high && !(v.value < left && v.value <= right)) continue;
        if (v.utc <= time) (high ? t.previousHigh : t.previousLow) = v;
        else {
            auto& next = high ? t.nextHigh : t.nextLow;
            if (!next) next = v;
        }
    }
    return t;
}
}
