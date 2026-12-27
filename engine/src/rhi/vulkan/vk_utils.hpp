#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#if defined(MOSAIC_VULKAN_USE_VOLK)
#include <volk.h>
#else
#include <vulkan/vulkan.h>
#endif

#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::rhi::detail {

/* Symbolic name for the VkResult codes the engine can encounter; other values
   print as "VkResult <n>". */
inline std::string VkResultName(VkResult result) {
  switch (result) {
#define MOSAIC_VK_RESULT_CASE(code)                                                                \
  case code:                                                                                       \
    return #code;
    MOSAIC_VK_RESULT_CASE(VK_SUCCESS)
    MOSAIC_VK_RESULT_CASE(VK_NOT_READY)
    MOSAIC_VK_RESULT_CASE(VK_TIMEOUT)
    MOSAIC_VK_RESULT_CASE(VK_INCOMPLETE)
    MOSAIC_VK_RESULT_CASE(VK_SUBOPTIMAL_KHR)
    MOSAIC_VK_RESULT_CASE(VK_ERROR_OUT_OF_HOST_MEMORY)
    MOSAIC_VK_RESULT_CASE(VK_ERROR_OUT_OF_DEVICE_MEMORY)
    MOSAIC_VK_RESULT_CASE(VK_ERROR_INITIALIZATION_FAILED)
    MOSAIC_VK_RESULT_CASE(VK_ERROR_DEVICE_LOST)
    MOSAIC_VK_RESULT_CASE(VK_ERROR_MEMORY_MAP_FAILED)
    MOSAIC_VK_RESULT_CASE(VK_ERROR_LAYER_NOT_PRESENT)
    MOSAIC_VK_RESULT_CASE(VK_ERROR_EXTENSION_NOT_PRESENT)
    MOSAIC_VK_RESULT_CASE(VK_ERROR_FEATURE_NOT_PRESENT)
    MOSAIC_VK_RESULT_CASE(VK_ERROR_INCOMPATIBLE_DRIVER)
    MOSAIC_VK_RESULT_CASE(VK_ERROR_TOO_MANY_OBJECTS)
    MOSAIC_VK_RESULT_CASE(VK_ERROR_FORMAT_NOT_SUPPORTED)
    MOSAIC_VK_RESULT_CASE(VK_ERROR_FRAGMENTED_POOL)
    MOSAIC_VK_RESULT_CASE(VK_ERROR_OUT_OF_POOL_MEMORY)
    MOSAIC_VK_RESULT_CASE(VK_ERROR_SURFACE_LOST_KHR)
    MOSAIC_VK_RESULT_CASE(VK_ERROR_NATIVE_WINDOW_IN_USE_KHR)
    MOSAIC_VK_RESULT_CASE(VK_ERROR_OUT_OF_DATE_KHR)
    MOSAIC_VK_RESULT_CASE(VK_PIPELINE_COMPILE_REQUIRED)
#undef MOSAIC_VK_RESULT_CASE
  default:
    return "VkResult " + std::to_string(static_cast<i32>(result));
  }
}

inline VoidResult VkStatus(VkResult result, std::string_view operation) {
  if (result == VK_SUCCESS)
    return {};
  auto category =
      result == VK_ERROR_DEVICE_LOST ? ErrorCategory::DeviceLost : ErrorCategory::DeviceFailure;
  return std::unexpected(
      Error{category, std::string(operation) + " failed (" + VkResultName(result) + ")"});
}

inline auto VkError(VkResult result, std::string_view operation) {
  return std::unexpected(VkStatus(result, operation).error());
}

template <typename VkHandle> inline u64 VkHandleToU64(VkHandle handle) noexcept {
  if constexpr (std::is_pointer_v<VkHandle>) {
    return static_cast<u64>(reinterpret_cast<std::uintptr_t>(handle));
  } else {
    return static_cast<u64>(handle);
  }
}

/* Two-call Vulkan enumeration helper for VkResult-returning queries with
 * VK_INCOMPLETE retry handling. */
template <class T, class Enumerate>
Result<std::vector<T>> Enumerated(Enumerate enumerate,
                                  std::string_view operation = "Vulkan enumeration") {
  for (;;) {
    u32 count = 0;
    if (const auto result = enumerate(&count, nullptr); result != VK_SUCCESS)
      return VkError(result, operation);
    if (count == 0)
      return std::vector<T>{};
    std::vector<T> items(count);
    const auto result = enumerate(&count, items.data());
    if (result == VK_INCOMPLETE)
      continue;
    if (result != VK_SUCCESS)
      return VkError(result, operation);
    items.resize(count);
    return items;
  }
}

/* Two-call Vulkan enumeration helper for void-returning queries such as
 * vkGetPhysicalDeviceQueueFamilyProperties. */
template <class T, class Enumerate> std::vector<T> EnumeratedVoid(Enumerate enumerate) {
  u32 count = 0;
  enumerate(&count, nullptr);
  if (count == 0)
    return {};
  std::vector<T> items(count);
  enumerate(&count, items.data());
  items.resize(count);
  return items;
}

} /* namespace mosaic::rhi::detail */
