#pragma once
#include <chart_api/chart/overlays.hpp>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace chart_api::chart::detail {
struct OverlayState {
    struct Group {
        std::string name;
        bool visible{true};
        double opacity{1};
        int order{};
    };
    struct Object {
        GroupId group;
        DynamicOverlay overlay;
    };
    mutable std::mutex mutex;
    std::unordered_map<GroupId, Group> groups;
    std::unordered_map<OverlayId, Object> objects;
    std::unordered_set<OverlayId> dirty;
    std::optional<std::chrono::steady_clock::time_point> next;
    std::uint64_t serial{1ULL << 48};
    bool closed{}, enabled{true}, reset{};
    double scale{}, rotation{};
    static constexpr size_t limit = 100000;
    OverlayBatch take(double denominator, double angle, bool visible);
};
} // namespace chart_api::chart::detail
