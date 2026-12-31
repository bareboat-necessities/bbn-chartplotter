/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chart_api/chart/map_types.hpp>

#include <cstdint>
#include <optional>
#include <utility>

// Panels that only hold a press do not need SDL in their headers.
union SDL_Event;
struct SDL_MouseWheelEvent;

namespace chart::widgets {

// SDL's ids of the touch device and the finger.
using Finger = std::pair<std::int64_t, std::int64_t>;

// A mouse or finger event in logical pixels.
struct PointerEvent {
    enum class Phase { down, move, up, wheel } phase{};
    Point position;
    std::optional<Finger> finger{}; // Empty for the mouse.
    std::uint8_t button{};  // The mouse button that was pressed or released.
    std::uint32_t held{};   // SDL's mask of mouse buttons that are down during a move.

    // A finger or the left mouse button. Moves and the wheel have no button.
    [[nodiscard]] bool primary() const;
};

// The finger or mouse button that began a press. Nothing else can end it.
struct PointerOwner {
    std::optional<Finger> finger{};
    std::uint8_t button{};

    explicit PointerOwner(const PointerEvent& down) : finger(down.finger), button(down.button) {}

    // Lost means that the release never arrived. The caller then starts over with this event.
    enum class Step { other, move, up, lost };
    [[nodiscard]] Step follow(const PointerEvent& event) const;
};

[[nodiscard]] bool isPointerEvent(const SDL_Event& event);

// Empty for other events, for those that SDL makes up from the other device
// and for a finger without a valid position.
[[nodiscard]] std::optional<PointerEvent> pointerEvent(const SDL_Event& event, Point window);

[[nodiscard]] Point wheelPosition(const SDL_MouseWheelEvent& wheel);

} // namespace chart::widgets
