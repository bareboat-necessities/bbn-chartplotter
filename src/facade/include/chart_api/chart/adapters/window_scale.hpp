/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "../map_types.hpp"

#if __has_include(<SDL.h>)
#include <SDL.h>
#else
#include <SDL2/SDL.h>
#endif
#include <optional>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace chart {

// Controls, text and symbols are sized in logical pixels. SDL already hides the
// scale of a scaled desktop, but reports one unit per pixel on a dense panel
// without desktop scaling, such as a phone display driven through X11. The
// window carries the extra factor, so the renderer and the input agree on it.
inline constexpr double maximumWindowScale = 4;
// The scale of the display and the user's magnification multiply.
inline constexpr double maximumMagnifiedScale = 4 * maximumWindowScale;
inline constexpr const char* windowScaleKey = "chart_api-window-scale";

[[nodiscard]] inline long windowScaleThousandths(double scale) {
    return std::lround(std::clamp(scale, 0.5, maximumMagnifiedScale) * 1000);
}

inline void setWindowScale(SDL_Window* window, double scale) {
    const auto thousandths = windowScaleThousandths(scale);
    SDL_SetWindowData(window, windowScaleKey, reinterpret_cast<void*>(static_cast<std::intptr_t>(thousandths)));
}

[[nodiscard]] inline double windowScale(SDL_Window* window) {
    const auto stored = window ? reinterpret_cast<std::intptr_t>(SDL_GetWindowData(window, windowScaleKey)) : 0;
    return stored ? static_cast<double>(stored) / 1000 : 1;
}

[[nodiscard]] inline Point logicalWindowSize(int width, int height, double scale) {
    const auto logical = [&](int size) { return size > 0 ? std::max(1., std::round(size / scale)) : 0.; };
    return {logical(width), logical(height)};
}

[[nodiscard]] inline Point windowSize(SDL_Window* window) {
    int width{};
    int height{};
    SDL_GetWindowSize(window, &width, &height);
    return logicalWindowSize(width, height, windowScale(window));
}

// Position of the mouse in logical pixels of the window it is over.
[[nodiscard]] inline Point mousePosition() {
    int x{};
    int y{};
    SDL_GetMouseState(&x, &y);
    const auto scale = windowScale(SDL_GetMouseFocus());
    return {std::floor(x / scale), std::floor(y / scale)};
}

// Finger positions are fractions of the window and need no conversion.
inline void toLogicalPixels(SDL_Event& event, double scale) {
    if (scale == 1) return;
    const auto at = [&](Sint32 value) { return static_cast<Sint32>(std::floor(value / scale)); };
    if (event.type == SDL_MOUSEMOTION) {
        // Differences of rounded positions, so that a slow drag loses nothing.
        auto& motion = event.motion;
        motion.xrel = at(motion.x) - at(motion.x - motion.xrel);
        motion.yrel = at(motion.y) - at(motion.y - motion.yrel);
        motion.x = at(motion.x);
        motion.y = at(motion.y);
    } else if (event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEBUTTONUP) {
        event.button.x = at(event.button.x);
        event.button.y = at(event.button.y);
    }
#if SDL_VERSION_ATLEAST(2, 26, 0)
    else if (event.type == SDL_MOUSEWHEEL) {
        event.wheel.mouseX = at(event.wheel.mouseX);
        event.wheel.mouseY = at(event.wheel.mouseY);
    }
#endif
}

// Displays up to this wide are held in the hand or mounted within reach.
inline constexpr double handheldInches = 4;

// Virtual displays, older ones and SDL 2 on top of SDL 3 report no real density.
// Only phones are both upright and this narrow, so take the usual 2.7 inches there.
[[nodiscard]] inline double displayDensity(Point size, double unitsPerInch) {
    if (unitsPerInch > 96 && unitsPerInch <= 900) return unitsPerInch;
    return size.x >= 640 && size.y >= 1.9 * size.x ? size.x / 2.7 : 0;
}

// The display's size in SDL window units and its density in the same units.
[[nodiscard]] inline bool handheldDisplay(Point size, double unitsPerInch) {
    const auto density = displayDensity(size, unitsPerInch);
    return density > 0 && std::min(size.x, size.y) / density <= handheldInches;
}

// About 160 logical pixels to the inch, which makes a 48 pixel button 7.6 mm
// wide. The scale never leaves fewer than 320 pixels across, and desktop
// monitors keep the scale that the desktop selected.
[[nodiscard]] inline double automaticWindowScale(Point size, double unitsPerInch) {
    if (!handheldDisplay(size, unitsPerInch)) return 1;
    const auto wanted = std::min(displayDensity(size, unitsPerInch) / 160, std::min(size.x, size.y) / 320);
    return std::clamp(std::floor(wanted * 4) / 4, 1., maximumWindowScale);
}

} // namespace chart
