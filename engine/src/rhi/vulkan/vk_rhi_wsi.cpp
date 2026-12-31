#include "platform/sdl3/surface.hpp"
#include "vk_rhi.hpp"

#include "../rhi_log.hpp"
#include "../rhi_validate.hpp"

#include <chrono>

namespace mosaic::rhi::detail {
namespace {
Format SwapchainFormat(VkFormat format) {
  switch (format) {
  case VK_FORMAT_B8G8R8A8_UNORM:
    return Format::B8G8R8A8_UNORM;
  case VK_FORMAT_B8G8R8A8_SRGB:
    return Format::B8G8R8A8_UNORM_SRGB;
  case VK_FORMAT_R8G8B8A8_UNORM:
    return Format::R8G8B8A8_UNORM;
  case VK_FORMAT_R8G8B8A8_SRGB:
    return Format::R8G8B8A8_UNORM_SRGB;
  default:
    return Format::UNKNOWN;
  }
}
VkResult CreateBinary(VkDevice device, VkSemaphore *semaphore) {
  const VkSemaphoreCreateInfo create{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  return vkCreateSemaphore(device, &create, nullptr, semaphore);
}
/* Out-of-date swapchains cannot be recreated while the surface is 0x0 (minimized
   windows on Windows/X11); report that as ZeroExtent so callers skip instead of resize.
   A failed query falls back to OutOfDate and lets the resize surface the error. */
SwapchainStatus OutOfDateStatus(VkPhysicalDevice physical, VulkanSurface &surface) {
  if (surface.lost)
    return SwapchainStatus::OutOfDate;
  VkSurfaceCapabilitiesKHR capabilities{};
  const auto result =
      vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface.handle, &capabilities);
  surface.lost = result == VK_ERROR_SURFACE_LOST_KHR;
  if (result == VK_SUCCESS &&
      (capabilities.currentExtent.width == 0u || capabilities.currentExtent.height == 0u))
    return SwapchainStatus::ZeroExtent;
  return SwapchainStatus::OutOfDate;
}
/* CompositeAlpha enumerates Vulkan's modes in bit order. */
VkCompositeAlphaFlagBitsKHR ToVk(CompositeAlpha mode) {
  return static_cast<VkCompositeAlphaFlagBitsKHR>(1u << static_cast<u32>(mode));
}
static_assert(1u << static_cast<u32>(CompositeAlpha::Opaque) == VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR);
static_assert(1u << static_cast<u32>(CompositeAlpha::PreMultiplied) ==
              VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR);
static_assert(1u << static_cast<u32>(CompositeAlpha::PostMultiplied) ==
              VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR);
static_assert(1u << static_cast<u32>(CompositeAlpha::Inherit) ==
              VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR);
bool PresentQueued(VkResult result) {
  return result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR ||
         result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_ERROR_SURFACE_LOST_KHR;
}
} /* namespace */

Result<std::shared_ptr<VulkanSurface>>
VulkanBackend::CreateSurface(window::WindowHandle window) const {
  if (!window::IsAlive(window))
    return Invalid("Invalid presentation window");
  auto created = std::make_shared<VulkanSurface>(instance, window);
  if (!window::CreateVulkanSurface(window, instance, &created->handle))
    return Failure("Create Vulkan presentation surface");
  return created;
}

VoidResult VulkanBackend::Create(VulkanObject &object, const SwapchainDesc &desc,
                                 VulkanObject *old) {
  if (old && !old->surface->lost) {
    object.surface = old->surface;
  } else if (!old && desc.window == surface->window && !surface->lost) {
    object.surface = surface;
  } else {
    /* A window can have only one swapchain that is not retired, and a retired one can only be
       replaced on its own surface. */
    if (old && old->swapchain) {
      vkDestroySwapchainKHR(device, old->swapchain, nullptr);
      old->swapchain = VK_NULL_HANDLE;
      old->retired_swapchain = true;
      old->needs_resize = true;
    }
    MOSAIC_TRY_ASSIGN(object.surface, CreateSurface(desc.window));
    VkBool32 presentable = VK_FALSE;
    const auto queried = vkGetPhysicalDeviceSurfaceSupportKHR(
        physical, Queue(QueueType::Graphics).family, object.surface->handle, &presentable);
    if (queried != VK_SUCCESS)
      return VkError(queried, "Query Vulkan presentation queue");
    if (!presentable)
      return Failure("The graphics queue cannot present to this window");
    if (desc.window == surface->window)
      surface = object.surface;
  }
  const VkSurfaceKHR target_surface = object.surface->handle;
  VkSurfaceCapabilitiesKHR capabilities{};
  auto result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, target_surface, &capabilities);
  if (result != VK_SUCCESS)
    return VkError(result, "Query swapchain capabilities");
  VkExtent2D extent = capabilities.currentExtent;
  if (extent.width == U32_MAX) {
    extent.width = std::clamp(desc.width, capabilities.minImageExtent.width,
                              capabilities.maxImageExtent.width);
    extent.height = std::clamp(desc.height, capabilities.minImageExtent.height,
                               capabilities.maxImageExtent.height);
  }
  if (!extent.width || !extent.height)
    return Invalid("Vulkan surface has zero extent");
  auto formats_result = Enumerated<VkSurfaceFormatKHR>(
      [&](u32 *count, VkSurfaceFormatKHR *output) {
        return vkGetPhysicalDeviceSurfaceFormatsKHR(physical, target_surface, count, output);
      },
      "Query swapchain formats");
  if (!formats_result)
    return std::unexpected(formats_result.error());
  const auto &formats = *formats_result;
  if (formats.empty())
    return Failure("Vulkan surface has no formats");
  auto target = std::ranges::find_if(formats, [](const auto &f) {
    return f.format == VK_FORMAT_B8G8R8A8_UNORM &&
           f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  });
  if (target == formats.end())
    target = std::ranges::find_if(formats, [](const auto &f) {
      return SwapchainFormat(f.format) != Format::UNKNOWN &&
             f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    });
  if (target == formats.end())
    target = std::ranges::find_if(
        formats, [](const auto &f) { return SwapchainFormat(f.format) != Format::UNKNOWN; });
  if (target == formats.end())
    return Failure("Vulkan surface has no supported RHI swapchain format");
  VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
  if (!desc.vsync) {
    auto modes_result = Enumerated<VkPresentModeKHR>(
        [&](u32 *count, VkPresentModeKHR *output) {
          return vkGetPhysicalDeviceSurfacePresentModesKHR(physical, target_surface, count, output);
        },
        "Query present modes");
    if (!modes_result)
      return std::unexpected(modes_result.error());
    const auto &modes = *modes_result;
    if (std::ranges::find(modes, VK_PRESENT_MODE_MAILBOX_KHR) != modes.end())
      mode = VK_PRESENT_MODE_MAILBOX_KHR;
    else if (std::ranges::find(modes, VK_PRESENT_MODE_IMMEDIATE_KHR) != modes.end())
      mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
  }
  VkSwapchainCreateInfoKHR create{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
  create.surface = target_surface;
  create.minImageCount = std::max(capabilities.minImageCount, 3u);
  if (capabilities.maxImageCount)
    create.minImageCount = std::min(create.minImageCount, capabilities.maxImageCount);
  create.imageFormat = target->format;
  create.imageColorSpace = target->colorSpace;
  create.imageExtent = extent;
  create.imageArrayLayers = 1;
  create.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  if (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)
    create.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  if (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
    create.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  create.preTransform = capabilities.currentTransform;
  object.composite_alpha =
      SelectCompositeAlpha(capabilities.supportedCompositeAlpha, desc.composite_alpha);
  create.compositeAlpha = ToVk(object.composite_alpha);
  create.presentMode = mode;
  create.clipped = VK_TRUE;
  const bool retire_old = old && !old->retired_swapchain;
  if (retire_old)
    create.oldSwapchain = old->swapchain;
  result = vkCreateSwapchainKHR(device, &create, nullptr, &object.swapchain);
  if (result != VK_SUCCESS)
    return VkError(result, "Create Vulkan swapchain");
  if (retire_old) {
    old->retired_swapchain = true;
    old->needs_resize = true;
  }
  MOSAIC_LOG_DEBUG(logcat::LogRhi, "Swapchain {} at {}x{}, {} images requested",
                   retire_old ? "recreated" : "created", extent.width, extent.height,
                   create.minImageCount);
  object.texture = {.format = SwapchainFormat(target->format),
                    .width = extent.width,
                    .height = extent.height,
                    .usage = TextureUsage::ColorAttachment};
  if (create.imageUsage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)
    object.texture.usage = object.texture.usage | TextureUsage::TransferDestination;
  if (create.imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
    object.texture.usage = object.texture.usage | TextureUsage::TransferSource;

  auto images_result = Enumerated<VkImage>(
      [&](u32 *count, VkImage *output) {
        return vkGetSwapchainImagesKHR(device, object.swapchain, count, output);
      },
      "Query swapchain images");
  if (!images_result)
    return std::unexpected(images_result.error());
  const auto &images = *images_result;
  object.images.resize(images.size());
  for (u32 i = 0; i < VulkanObject::kAcquireRingSize; ++i) {
    if ((result = CreateBinary(device, &object.acquire[i])) != VK_SUCCESS)
      return VkError(result, "Create swapchain acquire semaphore");
  }
  if (!release_images) {
    /* Key fallback present-ready binary semaphores 1:1 to swapchain image
     * indices so a semaphore is only reused after the presentation engine
     * returns that exact swapchain image from vkAcquireNextImageKHR. */
    const size_t present_count = images.size();
    object.present_ready.resize(present_count, VK_NULL_HANDLE);
    object.present_ready_submitted.assign(present_count, 0u);
    for (size_t i = 0; i < present_count; ++i) {
      if ((result = CreateBinary(device, &object.present_ready[i])) != VK_SUCCESS)
        return VkError(result, "Create per-image swapchain present semaphore");
    }
  }
  for (size_t i = 0; i < images.size(); ++i) {
    auto &backbuffer = object.images[i];
    backbuffer.image = images[i];
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = images[i];
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = target->format;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if ((result = vkCreateImageView(device, &view, nullptr, &backbuffer.view)) != VK_SUCCESS)
      return VkError(result, "Create swapchain image view");
    if (release_images) {
      if ((result = CreateBinary(device, &backbuffer.ready)) != VK_SUCCESS)
        return VkError(result, "Create swapchain present semaphore");
      const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
      if ((result = vkCreateFence(device, &fence, nullptr, &backbuffer.present_done)) != VK_SUCCESS)
        return VkError(result, "Create WSI present fence");
    }
  }
  object.recycled_wrappers.reserve(images.size());
  for (size_t i = 0; i < images.size(); ++i) {
    auto wrapper = std::make_unique<VulkanObject>(*this);
    wrapper->borrowed_image = true;
    object.recycled_wrappers.push_back(std::move(wrapper));
  }
  return {};
}

void VulkanBackend::RecycleBorrowed(NativeObject &swapchain, std::unique_ptr<NativeObject> image) {
  if (!image)
    return;
  auto &vk_img = static_cast<VulkanObject &>(*image);
  vk_img.image = VK_NULL_HANDLE;
  vk_img.attachment = VK_NULL_HANDLE;
  vk_img.borrowed_image = true;
  static_cast<VulkanObject &>(swapchain).recycled_wrappers.push_back(std::move(image));
}

Result<NativeAcquisition> VulkanBackend::Acquire(NativeObject &native, u64 timeout) {
  auto &sc = static_cast<VulkanObject &>(native);
  if (sc.needs_resize)
    return NativeAcquisition{.status = OutOfDateStatus(physical, *sc.surface)};
  const u32 slot_idx = sc.acquire_cursor % VulkanObject::kAcquireRingSize;
  if (sc.acquire_consumed[slot_idx]) {
    const auto start = std::chrono::steady_clock::now();
    auto wait = Wait(QueueType::Graphics, sc.acquire_consumed[slot_idx], timeout);
    if (!wait)
      return std::unexpected(wait.error());
    if (!*wait)
      return NativeAcquisition{.status = SwapchainStatus::Timeout};
    sc.acquire_consumed[slot_idx] = 0;
    if (timeout != WholeSize) {
      const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now() - start)
                               .count();
      timeout = u64(elapsed) < timeout ? timeout - u64(elapsed) : 0;
    }
  }
  /* An infinite timeout is only legal when forward progress is guaranteed by
   * the surface. */
  timeout = std::min(timeout, u64{1'000'000'000});
  const auto result = vkAcquireNextImageKHR(device, sc.swapchain, timeout, sc.acquire[slot_idx],
                                            VK_NULL_HANDLE, &sc.active_image);
  if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
    sc.active_image = InvalidIndex;
    if (result == VK_TIMEOUT || result == VK_NOT_READY)
      return NativeAcquisition{.status = SwapchainStatus::Timeout};
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_ERROR_SURFACE_LOST_KHR) {
      sc.needs_resize = true;
      sc.surface->lost = result == VK_ERROR_SURFACE_LOST_KHR;
      return NativeAcquisition{.status = OutOfDateStatus(physical, *sc.surface)};
    }
    return VkError(result, "Acquire Vulkan swapchain image");
  }
  /* The acquired image must still be presented; recreate on the next Acquire. */
  if (result == VK_SUBOPTIMAL_KHR)
    sc.needs_resize = true;
  sc.active_acquire_idx = slot_idx;
  sc.acquire_cursor = (slot_idx + 1u) % VulkanObject::kAcquireRingSize;
  if (!sc.present_ready.empty()) {
    sc.active_present_ready_idx = sc.active_image;
    if (sc.present_ready_submitted[sc.active_image]) {
      auto wait = Wait(QueueType::Graphics, sc.present_ready_submitted[sc.active_image], WholeSize);
      if (!wait)
        return std::unexpected(wait.error());
      sc.present_ready_submitted[sc.active_image] = 0;
    }
  }
  auto &backbuffer = sc.images[sc.active_image];
  if (backbuffer.present_pending) {
    const auto wait_result =
        vkWaitForFences(device, 1, &backbuffer.present_done, VK_TRUE, WholeSize);
    if (wait_result != VK_SUCCESS)
      return VkError(wait_result, "Wait for previous WSI present");
    backbuffer.present_pending = false;
    if (const auto reset = vkResetFences(device, 1, &backbuffer.present_done); reset != VK_SUCCESS)
      return VkError(reset, "Reset WSI present fence");
  }
  std::unique_ptr<NativeObject> object;
  if (!sc.recycled_wrappers.empty()) {
    object = std::move(sc.recycled_wrappers.back());
    sc.recycled_wrappers.pop_back();
  } else {
    object = std::make_unique<VulkanObject>(*this);
  }
  auto &vk_obj = static_cast<VulkanObject &>(*object);
  vk_obj.borrowed_image = true;
  vk_obj.image = backbuffer.image;
  vk_obj.attachment = backbuffer.view;
  vk_obj.texture = sc.texture;
  return NativeAcquisition{std::move(object), sc.texture,
                           result == VK_SUBOPTIMAL_KHR ? SwapchainStatus::Suboptimal
                                                       : SwapchainStatus::Ready};
}

Result<SwapchainStatus> VulkanBackend::Present(NativeObject &native, bool &released) {
  auto &sc = static_cast<VulkanObject &>(native);
  if (sc.release_consumed || sc.active_image == InvalidIndex)
    return Invalid("No active Vulkan acquisition to present");
  auto &image = sc.images[sc.active_image];
  const VkSemaphore ready = sc.CurrentPresentReady();
  const VkSwapchainPresentFenceInfoKHR fence{VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR,
                                             nullptr, 1, &image.present_done};
  const VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                                 release_images ? &fence : nullptr,
                                 1,
                                 &ready,
                                 1,
                                 &sc.swapchain,
                                 &sc.active_image,
                                 nullptr};
  const auto result = vkQueuePresentKHR(Queue(QueueType::Graphics).queue, &present);
  if (PresentQueued(result)) {
    image.present_pending = release_images && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR);
    if (!image.present_pending)
      sc.uncertain_present = true;
    sc.active_image = InvalidIndex;
    released = true;
  }
  if (result == VK_SUCCESS)
    return SwapchainStatus::Ready;
  if (result == VK_SUBOPTIMAL_KHR || result == VK_ERROR_OUT_OF_DATE_KHR ||
      result == VK_ERROR_SURFACE_LOST_KHR)
    sc.needs_resize = true;
  if (result == VK_ERROR_SURFACE_LOST_KHR)
    sc.surface->lost = true;
  if (result == VK_SUBOPTIMAL_KHR)
    return SwapchainStatus::Suboptimal;
  if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_ERROR_SURFACE_LOST_KHR)
    return SwapchainStatus::OutOfDate;
  return VkError(result, "Present Vulkan swapchain image");
}

VoidResult VulkanBackend::Release(NativeObject &native) {
  auto &sc = static_cast<VulkanObject &>(native);
  if (sc.active_image == InvalidIndex)
    return {};
  if (!sc.release_consumed) {
    const u64 consumed_timeline = sc.CurrentAcquireConsumed();
    if (consumed_timeline) {
      auto wait = Wait(QueueType::Graphics, consumed_timeline, WholeSize);
      if (!wait)
        return std::unexpected(wait.error());
    }
    VkFence fence = VK_NULL_HANDLE;
    const VkFenceCreateInfo create{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (auto result = vkCreateFence(device, &create, nullptr, &fence); result != VK_SUCCESS)
      return VkError(result, "Create WSI release fence");
    const auto semaphore = SemaphoreInfo(
        consumed_timeline ? sc.CurrentPresentReady() : sc.CurrentAcquire(), 0,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT);
    const VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2, nullptr, 0, 1, &semaphore};
    auto result = vkQueueSubmit2(Queue(QueueType::Graphics).queue, 1, &submit, fence);
    if (result == VK_SUCCESS)
      result = vkWaitForFences(device, 1, &fence, VK_TRUE, WholeSize);
    vkDestroyFence(device, fence, nullptr);
    if (result != VK_SUCCESS)
      return VkError(result, "Consume WSI semaphore on release");
    sc.release_consumed = true;
    sc.CurrentAcquireConsumed() = 0;
    if (auto *submitted = sc.CurrentPresentReadySubmitted())
      *submitted = 0;
  }
  if (release_images) {
    const VkReleaseSwapchainImagesInfoKHR release{
        VK_STRUCTURE_TYPE_RELEASE_SWAPCHAIN_IMAGES_INFO_KHR, nullptr, sc.swapchain, 1,
        &sc.active_image};
    if (auto result = release_images(device, &release); result != VK_SUCCESS)
      return VkError(result, "Release Vulkan swapchain image");
  } else {
    sc.needs_resize = true;
  }
  sc.release_consumed = false;
  sc.active_image = InvalidIndex;
  return {};
}

VoidResult VulkanBackend::RetireSwapchain(NativeObject &native) {
  auto &sc = static_cast<VulkanObject &>(native);
  if (const u64 last = sc.LastSemaphoreUse()) {
    auto wait = Wait(QueueType::Graphics, last, WholeSize);
    if (!wait)
      return std::unexpected(wait.error());
    std::ranges::fill(sc.acquire_consumed, 0u);
    std::ranges::fill(sc.present_ready_submitted, 0u);
  }
  if (!release_images || sc.uncertain_present) {
    if (auto result = vkQueueWaitIdle(Queue(QueueType::Graphics).queue); result != VK_SUCCESS)
      return VkError(result, "Wait for WSI queue idle");
  } else {
    for (auto &image : sc.images) {
      if (!image.present_pending)
        continue;
      auto result = vkWaitForFences(device, 1, &image.present_done, VK_TRUE, WholeSize);
      if (result != VK_SUCCESS)
        return VkError(result, "Retire Vulkan present fence");
      image.present_pending = false;
    }
  }
  sc.drained_for_destroy = true;
  return {};
}

Format VulkanBackend::GetSwapchainFormat(const NativeObject &native) const {
  return static_cast<const VulkanObject &>(native).texture.format;
}
CompositeAlpha VulkanBackend::GetSwapchainCompositeAlpha(const NativeObject &native) const {
  return static_cast<const VulkanObject &>(native).composite_alpha;
}
} /* namespace mosaic::rhi::detail */
