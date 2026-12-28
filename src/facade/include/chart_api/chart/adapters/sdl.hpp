#pragma once
#include "../target.hpp"
#include "../inspector.hpp"
struct SDL_Window;
namespace chart_api::chart::sdl {
// Host owns the SDL video subsystem and Vulkan-capable window until detach.
RenderTarget windowTarget(SDL_Window* window);
// Render dynamic overlays without starting background chart or terrain workers.
RenderTarget overlayTarget(SDL_Window* window);
// Hidden Vulkan surface. SDL video must be initialized and a display available.
RenderTarget offscreenTarget(unsigned width, unsigned height);
} // namespace chart_api::chart::sdl
