#pragma once
#include "sdl.hpp"
#include <vulkan/vulkan.h>

namespace chart_api::chart::vulkan {
struct Frame {
    VkPhysicalDevice physical;
    VkDevice device;
    VkRenderPass pass;
    VkFormat format;
    VkSampleCountFlagBits samples;
    VkCommandBuffer commands;
    VkExtent2D extent;
    unsigned slot, framesInFlight;
};
// Borrowed graphics objects. Prepare before the pass and draw last in subpass zero.
// No submission, command buffer reset, attachment transition or engine reentry.
// Release runs after device idle and before device destruction.
struct Composition {
    void* context{};
    void (*prepare)(void*, const Frame&) noexcept {};
    void (*draw)(void*, const Frame&) noexcept {};
    void (*release)(void*, VkDevice) noexcept {};
};
RenderTarget windowTarget(SDL_Window*, Composition);
} // namespace chart_api::chart::vulkan
