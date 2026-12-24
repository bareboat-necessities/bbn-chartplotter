/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <SDL.h>

#include <optional>
#include <utility>

namespace chart::widgets {

using Finger = std::pair<SDL_TouchID, SDL_FingerID>;

// A mouse or finger event in logical pixels.
struct PointerEvent {
    enum class Phase { down, move, up, wheel } phase{};
    Point position;
    std::optional<Finger> finger{}; // Empty for the mouse.
    Uint8 button{};  // The mouse button that was pressed or released.
    Uint32 held{};   // SDL's mask of mouse buttons that are down during a move.

    // A finger or the left mouse button. Moves and the wheel have no button.
    [[nodiscard]] bool primary() const { return finger || button == SDL_BUTTON_LEFT; }
};

[[nodiscard]] bool isPointerEvent(const SDL_Event& event);

// Empty for other events, for those that SDL makes up from the other device
// and for a finger without a valid position.
[[nodiscard]] std::optional<PointerEvent> pointerEvent(const SDL_Event& event, Point window);

[[nodiscard]] Point wheelPosition(const SDL_MouseWheelEvent& wheel);

} // namespace chart::widgets
