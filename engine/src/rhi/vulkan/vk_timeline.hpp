#pragma once
#if defined(MOSAIC_VULKAN_USE_VOLK)
#include <volk.h>
#else
#include <vulkan/vulkan.h>
#endif
#include <mosaic/base/defines.hpp>

namespace mosaic::rhi::detail {
inline VkSemaphoreSubmitInfo
SemaphoreInfo(VkSemaphore semaphore, u64 value,
              VkPipelineStageFlags2 stage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT) {
  return {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, semaphore, value, stage, 0};
}
inline VkResult CreateTimeline(VkDevice device, VkSemaphore *semaphore) {
  const VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr,
                                       VK_SEMAPHORE_TYPE_TIMELINE, 0};
  const VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type, 0};
  return vkCreateSemaphore(device, &info, nullptr, semaphore);
}
inline VkResult WaitTimeline(VkDevice device, VkSemaphore semaphore, u64 value,
                             u64 timeout = U64_MAX) {
  const VkSemaphoreWaitInfo wait{
      VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, 0, 1, &semaphore, &value};
  return vkWaitSemaphores(device, &wait, timeout);
}
} /* namespace mosaic::rhi::detail */
