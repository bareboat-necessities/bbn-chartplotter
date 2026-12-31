/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include <chart_api/chart/widgets/pointer.hpp>
#include <chart_api/chart/adapters/window_scale.hpp>

#include <SDL.h>

#include <cmath>

namespace chart::widgets {

bool PointerEvent::primary() const { return finger || button == SDL_BUTTON_LEFT; }

PointerOwner::Step PointerOwner::follow(const PointerEvent& event) const {
    using Phase = PointerEvent::Phase;
    if (event.finger != finger || event.phase == Phase::wheel ||
        (!event.finger && event.phase != Phase::move && event.button != button)) return Step::other;
    if (event.phase == Phase::down) return Step::lost;
    if (event.phase == Phase::up) return Step::up;
    return event.finger || (button && (event.held & SDL_BUTTON(button))) ? Step::move : Step::lost;
}

bool isPointerEvent(const SDL_Event& event) {
    switch (event.type) {
    case SDL_FINGERDOWN:
    case SDL_FINGERMOTION:
    case SDL_FINGERUP:
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
    case SDL_MOUSEMOTION:
    case SDL_MOUSEWHEEL:
        return true;
    default:
        return false;
    }
}

std::optional<PointerEvent> pointerEvent(const SDL_Event& event, Point window) {
    using Phase = PointerEvent::Phase;
    switch (event.type) {
    case SDL_FINGERDOWN:
    case SDL_FINGERMOTION:
    case SDL_FINGERUP: {
        const auto& touch = event.tfinger;
        if (touch.touchId == SDL_MOUSE_TOUCHID || !std::isfinite(touch.x) || !std::isfinite(touch.y)) return {};
        return PointerEvent{
            .phase = event.type == SDL_FINGERDOWN ? Phase::down : event.type == SDL_FINGERUP ? Phase::up : Phase::move,
            .position = {touch.x * window.x, touch.y * window.y}, .finger = Finger{touch.touchId, touch.fingerId}};
    }
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
        if (event.button.which == SDL_TOUCH_MOUSEID) return {};
        return PointerEvent{.phase = event.type == SDL_MOUSEBUTTONDOWN ? Phase::down : Phase::up,
                            .position = {double(event.button.x), double(event.button.y)}, .button = event.button.button};
    case SDL_MOUSEMOTION:
        if (event.motion.which == SDL_TOUCH_MOUSEID) return {};
        return PointerEvent{.phase = Phase::move, .position = {double(event.motion.x), double(event.motion.y)},
                            .held = event.motion.state};
    case SDL_MOUSEWHEEL:
        if (event.wheel.which == SDL_TOUCH_MOUSEID) return {};
        return PointerEvent{.phase = Phase::wheel, .position = wheelPosition(event.wheel)};
    default:
        return {};
    }
}

Point wheelPosition([[maybe_unused]] const SDL_MouseWheelEvent& wheel) {
#if SDL_VERSION_ATLEAST(2, 26, 0)
    return {double(wheel.mouseX), double(wheel.mouseY)};
#else
    return mousePosition();
#endif
}

} // namespace chart::widgets
