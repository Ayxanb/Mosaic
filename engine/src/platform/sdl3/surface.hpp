#pragma once

/* What an SDL window needs so that the RHI backend of this build can present to it. Each backend
   has its own source file, chosen in CMakeLists.txt. */

#include <span>

#include <mosaic/platform/window.hpp>

namespace mosaic::window {

/* SDL_WindowFlags every window is created with. */
[[nodiscard]] u64 SurfaceWindowFlags() noexcept;

/* surface_vulkan.cpp, for the Vulkan RHI. The extensions are empty on failure. */
[[nodiscard]] MOSAIC_PLATFORM_API std::span<const char *const> GetVulkanSurfaceExtensions();
/* `instance` is a VkInstance and `out_surface` a VkSurfaceKHR *. */
[[nodiscard]] MOSAIC_PLATFORM_API bool CreateVulkanSurface(WindowHandle window, void *instance,
                                                           void *out_surface);

} /* namespace mosaic::window */
