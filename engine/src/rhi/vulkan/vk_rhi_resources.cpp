#include "vk_rhi.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace mosaic::rhi::detail {
namespace {

VkBufferUsageFlags BufferFlags(BufferUsage usage) {
  VkBufferUsageFlags flags = 0;
  if (Has(usage, BufferUsage::TransferSource))
    flags |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  if (Has(usage, BufferUsage::TransferDestination))
    flags |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  if (Has(usage, BufferUsage::Index))
    flags |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
  if (Has(usage, BufferUsage::Vertex))
    flags |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
  if (Has(usage, BufferUsage::Indirect))
    flags |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
  if (Has(usage, BufferUsage::Uniform))
    flags |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
  if (Has(usage, BufferUsage::Storage))
    flags |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  if (Has(usage, BufferUsage::DeviceAddress))
    flags |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
  return flags;
}
VkImageUsageFlags ImageFlags(TextureUsage usage) {
  VkImageUsageFlags flags = 0;
  if (Has(usage, TextureUsage::TransferSource))
    flags |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  if (Has(usage, TextureUsage::TransferDestination))
    flags |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  if (Has(usage, TextureUsage::Sampled))
    flags |= VK_IMAGE_USAGE_SAMPLED_BIT;
  if (Has(usage, TextureUsage::Storage))
    flags |= VK_IMAGE_USAGE_STORAGE_BIT;
  if (Has(usage, TextureUsage::ColorAttachment))
    flags |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  if (Has(usage, TextureUsage::DepthStencilAttachment))
    flags |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
  return flags;
}
HeapKind HeapKindOf(MemoryAccess access) noexcept {
  switch (access) {
  case MemoryAccess::Upload:
    return HeapKind::Upload;
  case MemoryAccess::Readback:
    return HeapKind::Readback;
  case MemoryAccess::Device:
  default:
    return HeapKind::GpuOnly;
  }
}
HeapKind HeapKindOf(TextureUsage usage) noexcept {
  if (Has(usage, TextureUsage::ColorAttachment) || Has(usage, TextureUsage::DepthStencilAttachment))
    return HeapKind::RenderTargetTransient;
  return HeapKind::GpuOnly;
}
MemoryRequirements RequirementsOf(const VkMemoryRequirements2 &requirements,
                                  const VkMemoryDedicatedRequirements &dedicated,
                                  MemoryClass memory_class, HeapKind heap_kind) {
  const auto &req = requirements.memoryRequirements;
  return {req.size,
          req.alignment,
          req.memoryTypeBits,
          memory_class,
          dedicated.requiresDedicatedAllocation != 0,
          heap_kind};
}
VkBorderColor ToVkBorderColor(const f32 color[4]) noexcept {
  const bool opaque = color[3] >= 0.5f;
  const bool white = color[0] >= 0.5f && color[1] >= 0.5f && color[2] >= 0.5f;
  if (!opaque) {
    return VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
  }
  return white ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE : VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
}
} /* namespace */

VulkanObject::~VulkanObject() {
  const auto device = owner.device;
  bool has_desc = false;
  for (u32 slot : descriptor)
    has_desc = has_desc || (slot != InvalidIndex);
  if (has_desc) {
    std::scoped_lock lock(owner.descriptor_mutex);
    for (size_t i = 0; i < TableCount; ++i)
      if (descriptor[i] != InvalidIndex)
        owner.free_slots[i].push_back(descriptor[i]);
  }
  if (pipeline)
    vkDestroyPipeline(device, pipeline, nullptr);
  if (shader)
    vkDestroyShaderModule(device, shader, nullptr);
  if (sampler)
    vkDestroySampler(device, sampler, nullptr);
  if (!borrowed_image) {
    for (const auto &[_, slice_view] : slice_views)
      vkDestroyImageView(device, slice_view, nullptr);
    if (attachment && attachment != view)
      vkDestroyImageView(device, attachment, nullptr);
    if (storage_view)
      vkDestroyImageView(device, storage_view, nullptr);
    if (view)
      vkDestroyImageView(device, view, nullptr);
    if (image) {
      if (placed)
        vkDestroyImage(device, image, nullptr);
      else
        vmaDestroyImage(owner.allocator, image, allocation);
    }
  }
  if (buffer) {
    if (placed)
      vkDestroyBuffer(device, buffer, nullptr);
    else
      vmaDestroyBuffer(owner.allocator, buffer, allocation);
  }
  if (!image && !buffer && allocation)
    vmaFreeMemory(owner.allocator, allocation);
  if (swapchain && !drained_for_destroy && !owner.device_lost.load(std::memory_order_relaxed)) {
    u64 max_timeline = 0;
    for (u32 i = 0; i < kAcquireRingSize; ++i)
      max_timeline = std::max(max_timeline, acquire_consumed[i]);
    for (const u64 submitted : present_ready_submitted)
      max_timeline = std::max(max_timeline, submitted);
    if (max_timeline)
      (void)owner.Wait(QueueType::Graphics, max_timeline, WholeSize);
    if (owner.Queue(QueueType::Graphics).queue != VK_NULL_HANDLE)
      (void)vkQueueWaitIdle(owner.Queue(QueueType::Graphics).queue);
  }
  recycled_wrappers.clear();
  for (const auto &backbuffer : images) {
    if (backbuffer.view)
      vkDestroyImageView(device, backbuffer.view, nullptr);
    if (backbuffer.ready)
      vkDestroySemaphore(device, backbuffer.ready, nullptr);
    if (backbuffer.present_done)
      vkDestroyFence(device, backbuffer.present_done, nullptr);
  }
  for (u32 i = 0; i < kAcquireRingSize; ++i) {
    if (acquire[i])
      vkDestroySemaphore(device, acquire[i], nullptr);
  }
  for (const auto semaphore : present_ready) {
    if (semaphore)
      vkDestroySemaphore(device, semaphore, nullptr);
  }
  if (swapchain)
    vkDestroySwapchainKHR(device, swapchain, nullptr);
}

VkBufferCreateInfo VulkanBackend::BufferInfo(const BufferDesc &desc) const {
  VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  info.size = desc.size;
  info.usage = BufferFlags(desc.usage);
  /* Multiple families may access these resources without explicit transfers. */
  if (families.size() > 1) {
    info.sharingMode = VK_SHARING_MODE_CONCURRENT;
    info.queueFamilyIndexCount = static_cast<u32>(families.size());
    info.pQueueFamilyIndices = families.data();
  }
  return info;
}
VkImageCreateInfo VulkanBackend::ImageInfo(const TextureDesc &desc, bool alias) const {
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  info.flags = 0u;
  if (alias) {
    info.flags |= VK_IMAGE_CREATE_ALIAS_BIT;
  }
  if (desc.cube) {
    info.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
  }
  info.imageType = desc.depth > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
  info.format = ToVkFormat(desc.format);
  info.extent = {desc.width, desc.height, desc.depth};
  info.mipLevels = desc.mip_levels;
  info.arrayLayers = desc.array_layers;
  info.samples = static_cast<VkSampleCountFlagBits>(desc.samples);
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = ImageFlags(desc.usage);
  /* Preserve VK_SHARING_MODE_EXCLUSIVE on render targets, depth-stencil, and
   * storage images so hardware compression (e.g. AMD DCC/HTILE) stays enabled.
   * Only sampled images with transfer usage opt into concurrent sharing across
   * distinct queue families. */
  const bool is_attachment_or_storage = Has(desc.usage, TextureUsage::ColorAttachment) ||
                                        Has(desc.usage, TextureUsage::DepthStencilAttachment) ||
                                        Has(desc.usage, TextureUsage::Storage);
  const bool needs_cross_queue_sampling = Has(desc.usage, TextureUsage::Sampled) &&
                                          (Has(desc.usage, TextureUsage::TransferDestination) ||
                                           Has(desc.usage, TextureUsage::TransferSource));
  if (families.size() > 1 && !is_attachment_or_storage && needs_cross_queue_sampling) {
    info.sharingMode = VK_SHARING_MODE_CONCURRENT;
    info.queueFamilyIndexCount = static_cast<u32>(families.size());
    info.pQueueFamilyIndices = families.data();
  } else {
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  }
  return info;
}
VoidResult VulkanBackend::CheckImage(const TextureDesc &desc, bool alias) const {
  const auto info = ImageInfo(desc, alias);
  if (info.format == VK_FORMAT_UNDEFINED)
    return Invalid("Unsupported Vulkan image format");
  if (desc.depth > 1 && (Has(desc.usage, TextureUsage::ColorAttachment) ||
                         Has(desc.usage, TextureUsage::DepthStencilAttachment)))
    return Invalid("3D textures cannot be used as rendering attachments");
  VkImageFormatProperties limits{};
  const auto result = vkGetPhysicalDeviceImageFormatProperties(
      physical, info.format, info.imageType, info.tiling, info.usage, info.flags, &limits);
  if (result != VK_SUCCESS)
    return VkError(result, "Query Vulkan image format");
  if (desc.width > limits.maxExtent.width || desc.height > limits.maxExtent.height ||
      desc.depth > limits.maxExtent.depth || desc.mip_levels > limits.maxMipLevels ||
      desc.array_layers > limits.maxArrayLayers || !(limits.sampleCounts & desc.samples))
    return Invalid("Image dimensions or samples exceed Vulkan format limits");
  return {};
}
Result<MemoryRequirements> VulkanBackend::Requirements(const BufferDesc &desc) {
  const auto info = BufferInfo(desc);
  const VkDeviceBufferMemoryRequirements query{VK_STRUCTURE_TYPE_DEVICE_BUFFER_MEMORY_REQUIREMENTS,
                                               nullptr, &info};
  VkMemoryDedicatedRequirements dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
  VkMemoryRequirements2 requirements{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dedicated};
  vkGetDeviceBufferMemoryRequirements(device, &query, &requirements);
  return RequirementsOf(requirements, dedicated, MemoryClass::Buffer, HeapKindOf(desc.memory));
}
Result<MemoryRequirements> VulkanBackend::Requirements(const TextureDesc &desc) {
  if (auto supported = CheckImage(desc, true); !supported)
    return std::unexpected(supported.error());
  const auto info = ImageInfo(desc, true);
  const VkDeviceImageMemoryRequirements query{VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS,
                                              nullptr, &info, VK_IMAGE_ASPECT_NONE};
  VkMemoryDedicatedRequirements dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
  VkMemoryRequirements2 requirements{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dedicated};
  vkGetDeviceImageMemoryRequirements(device, &query, &requirements);
  return RequirementsOf(requirements, dedicated, MemoryClass::OptimalImage, HeapKindOf(desc.usage));
}
Result<std::unique_ptr<NativeObject>>
VulkanBackend::CreateObject(const CreateInfo &info, std::span<NativeObject *const> dependencies,
                            u64 offset) {
  auto object = std::make_unique<VulkanObject>(*this);
  auto result = std::visit(
      [&](const auto &desc) -> VoidResult {
        using T = std::decay_t<decltype(desc)>;
        if constexpr (std::is_same_v<T, BufferDesc> || std::is_same_v<T, TextureDesc>)
          return Create(*object, desc, dependencies, offset);
        else if constexpr (std::is_same_v<T, GraphicsPipelineDesc> ||
                           std::is_same_v<T, ComputePipelineDesc>)
          return Create(*object, desc, dependencies);
        else if constexpr (std::is_same_v<T, TextureViewDesc>)
          return Create(*object, desc, dependencies);
        else if constexpr (std::is_same_v<T, SwapchainDesc>)
          return Create(*object, desc,
                        dependencies.empty() ? nullptr
                                             : static_cast<VulkanObject *>(dependencies[0]));
        else
          return Create(*object, desc);
      },
      info);
  if (!result)
    return std::unexpected(result.error());
  return object;
}
VoidResult VulkanBackend::Create(VulkanObject &object, const BufferDesc &desc,
                                 std::span<NativeObject *const> dependencies, u64 offset) {
  if ((Has(desc.usage, BufferUsage::Uniform) &&
       desc.size > properties.limits.maxUniformBufferRange) ||
      (Has(desc.usage, BufferUsage::Storage) &&
       desc.size > properties.limits.maxStorageBufferRange))
    return Invalid("Buffer descriptor range exceeds device limits");
  const auto info = BufferInfo(desc);
  if (dependencies.empty()) {
    VmaAllocationCreateInfo alloc{};
    if (desc.memory == MemoryAccess::Device) {
      alloc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    } else if (desc.memory == MemoryAccess::Upload) {
      /* Enable ReBAR DEVICE_LOCAL | HOST_VISIBLE placement when available while
       * preserving guaranteed host mapping on non-ReBAR GPUs. */
      alloc.usage = VMA_MEMORY_USAGE_AUTO;
      alloc.flags =
          VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
      alloc.requiredFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    } else {
      alloc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
      alloc.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
    }
    VmaAllocationInfo mapped{};
    if (auto result =
            vmaCreateBuffer(allocator, &info, &alloc, &object.buffer, &object.allocation, &mapped);
        result != VK_SUCCESS)
      return VkError(result, "Allocate Vulkan buffer");
    if (mapped.pMappedData && desc.memory != MemoryAccess::Device)
      object.mapped = {static_cast<std::byte *>(mapped.pMappedData),
                       static_cast<size_t>(desc.size)};
  } else {
    object.placed = true;
    auto heap = static_cast<VulkanObject *>(dependencies[0])->allocation;
    if (auto result = vmaCreateAliasingBuffer2(allocator, heap, offset, &info, &object.buffer);
        result != VK_SUCCESS)
      return VkError(result, "Bind placed Vulkan buffer");
  }
  if (!desc.debug_name.empty()) {
    SetDebugObjectName(VK_OBJECT_TYPE_BUFFER, VkHandleToU64(object.buffer), desc.debug_name);
  }
  if (Has(desc.usage, BufferUsage::DeviceAddress)) {
    const VkBufferDeviceAddressInfo address_info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
                                                 nullptr, object.buffer};
    object.address = vkGetBufferDeviceAddress(device, &address_info);
    if (!object.address)
      return Failure("Vulkan buffer has no device address");
  }
  const VkDescriptorBufferInfo buffer{object.buffer, 0, desc.size};
  if (Has(desc.usage, BufferUsage::Uniform))
    if (auto result = BindDescriptor(object, DescriptorTable::UniformBuffer, nullptr, &buffer);
        !result)
      return result;
  if (Has(desc.usage, BufferUsage::Storage))
    return BindDescriptor(object, DescriptorTable::StorageBuffer, nullptr, &buffer);
  return {};
}
VoidResult VulkanBackend::CreateViews(VulkanObject &object) {
  const auto &desc = object.texture;
  VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  info.image = object.image;
  const auto base_type = desc.depth > 1          ? VK_IMAGE_VIEW_TYPE_3D
                         : desc.array_layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                                 : VK_IMAGE_VIEW_TYPE_2D;
  info.viewType = base_type;
  info.format = ToVkFormat(desc.format);
  info.subresourceRange = {Aspect(Aspects(desc.format)), 0, desc.mip_levels, 0, desc.array_layers};
  const bool sampled = Has(desc.usage, TextureUsage::Sampled);
  const bool storage = Has(desc.usage, TextureUsage::Storage);
  const bool attachment = Has(desc.usage, TextureUsage::ColorAttachment) ||
                          Has(desc.usage, TextureUsage::DepthStencilAttachment);
  if (sampled) {
    if (desc.cube) {
      info.viewType =
          desc.array_layers > 6 ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY : VK_IMAGE_VIEW_TYPE_CUBE;
    }
    if (IsDepthFormat(desc.format))
      info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    if (auto result = vkCreateImageView(device, &info, nullptr, &object.view); result != VK_SUCCESS)
      return VkError(result, "Create sampled Vulkan image view");
    const VkDescriptorImageInfo descriptor{VK_NULL_HANDLE, object.view,
                                           VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL};
    if (auto result = BindDescriptor(object, DescriptorTable::SampledImage, &descriptor, nullptr);
        !result)
      return result;
    info.viewType = base_type;
  }
  if (storage) {
    if (IsDepthFormat(desc.format))
      info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    info.subresourceRange.levelCount = 1;
    if (auto result = vkCreateImageView(device, &info, nullptr, &object.storage_view);
        result != VK_SUCCESS)
      return VkError(result, "Create storage Vulkan image view");
    const VkDescriptorImageInfo descriptor{VK_NULL_HANDLE, object.storage_view,
                                           VK_IMAGE_LAYOUT_GENERAL};
    if (auto result = BindDescriptor(object, DescriptorTable::StorageImage, &descriptor, nullptr);
        !result)
      return result;
  }
  if (attachment) {
    info.subresourceRange.aspectMask = Aspect(Aspects(desc.format));
    info.subresourceRange.levelCount = 1;
    if (auto result = vkCreateImageView(device, &info, nullptr, &object.attachment);
        result != VK_SUCCESS)
      return VkError(result, "Create Vulkan attachment view");
  }
  return {};
}
Result<VkImageView> VulkanBackend::AttachmentView(VulkanObject &object, u32 mip, u32 layer,
                                                  u32 layers) {
  if (mip == 0 && layer == 0 && layers == object.texture.array_layers)
    return object.attachment;
  const u64 key = (u64(mip) << 32) | (u64(layer) << 16) | u64(layers);
  std::scoped_lock lock(slice_views_mutex);
  if (auto it = object.slice_views.find(key); it != object.slice_views.end())
    return it->second;
  VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  info.image = object.image;
  info.viewType = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
  info.format = ToVkFormat(object.texture.format);
  info.subresourceRange = {Aspect(Aspects(object.texture.format)), mip, 1, layer, layers};
  VkImageView view = VK_NULL_HANDLE;
  if (auto result = vkCreateImageView(device, &info, nullptr, &view); result != VK_SUCCESS)
    return VkError(result, "Create Vulkan attachment slice view");
  object.slice_views.emplace(key, view);
  return view;
}
VoidResult VulkanBackend::Create(VulkanObject &object, const TextureDesc &desc,
                                 std::span<NativeObject *const> dependencies, u64 offset) {
  object.placed = !dependencies.empty();
  if (auto supported = CheckImage(desc, object.placed); !supported)
    return supported;
  const auto info = ImageInfo(desc, object.placed);
  if (object.placed) {
    auto heap = static_cast<VulkanObject *>(dependencies[0])->allocation;
    if (auto result = vmaCreateAliasingImage2(allocator, heap, offset, &info, &object.image);
        result != VK_SUCCESS)
      return VkError(result, "Bind placed Vulkan image");
  } else {
    VmaAllocationCreateInfo alloc{};
    alloc.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (auto result =
            vmaCreateImage(allocator, &info, &alloc, &object.image, &object.allocation, nullptr);
        result != VK_SUCCESS)
      return VkError(result, "Allocate Vulkan image");
  }
  if (!desc.debug_name.empty()) {
    SetDebugObjectName(VK_OBJECT_TYPE_IMAGE, VkHandleToU64(object.image), desc.debug_name);
  }
  object.exclusive_sharing = (info.sharingMode == VK_SHARING_MODE_EXCLUSIVE);
  object.queue_family.store(VK_QUEUE_FAMILY_IGNORED, std::memory_order_relaxed);
  object.texture = desc;
  return CreateViews(object);
}
VoidResult VulkanBackend::Create(VulkanObject &object, const TextureViewDesc &desc,
                                 std::span<NativeObject *const> dependencies) {
  const auto &source = static_cast<VulkanObject &>(*dependencies[0]);
  VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  info.image = source.image;
  info.viewType = source.texture.depth > 1 ? VK_IMAGE_VIEW_TYPE_3D
                  : desc.cube              ? VK_IMAGE_VIEW_TYPE_CUBE
                  : desc.layer_count > 1   ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                           : VK_IMAGE_VIEW_TYPE_2D;
  info.format = ToVkFormat(source.texture.format);
  info.subresourceRange = {Aspect(desc.aspect), desc.first_mip, desc.mip_count, desc.first_layer,
                           desc.layer_count};
  const auto make = [&](VkImageView &view, DescriptorTable table,
                        VkImageLayout layout) -> VoidResult {
    if (auto result = vkCreateImageView(device, &info, nullptr, &view); result != VK_SUCCESS)
      return VkError(result, "Create Vulkan texture view");
    if (!desc.debug_name.empty())
      SetDebugObjectName(VK_OBJECT_TYPE_IMAGE_VIEW, VkHandleToU64(view), desc.debug_name);
    const VkDescriptorImageInfo descriptor{VK_NULL_HANDLE, view, layout};
    return BindDescriptor(object, table, &descriptor, nullptr);
  };
  if (desc.sampled)
    if (auto result =
            make(object.view, DescriptorTable::SampledImage, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL);
        !result)
      return result;
  if (desc.storage)
    return make(object.storage_view, DescriptorTable::StorageImage, VK_IMAGE_LAYOUT_GENERAL);
  return {};
}
VoidResult VulkanBackend::Create(VulkanObject &object, const TransientHeapDesc &desc) {
  VkMemoryRequirements requirements{desc.size, desc.alignment,
                                    desc.memory_types ? desc.memory_types : ~0u};
  VmaAllocationCreateInfo alloc{};
  alloc.flags = VMA_ALLOCATION_CREATE_CAN_ALIAS_BIT | VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
  alloc.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
  VmaAllocationInfo info{};
  if (auto result = vmaAllocateMemory(allocator, &requirements, &alloc, &object.allocation, &info);
      result != VK_SUCCESS)
    return VkError(result, "Allocate physical transient heap");
  object.memory_type = info.memoryType;
  object.heap_kind = desc.heap_kind;
  return {};
}
VoidResult VulkanBackend::Create(VulkanObject &object, const SamplerDesc &desc) {
  VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  info.magFilter = info.minFilter = ToVkFilter(desc.filter);
  info.mipmapMode = ToVkMipmapMode(desc.filter);
  if (!mirror_clamp && (desc.address_u == TextureAddressMode::MIRROR_ONCE ||
                        desc.address_v == TextureAddressMode::MIRROR_ONCE ||
                        desc.address_w == TextureAddressMode::MIRROR_ONCE))
    return Invalid("Mirror clamp addressing unsupported");
  info.addressModeU = ToVkAddressMode(desc.address_u);
  info.addressModeV = ToVkAddressMode(desc.address_v);
  info.addressModeW = ToVkAddressMode(desc.address_w);
  info.mipLodBias = desc.mip_lod_bias;
  info.minLod = desc.min_lod;
  info.maxLod = desc.max_lod;
  info.maxAnisotropy = static_cast<float>(desc.max_anisotropy);
  info.anisotropyEnable =
      desc.filter == FilterMode::ANISOTROPIC || desc.filter == FilterMode::COMPARISON_ANISOTROPIC;
  info.compareEnable = desc.filter == FilterMode::COMPARISON_BILINEAR ||
                       desc.filter == FilterMode::COMPARISON_TRILINEAR ||
                       desc.filter == FilterMode::COMPARISON_ANISOTROPIC;
  if (info.anisotropyEnable &&
      (!anisotropy || info.maxAnisotropy > properties.limits.maxSamplerAnisotropy ||
       info.maxAnisotropy < 1))
    return Invalid("Sampler anisotropy exceeds Vulkan support");
  if (std::abs(info.mipLodBias) > properties.limits.maxSamplerLodBias || info.minLod > info.maxLod)
    return Invalid("Invalid sampler LOD range");
  info.compareOp = ToVkCompareOp(desc.comparison);
  info.borderColor = ToVkBorderColor(desc.border_color);
  if (auto result = vkCreateSampler(device, &info, nullptr, &object.sampler); result != VK_SUCCESS)
    return VkError(result, "Create Vulkan sampler");
  if (desc.debug_name != nullptr && desc.debug_name[0] != '\0') {
    SetDebugObjectName(VK_OBJECT_TYPE_SAMPLER, VkHandleToU64(object.sampler), desc.debug_name);
  }
  const VkDescriptorImageInfo descriptor{object.sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
  return BindDescriptor(object, DescriptorTable::Sampler, &descriptor, nullptr);
}
VoidResult VulkanBackend::Create(VulkanObject &object, const ShaderDesc &desc) {
  if (desc.format != ShaderBinaryFormat::Spirv)
    return Invalid("Vulkan backend requires SPIR-V shader bytecode");
  const auto bytes = desc.bytecode;
  if (bytes.size() < 5u * sizeof(u32) || (bytes.size() % sizeof(u32)) != 0u)
    return Invalid("Invalid SPIR-V shader bytecode size");
  u32 magic = 0u;
  std::memcpy(&magic, bytes.data(), sizeof(u32));
  if (magic != 0x07230203u)
    return Invalid("Invalid SPIR-V shader magic number");
  std::vector<u32> aligned_words;
  const u32 *code_ptr = nullptr;
  if (reinterpret_cast<std::uintptr_t>(bytes.data()) % alignof(u32) == 0u) {
    code_ptr = reinterpret_cast<const u32 *>(bytes.data());
  } else {
    aligned_words.resize(bytes.size() / sizeof(u32));
    std::memcpy(aligned_words.data(), bytes.data(), bytes.size());
    code_ptr = aligned_words.data();
  }
  const VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0,
                                      bytes.size(), code_ptr};
  if (auto result = vkCreateShaderModule(device, &info, nullptr, &object.shader);
      result != VK_SUCCESS)
    return VkError(result, "Create Vulkan shader");
  if (!desc.debug_name.empty()) {
    SetDebugObjectName(VK_OBJECT_TYPE_SHADER_MODULE, VkHandleToU64(object.shader), desc.debug_name);
  }
  return {};
}
VoidResult VulkanBackend::SyncMapped(NativeObject &object, u64 offset, u64 size, bool flush) {
  const auto allocation = static_cast<VulkanObject &>(object).allocation;
  return VkStatus(flush ? vmaFlushAllocation(allocator, allocation, offset, size)
                        : vmaInvalidateAllocation(allocator, allocation, offset, size),
                  "Synchronize Vulkan mapped buffer");
}
} /* namespace mosaic::rhi::detail */
