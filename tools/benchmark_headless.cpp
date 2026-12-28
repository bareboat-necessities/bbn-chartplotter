// Optional Linux benchmark adapter for Mesa without a window server.
// Only load into the benchmark process with SDL_VIDEODRIVER=dummy.
#include <SDL.h>
#include <SDL_vulkan.h>
#include <vulkan/vulkan.h>
#include <dlfcn.h>

#include <array>
#include <cstdio>
#include <cstdlib>

extern "C" SDL_Window* SDL_CreateWindow(const char* title, int x, int y, int w, int h, Uint32 flags) {
    const auto create = reinterpret_cast<decltype(&SDL_CreateWindow)>(dlsym(RTLD_NEXT, "SDL_CreateWindow"));
    return create(title, x, y, w, h, flags & ~SDL_WINDOW_VULKAN);
}

extern "C" SDL_bool SDL_Vulkan_GetInstanceExtensions(SDL_Window*, unsigned* count, const char** names) {
    if (names) {
        if (*count < 2) return SDL_FALSE;
        names[0] = VK_KHR_SURFACE_EXTENSION_NAME;
        names[1] = VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME;
    }
    *count = 2;
    return SDL_TRUE;
}

extern "C" SDL_bool SDL_Vulkan_CreateSurface(SDL_Window*, VkInstance instance, VkSurfaceKHR* surface) {
    VkHeadlessSurfaceCreateInfoEXT info{};
    info.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT;
    const auto create = reinterpret_cast<PFN_vkCreateHeadlessSurfaceEXT>(
        vkGetInstanceProcAddr(instance, "vkCreateHeadlessSurfaceEXT"));
    return create && create(instance, &info, nullptr, surface) == VK_SUCCESS ? SDL_TRUE : SDL_FALSE;
}

extern "C" void SDL_Vulkan_GetDrawableSize(SDL_Window* window, int* width, int* height) {
    SDL_GetWindowSize(window, width, height);
}

// Deliver one input every three presents, independent of wall-clock speed.
extern "C" VkResult vkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* present) {
    static const auto submit = reinterpret_cast<PFN_vkQueuePresentKHR>(dlsym(RTLD_NEXT, "vkQueuePresentKHR"));
    static const bool replay = std::getenv("CHART_API_BENCHMARK_REPLAY");
    static unsigned frames{};
    const auto result = submit(queue, present);
    if (!replay || result != VK_SUCCESS || ++frames < 6 || frames % 3) return result;
    constexpr std::array keys{SDLK_RIGHT, SDLK_e, SDLK_w, SDLK_EQUALS, SDLK_u,
                              SDLK_d, SDLK_MINUS, SDLK_s, SDLK_q, SDLK_LEFT};
    const auto step = (frames - 6) / 3;
    if (step < 3 * keys.size()) {
        SDL_Event event{};
        event.type = SDL_KEYDOWN;
        event.key.state = SDL_PRESSED;
        event.key.keysym.sym = keys[step % keys.size()];
        if (SDL_PushEvent(&event) == 1) std::fprintf(stderr, "Replay key %u\n", step);
    }
    return result;
}
