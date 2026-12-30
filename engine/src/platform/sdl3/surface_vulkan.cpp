#include "sdl3/surface.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include "platform_log.hpp"

namespace mosaic::window {

u64 SurfaceWindowFlags() noexcept { return SDL_WINDOW_VULKAN; }

std::span<const char *const> GetVulkanSurfaceExtensions() {
  Uint32 count = 0;
  const char *const *extensions = SDL_Vulkan_GetInstanceExtensions(&count);
  return extensions != nullptr ? std::span(extensions, count) : std::span<const char *const>{};
}

bool CreateVulkanSurface(WindowHandle window, void *instance, void *out_surface) {
  if (!SDL_Vulkan_CreateSurface(static_cast<SDL_Window *>(GetNativeHandle(window)),
                                static_cast<VkInstance>(instance), nullptr,
                                static_cast<VkSurfaceKHR *>(out_surface))) {
    MOSAIC_LOG_ERROR(::mosaic::logcat::LogWindow, "Creating Vulkan surface for window failed: {}",
                     SDL_GetError());
    return false;
  }
  return true;
}

} /* namespace mosaic::window */
