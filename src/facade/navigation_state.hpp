#pragma once
#include "navigation/orientation.hpp"
#include <bbn/chart/navigation.hpp>
#include <mutex>
namespace bbn::chart::detail {
struct NavigationData {
    mutable std::mutex mutex;
    ::chart::navigation::NavigationState feed;
    NavigationSnapshot value;
    OwnshipStyle style;
    std::vector<double> rings;
    std::optional<GeoPosition> cursor;
    std::chrono::duration<double> look{}, smoothing{.35}, predictor{300};
    std::optional<std::chrono::steady_clock::time_point> deadline;
    ::chart::navigation::Orientation bearing;
    std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
    bool active{}, closed{}, dirty{}, turning{}, live{}, hadFix{};
    FixQuality lastFix{};
    bool stale{};
    bool drawn{}, ringVisible{};
    unsigned previousCount{};
};
} // namespace bbn::chart::detail
