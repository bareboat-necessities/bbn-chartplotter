#pragma once
#include "overlay_geometry.hpp"
#include <string_view>
namespace chart_api::chart {
namespace detail {
struct Scene;
}
enum class GroupId : std::uint64_t {};
struct OverlayChange {
    OverlayId id;
    GeoPosition position;
    std::optional<double> heading;
};
struct MovingTargets {
    std::vector<OverlayChange> changes;
    void update(OverlayId id, GeoPosition p, std::optional<double> heading = {}) {
        changes.push_back({id, p, heading});
    }
};
struct OverlayChanged {};
struct OverlayUnavailable {
    std::vector<OverlayId> rejected;
};
struct OverlayPicked {
    OverlayHit hit;
};
class Overlays {
public:
    Result<GroupId> createGroup(std::string);
    Result<void> setVisible(GroupId, bool);
    Result<void> setOpacity(GroupId, double);
    Result<void> setOrder(GroupId, int);
    Result<void> clear(GroupId);
    Result<void> removeGroup(GroupId);
    Result<OverlayId> add(GroupId, DynamicOverlay);
    Result<void> update(OverlayId, DynamicOverlay);
    Result<void> move(OverlayId, GeoPosition, std::optional<double> heading = {});
    Result<void> submit(MovingTargets);
    // Render thread only. Caller-owned IDs below 2^48, valid until detach.
    Result<OverlayBatchResult> apply(OverlayBatch);
    Result<void> remove(OverlayId);
    Result<DynamicOverlay> snapshot(OverlayId) const;
    Result<std::vector<OverlayHit>> pick(Pixel, double tolerance = 4) const;

private:
    friend struct detail::Scene;
    explicit Overlays(detail::Scene& s) : scene(s) {}
    detail::Scene& scene;
    Result<void> erase(GroupId, bool);
    Result<void> edit(GroupId, std::optional<bool>, std::optional<double>, std::optional<int>);
};
} // namespace chart_api::chart
