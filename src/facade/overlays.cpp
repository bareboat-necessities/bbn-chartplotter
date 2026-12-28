#include "scene.hpp"
#include <climits>
namespace chart_api::chart {
namespace {
Error missing() {
    return {ErrorCode::invalidArgument, "Unknown overlay or group"};
}
Error stopped() {
    return {ErrorCode::invalidState, "Engine stopped"};
}
Error limit() {
    return {ErrorCode::resourceLimit, "Overlay capacity reached"};
}
bool valid(const DynamicOverlay& v) {
    return v.style.opacity >= 0 && v.style.opacity <= 1 && std::isfinite(v.style.lineWidthPixels) &&
           std::isfinite(v.style.sizePixels) && v.style.lineWidthPixels >= 0 && v.style.sizePixels >= 0 &&
           v.minimumScale >= 0 && std::isfinite(v.minimumScale) && std::isfinite(v.maximumScale) &&
           (v.maximumScale == 0 || v.maximumScale >= v.minimumScale);
}
GeoPoint* anchor(OverlayGeometry& g) {
    return std::visit(
        [](auto& item) -> GeoPoint* {
            if constexpr (requires { item.position.longitude; })
                return &item.position;
            else if constexpr (requires { item.center.longitude; })
                return &item.center;
            else
                return nullptr;
        },
        g);
}
void notify(detail::Scene& scene) {
    scene.bus->publish(OverlayChanged{});
    scene.wake();
}
} // namespace
Result<GroupId> Overlays::createGroup(std::string name) {
    auto& state = scene.overlayState;
    std::lock_guard lock(state.mutex);
    if (state.closed)
        return stopped();
    if (state.groups.size() >= 4096 || name.size() > 1024)
        return limit();
    auto id = GroupId(++state.serial);
    state.groups.emplace(id, detail::OverlayState::Group{std::move(name)});
    return id;
}
Result<void> Overlays::edit(GroupId id, std::optional<bool> visible, std::optional<double> opacity,
                            std::optional<int> order) {
    auto& state = scene.overlayState;
    {
        std::lock_guard lock(state.mutex);
        if (state.closed)
            return stopped();
        auto it = state.groups.find(id);
        if (it == state.groups.end())
            return missing();
        if (opacity && !(*opacity >= 0 && *opacity <= 1))
            return Error{ErrorCode::invalidArgument, "Opacity must be between 0 and 1"};
        if (visible)
            it->second.visible = *visible;
        if (order)
            it->second.order = *order;
        if (opacity)
            it->second.opacity = *opacity;
        for (auto& [key, o] : state.objects)
            if (o.group == id)
                state.dirty.insert(key);
    }
    notify(scene);
    return {};
}
Result<void> Overlays::setVisible(GroupId id, bool visible) {
    return edit(id, visible, {}, {});
}
Result<void> Overlays::setOpacity(GroupId id, double opacity) {
    return edit(id, {}, opacity, {});
}
Result<void> Overlays::setOrder(GroupId id, int order) {
    return edit(id, {}, {}, order);
}
Result<void> Overlays::erase(GroupId id, bool drop) {
    auto& state = scene.overlayState;
    {
        std::lock_guard lock(state.mutex);
        if (state.closed)
            return stopped();
        if (!state.groups.contains(id))
            return missing();
        std::erase_if(state.objects, [&](auto& p) {
            if (p.second.group != id)
                return false;
            state.dirty.insert(p.first);
            return true;
        });
        if (drop)
            state.groups.erase(id);
    }
    notify(scene);
    return {};
}
Result<void> Overlays::clear(GroupId id) {
    return erase(id, false);
}
Result<void> Overlays::removeGroup(GroupId id) {
    return erase(id, true);
}
Result<OverlayId> Overlays::add(GroupId group, DynamicOverlay value) {
    auto& state = scene.overlayState;
    if (!valid(value))
        return Error{ErrorCode::invalidArgument, "Invalid overlay style"};
    OverlayId id;
    {
        std::lock_guard lock(state.mutex);
        if (state.closed)
            return stopped();
        if (!state.groups.contains(group))
            return missing();
        if (state.objects.size() >= state.limit || state.dirty.size() >= 2 * state.limit)
            return limit();
        id = value.id = ++state.serial;
        state.objects.emplace(id, detail::OverlayState::Object{group, std::move(value)});
        state.dirty.insert(id);
    }
    notify(scene);
    return id;
}
Result<void> Overlays::update(OverlayId id, DynamicOverlay value) {
    auto& state = scene.overlayState;
    if (!valid(value))
        return Error{ErrorCode::invalidArgument, "Invalid overlay style"};
    {
        std::lock_guard lock(state.mutex);
        if (state.closed)
            return stopped();
        auto it = state.objects.find(id);
        if (it == state.objects.end())
            return missing();
        value.id = id;
        it->second.overlay = std::move(value);
        state.dirty.insert(id);
    }
    notify(scene);
    return {};
}
Result<void> Overlays::remove(OverlayId id) {
    auto& state = scene.overlayState;
    {
        std::lock_guard lock(state.mutex);
        if (state.closed)
            return stopped();
        if (!state.objects.erase(id))
            return missing();
        state.dirty.insert(id);
    }
    notify(scene);
    return {};
}
Result<OverlayBatchResult> Overlays::apply(OverlayBatch batch) {
    if (!scene.surface || !scene.running)
        return Error{ErrorCode::invalidState, "No active surface"};
    for (auto id : batch.remove)
        if (id >= 1ULL << 48)
            return Error{ErrorCode::invalidArgument, "Reserved overlay ID"};
    for (auto& item : batch.upsert)
        if (item.id >= 1ULL << 48)
            return Error{ErrorCode::invalidArgument, "Reserved overlay ID"};
    try {
        auto result = scene.surface->apply(scene, std::move(batch));
        scene.invalidate();
        scene.bus->publish(OverlayChanged{});
        return result;
    } catch (const std::exception& e) {
        return Error{ErrorCode::rendering, e.what()};
    }
}
Result<void> Overlays::move(OverlayId id, GeoPosition pos, std::optional<double> heading) {
    MovingTargets m;
    m.update(id, pos, heading);
    return submit(std::move(m));
}
Result<void> Overlays::submit(MovingTargets batch) {
    auto& state = scene.overlayState;
    {
        std::lock_guard lock(state.mutex);
        if (state.closed)
            return stopped();
        if (batch.changes.size() > state.limit)
            return limit();
        for (auto& change : batch.changes) {
            auto it = state.objects.find(change.id);
            if (it == state.objects.end())
                return missing();
            auto& g = it->second.overlay.geometry;
            if (!anchor(g) ||
                !(std::abs(change.position.latitude) <= 90 && std::abs(change.position.longitude) <= 180) ||
                (change.heading && (!std::holds_alternative<OverlaySymbol>(g) || !std::isfinite(*change.heading))))
                return Error{ErrorCode::invalidArgument, "Invalid moving target"};
        }
        for (auto& change : batch.changes) {
            auto& g = state.objects.at(change.id).overlay.geometry;
            *anchor(g) = {change.position.longitude, change.position.latitude};
            if (change.heading)
                std::get<OverlaySymbol>(g).bearingDegrees = *change.heading;
            state.dirty.insert(change.id);
        }
    }
    notify(scene);
    return {};
}
Result<DynamicOverlay> Overlays::snapshot(OverlayId id) const {
    auto& state = scene.overlayState;
    std::lock_guard lock(state.mutex);
    auto it = state.objects.find(id);
    if (it == state.objects.end())
        return missing();
    return it->second.overlay;
}
Result<std::vector<OverlayHit>> Overlays::pick(Pixel p, double tolerance) const {
    if (!scene.surface)
        return Error{ErrorCode::invalidState, "No presentation"};
    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !(tolerance >= 0 && std::isfinite(tolerance)))
        return Error{ErrorCode::invalidArgument, "Invalid pick"};
    auto hits = scene.surface->pick(scene.local(p), tolerance);
    if (!hits.empty())
        scene.bus->publish(OverlayPicked{hits.front()});
    return hits;
}
OverlayBatch detail::OverlayState::take(double denominator, double angle, bool visible) {
    std::lock_guard lock(mutex);
    auto now = Clock::now();
    bool expire = next && *next <= now;
    if (expire || reset || enabled != visible || scale != denominator || rotation != angle) {
        if (expire)
            next.reset();
        for (auto& [id, item] : objects) {
            auto& o = item.overlay;
            if (expire && o.expires) {
                if (*o.expires <= now)
                    dirty.insert(id);
                else if (!next || *o.expires < *next)
                    next = o.expires;
            }
            if (reset || enabled != visible || (scale != denominator && (o.minimumScale || o.maximumScale)) ||
                (angle != rotation && o.screenBearing))
                dirty.insert(id);
        }
    }
    enabled = visible;
    scale = denominator;
    rotation = angle;
    reset = false;
    OverlayBatch batch;
    batch.upsert.reserve(dirty.size());
    for (auto id : dirty) {
        auto it = objects.find(id);
        if (it == objects.end()) {
            batch.remove.push_back(id);
            continue;
        }
        auto& value = it->second.overlay;
        if (value.expires) {
            if (*value.expires <= now) {
                batch.remove.push_back(id);
                objects.erase(it);
                continue;
            }
            if (!next || *value.expires < *next)
                next = value.expires;
        }
        auto& group = groups.at(it->second.group);
        if (!enabled || !group.visible || scale < value.minimumScale ||
            (value.maximumScale && scale > value.maximumScale)) {
            batch.remove.push_back(id);
            continue;
        }
        auto& draw = batch.upsert.emplace_back(value);
        draw.policy.zOrder = int(std::clamp<long long>(1LL * group.order + value.policy.zOrder, INT_MIN, INT_MAX));
        draw.style.opacity *= group.opacity;
        if (draw.screenBearing)
            if (auto symbol = std::get_if<OverlaySymbol>(&draw.geometry))
                symbol->bearingDegrees -= angle;
    }
    dirty.clear();
    return batch;
}
} // namespace chart_api::chart
