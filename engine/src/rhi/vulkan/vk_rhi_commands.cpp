#include "vk_rhi.hpp"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>

namespace mosaic::rhi::detail {

VkPipelineStageFlags2 Stages(PipelineStage flags) {
  VkPipelineStageFlags2 result = 0;
  if (Has(flags, PipelineStage::Indirect))
    result |= VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT;
  if (Has(flags, PipelineStage::VertexInput))
    result |= VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT;
  if (Has(flags, PipelineStage::VertexShader))
    result |= VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
  if (Has(flags, PipelineStage::TessellationControl))
    result |= VK_PIPELINE_STAGE_2_TESSELLATION_CONTROL_SHADER_BIT;
  if (Has(flags, PipelineStage::TessellationEvaluation))
    result |= VK_PIPELINE_STAGE_2_TESSELLATION_EVALUATION_SHADER_BIT;
  if (Has(flags, PipelineStage::FragmentShader))
    result |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
  if (Has(flags, PipelineStage::DepthStencil))
    result |=
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
  if (Has(flags, PipelineStage::ColorOutput))
    result |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
  if (Has(flags, PipelineStage::Compute))
    result |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
  if (Has(flags, PipelineStage::Transfer))
    result |= VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
  if (Has(flags, PipelineStage::Host))
    result |= VK_PIPELINE_STAGE_2_HOST_BIT;
  if (Has(flags, PipelineStage::AllGraphics))
    result |= VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
  if (Has(flags, PipelineStage::AllCommands))
    result |= VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  return result;
}
VkAccessFlags2 Access(AccessFlags flags) {
  VkAccessFlags2 result = 0;
  if (Has(flags, AccessFlags::IndirectRead))
    result |= VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT;
  if (Has(flags, AccessFlags::IndexRead))
    result |= VK_ACCESS_2_INDEX_READ_BIT;
  if (Has(flags, AccessFlags::VertexRead))
    result |= VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT;
  if (Has(flags, AccessFlags::UniformRead))
    result |= VK_ACCESS_2_UNIFORM_READ_BIT;
  if (Has(flags, AccessFlags::ShaderRead))
    result |= VK_ACCESS_2_SHADER_READ_BIT;
  if (Has(flags, AccessFlags::ShaderWrite))
    result |= VK_ACCESS_2_SHADER_WRITE_BIT;
  if (Has(flags, AccessFlags::ColorRead))
    result |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
  if (Has(flags, AccessFlags::ColorWrite))
    result |= VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
  if (Has(flags, AccessFlags::DepthStencilRead))
    result |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
  if (Has(flags, AccessFlags::DepthStencilWrite))
    result |= VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  if (Has(flags, AccessFlags::TransferRead))
    result |= VK_ACCESS_2_TRANSFER_READ_BIT;
  if (Has(flags, AccessFlags::TransferWrite))
    result |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
  if (Has(flags, AccessFlags::HostRead))
    result |= VK_ACCESS_2_HOST_READ_BIT;
  if (Has(flags, AccessFlags::HostWrite))
    result |= VK_ACCESS_2_HOST_WRITE_BIT;
  if (Has(flags, AccessFlags::MemoryRead))
    result |= VK_ACCESS_2_MEMORY_READ_BIT;
  if (Has(flags, AccessFlags::MemoryWrite))
    result |= VK_ACCESS_2_MEMORY_WRITE_BIT;
  return result;
}
VkImageLayout Layout(ImageLayout layout) {
  switch (layout) {
  case ImageLayout::Undefined:
    return VK_IMAGE_LAYOUT_UNDEFINED;
  case ImageLayout::General:
    return VK_IMAGE_LAYOUT_GENERAL;
  case ImageLayout::ShaderReadOnly:
    return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  case ImageLayout::ColorAttachment:
    return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  case ImageLayout::DepthStencilAttachment:
    return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  case ImageLayout::DepthStencilReadOnly:
    return VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
  case ImageLayout::TransferSource:
    return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  case ImageLayout::TransferDestination:
    return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  case ImageLayout::Present:
    return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  }
  return VK_IMAGE_LAYOUT_UNDEFINED;
}
VkImageAspectFlags Aspect(ImageAspect aspect) {
  VkImageAspectFlags flags = 0;
  if (Has(aspect, ImageAspect::Color))
    flags |= VK_IMAGE_ASPECT_COLOR_BIT;
  if (Has(aspect, ImageAspect::Depth))
    flags |= VK_IMAGE_ASPECT_DEPTH_BIT;
  if (Has(aspect, ImageAspect::Stencil))
    flags |= VK_IMAGE_ASPECT_STENCIL_BIT;
  return flags;
}

namespace {
VkImageSubresourceLayers Layers(const TextureRegion &region) {
  return {Aspect(region.aspect), region.mip, region.layer, 1};
}
VkOffset3D Offset(const TextureRegion &region) {
  return {static_cast<i32>(region.x), static_cast<i32>(region.y), static_cast<i32>(region.z)};
}
VkExtent3D Extent(const TextureRegion &region) {
  return {region.width, region.height, region.depth};
}
VkAttachmentLoadOp LoadOpOf(LoadOp load) {
  switch (load) {
  case LoadOp::LOAD:
    return VK_ATTACHMENT_LOAD_OP_LOAD;
  case LoadOp::CLEAR:
    return VK_ATTACHMENT_LOAD_OP_CLEAR;
  default:
    return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  }
}
VkAttachmentStoreOp StoreOpOf(StoreOp store) {
  return store == StoreOp::STORE ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
}
VkRenderingAttachmentInfo Attachment(const RenderingAttachment &attachment, VkImageView view,
                                     VkImageView resolve_view, bool depth, bool integer_color) {
  VkRenderingAttachmentInfo info{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
  info.imageView = view;
  info.imageLayout = Layout(attachment.layout);
  if (resolve_view != VK_NULL_HANDLE) {
    info.resolveMode =
        (depth || integer_color) ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_AVERAGE_BIT;
    if (attachment.depth_resolve == DepthResolveMode::Min)
      info.resolveMode = VK_RESOLVE_MODE_MIN_BIT;
    else if (attachment.depth_resolve == DepthResolveMode::Max)
      info.resolveMode = VK_RESOLVE_MODE_MAX_BIT;
    info.resolveImageView = resolve_view;
    info.resolveImageLayout = Layout(attachment.resolve_layout);
  }
  info.loadOp = LoadOpOf(attachment.load);
  info.storeOp = StoreOpOf(attachment.store);
  if (depth)
    info.clearValue.depthStencil = {attachment.clear_depth, attachment.clear_stencil};
  else
    std::ranges::copy(attachment.clear_color, info.clearValue.color.float32);
  return info;
}
void Barrier(VulkanBackend &backend, VkCommandBuffer command, u32 command_family,
             const Barriers &desc, std::span<NativeObject *const> objects) {
  std::array<VkMemoryBarrier2, 4> inline_memory;
  std::array<VkBufferMemoryBarrier2, 16> inline_buffers;
  std::array<VkImageMemoryBarrier2, 16> inline_images;
  std::vector<VkMemoryBarrier2> large_memory;
  std::vector<VkBufferMemoryBarrier2> large_buffers;
  std::vector<VkImageMemoryBarrier2> large_images;

  VkMemoryBarrier2 *memory_ptr = inline_memory.data();
  if (desc.memory.size() > inline_memory.size()) {
    large_memory.resize(desc.memory.size());
    memory_ptr = large_memory.data();
  }
  VkBufferMemoryBarrier2 *buffers_ptr = inline_buffers.data();
  if (desc.buffers.size() > inline_buffers.size()) {
    large_buffers.resize(desc.buffers.size());
    buffers_ptr = large_buffers.data();
  }
  VkImageMemoryBarrier2 *images_ptr = inline_images.data();
  if (desc.textures.size() > inline_images.size()) {
    large_images.resize(desc.textures.size());
    images_ptr = large_images.data();
  }

  for (size_t i = 0; i < desc.memory.size(); ++i) {
    const auto &barrier = desc.memory[i];
    memory_ptr[i] = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr,
                     Stages(barrier.before.stage),       Access(barrier.before.access),
                     Stages(barrier.after.stage),        Access(barrier.after.access)};
  }
  size_t index = 0;
  for (size_t i = 0; i < desc.buffers.size(); ++i) {
    const auto &barrier = desc.buffers[i];
    buffers_ptr[i] = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                      nullptr,
                      Stages(barrier.before.stage),
                      Access(barrier.before.access),
                      Stages(barrier.after.stage),
                      Access(barrier.after.access),
                      VK_QUEUE_FAMILY_IGNORED,
                      VK_QUEUE_FAMILY_IGNORED,
                      static_cast<VulkanObject *>(objects[index++])->buffer,
                      barrier.offset,
                      barrier.size};
  }
  for (size_t i = 0; i < desc.textures.size(); ++i) {
    const auto &barrier = desc.textures[i];
    auto *vk_obj = static_cast<VulkanObject *>(objects[index++]);
    u32 src_family = VK_QUEUE_FAMILY_IGNORED;
    u32 dst_family = VK_QUEUE_FAMILY_IGNORED;
    /* Only emit a Vulkan queue family ownership transfer when the caller
     * explicitly specifies both endpoints of a release/acquire pair on an
     * exclusive image across distinct queue families. Never mutate shared
     * image queue ownership state at record time. */
    if (vk_obj->exclusive_sharing && !vk_obj->borrowed_image && command_family != InvalidIndex &&
        barrier.src_queue.has_value() && barrier.dst_queue.has_value() &&
        ValidQueue(*barrier.src_queue) && ValidQueue(*barrier.dst_queue)) {
      const u32 requested_src = backend.Queue(*barrier.src_queue).family;
      const u32 requested_dst = backend.Queue(*barrier.dst_queue).family;
      if (requested_src != InvalidIndex && requested_dst != InvalidIndex &&
          requested_src != requested_dst &&
          (command_family == requested_src || command_family == requested_dst)) {
        src_family = requested_src;
        dst_family = requested_dst;
      }
    }
    images_ptr[i] = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                     nullptr,
                     Stages(barrier.before.stage),
                     Access(barrier.before.access),
                     Stages(barrier.after.stage),
                     Access(barrier.after.access),
                     Layout(barrier.old_layout),
                     Layout(barrier.new_layout),
                     src_family,
                     dst_family,
                     vk_obj->image,
                     {Aspect(barrier.range.aspects), barrier.range.first_mip,
                      barrier.range.mip_count, barrier.range.first_layer,
                      barrier.range.layer_count}};
  }
  const VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                              nullptr,
                              0,
                              static_cast<u32>(desc.memory.size()),
                              desc.memory.empty() ? nullptr : memory_ptr,
                              static_cast<u32>(desc.buffers.size()),
                              desc.buffers.empty() ? nullptr : buffers_ptr,
                              static_cast<u32>(desc.textures.size()),
                              desc.textures.empty() ? nullptr : images_ptr};
  vkCmdPipelineBarrier2(command, &info);
}
} /* namespace */

VulkanEncoder::~VulkanEncoder() {
  if (pool)
    owner->Recycle(*this);
}

namespace {
/* Fast command-cache slots, one bit each; a thread holds its slot until it exits, so
 * processes that churn worker threads keep reusing the per-thread caches. Threads
 * beyond the 64 live at once get kNoFastSlot and use the shared cache. */
constexpr u32 kNoFastSlot = 64u;
constinit std::atomic<u64> g_thread_slot_mask{0u};

class ThreadPoolSlot {
public:
  ThreadPoolSlot() noexcept {
    u64 mask = g_thread_slot_mask.load(std::memory_order_relaxed);
    while (mask != ~u64{0}) {
      const u32 bit = static_cast<u32>(std::countr_one(mask));
      if (g_thread_slot_mask.compare_exchange_weak(
              mask, mask | (u64{1} << bit), std::memory_order_acquire, std::memory_order_relaxed)) {
        index_ = bit;
        return;
      }
    }
  }
  ~ThreadPoolSlot() {
    if (index_ != kNoFastSlot)
      g_thread_slot_mask.fetch_and(~(u64{1} << index_), std::memory_order_release);
  }
  ThreadPoolSlot(const ThreadPoolSlot &) = delete;
  ThreadPoolSlot &operator=(const ThreadPoolSlot &) = delete;

  [[nodiscard]] u32 Index() const noexcept { return index_; }

private:
  u32 index_ = kNoFastSlot;
};

u32 CurrentThreadPoolSlot() noexcept {
  thread_local const ThreadPoolSlot slot;
  return slot.Index();
}
} /* namespace */

void VulkanBackend::Recycle(VulkanEncoder &encoder) noexcept {
  if (encoder.timestamp_slot != InvalidIndex) {
    std::scoped_lock ts_lock(timestamp_mutex_);
    auto &slot = timestamp_ring_[encoder.timestamp_slot];
    slot.in_use = false;
    slot.pair_count = 0;
    encoder.timestamp_slot = InvalidIndex;
    encoder.timestamp_open = false;
  }
  const auto i = QueueIndex(encoder.queue);
  if (encoder.command && encoder.owner_thread < kMaxFastThreads) {
    auto &cache = thread_command_caches_[encoder.owner_thread];
    std::scoped_lock lock(cache.mutex);
    if (cache.sizes[i] < kThreadCommandCacheSize) {
      cache.pools[i][cache.sizes[i]++] = {encoder.pool, encoder.command};
      return;
    }
  }
  std::scoped_lock lock(command_cache_mutex);
  if (encoder.command && command_cache_size[i] < CommandCacheSize) {
    command_cache[i][command_cache_size[i]++] = {encoder.pool, encoder.command};
  } else {
    vkDestroyCommandPool(device, encoder.pool, nullptr);
  }
}

std::vector<GpuPassTiming> VulkanBackend::GetLastGpuTimings() const {
  std::scoped_lock ts_lock(timestamp_mutex_);
  const u32 count = std::min(last_gpu_timings_count_, kMaxGpuPassTimings);
  return {last_gpu_timings_.begin(), last_gpu_timings_.begin() + count};
}

Result<std::unique_ptr<NativeEncoder>> VulkanBackend::Begin(QueueType queue) {
  auto encoder = std::make_unique<VulkanEncoder>();
  encoder->owner = this;
  encoder->queue = canonical[QueueIndex(queue)];
  static_assert(kMaxFastThreads == kNoFastSlot, "thread slot mask holds one bit per fast slot");
  encoder->owner_thread = CurrentThreadPoolSlot();
  const auto index = QueueIndex(encoder->queue);
  if (encoder->owner_thread < kMaxFastThreads) {
    auto &cache = thread_command_caches_[encoder->owner_thread];
    std::scoped_lock lock(cache.mutex);
    if (cache.sizes[index]) {
      const auto &cached = cache.pools[index][--cache.sizes[index]];
      encoder->pool = cached.pool;
      encoder->command = cached.command;
    }
  }
  if (!encoder->pool) {
    std::scoped_lock lock(command_cache_mutex);
    if (command_cache_size[index]) {
      const auto &cached = command_cache[index][--command_cache_size[index]];
      encoder->pool = cached.pool;
      encoder->command = cached.command;
    }
  }
  if (encoder->pool) {
    const auto reset = vkResetCommandPool(device, encoder->pool, 0);
    if (reset != VK_SUCCESS) {
      encoder->command = VK_NULL_HANDLE;
      return VkError(reset, "Reset Vulkan command pool");
    }
  } else {
    const VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                       VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, Queue(queue).family};
    if (auto result = vkCreateCommandPool(device, &pool, nullptr, &encoder->pool);
        result != VK_SUCCESS)
      return VkError(result, "Create Vulkan command pool");
    const VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                               nullptr, encoder->pool,
                                               VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    if (auto result = vkAllocateCommandBuffers(device, &allocate, &encoder->command);
        result != VK_SUCCESS)
      return VkError(result, "Allocate Vulkan command buffer");
  }
  const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                       VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
  if (auto result = vkBeginCommandBuffer(encoder->command, &begin); result != VK_SUCCESS) {
    encoder->command = VK_NULL_HANDLE;
    return VkError(result, "Begin Vulkan command buffer");
  }
  if (encoder->queue == QueueType::Graphics && timestamp_period_ns > 0.0 &&
      !device_lost.load(std::memory_order_relaxed)) {
    u64 completed_timeline = 0;
    const VkResult ts_qr = vkGetSemaphoreCounterValue(device, Queue(QueueType::Graphics).timeline,
                                                      &completed_timeline);
    if (ts_qr != VK_SUCCESS || completed_timeline == U64_MAX) {
      encoder->command = VK_NULL_HANDLE;
      if (ts_qr != VK_SUCCESS)
        return VkError(ts_qr, "Query Vulkan graphics timeline semaphore");
      device_lost.store(true, std::memory_order_relaxed);
      return std::unexpected(Error{ErrorCategory::DeviceLost,
                                   "Vulkan graphics timeline semaphore entered lost state"});
    }
    {
      std::scoped_lock ts_lock(timestamp_mutex_);
      /* Harvest the newest completed ring slot without stalling. */
      u32 newest_slot = InvalidIndex;
      u64 newest_timeline = 0;
      for (u32 i = 0; i < kTimestampRingSize; ++i) {
        auto &slot = timestamp_ring_[i];
        if (!slot.in_use && slot.has_pending_results &&
            completed_timeline >= slot.submitted_timeline) {
          if (newest_slot == InvalidIndex || slot.submitted_timeline > newest_timeline) {
            newest_slot = i;
            newest_timeline = slot.submitted_timeline;
          }
        }
      }
      if (newest_slot != InvalidIndex) {
        auto &slot = timestamp_ring_[newest_slot];
        if (slot.pair_count > 0u) {
          std::array<u64, kMaxGpuPassTimings * 2u> raw{};
          const u32 query_count = slot.pair_count * 2u;
          const VkResult qr =
              vkGetQueryPoolResults(device, slot.pool, 0u, query_count, query_count * sizeof(u64),
                                    raw.data(), sizeof(u64), VK_QUERY_RESULT_64_BIT);
          if (qr == VK_SUCCESS) {
            const u64 mask =
                (timestamp_valid_bits >= 64u) ? ~u64{0} : ((u64{1} << timestamp_valid_bits) - 1u);
            last_gpu_timings_count_ = slot.pair_count;
            for (u32 p = 0; p < slot.pair_count; ++p) {
              const u64 delta = (raw[p * 2u + 1u] - raw[p * 2u]) & mask;
              std::memcpy(last_gpu_timings_[p].name, slot.names[p],
                          sizeof(last_gpu_timings_[p].name));
              last_gpu_timings_[p].gpu_ms = static_cast<f64>(delta) * timestamp_period_ns * 1e-6;
              last_gpu_timings_[p].timeline = slot.submitted_timeline;
            }
          }
        }
        for (u32 i = 0; i < kTimestampRingSize; ++i) {
          auto &s = timestamp_ring_[i];
          if (!s.in_use && s.has_pending_results && completed_timeline >= s.submitted_timeline) {
            s.has_pending_results = false;
            s.pair_count = 0;
          }
        }
      }
      /* Acquire the next completed ring slot and reset outside any render
       * pass. */
      for (u32 offset = 0; offset < kTimestampRingSize; ++offset) {
        const u32 idx = (timestamp_cursor_ + offset) % kTimestampRingSize;
        auto &slot = timestamp_ring_[idx];
        if (slot.pool != VK_NULL_HANDLE && !slot.in_use && !slot.has_pending_results &&
            completed_timeline >= slot.submitted_timeline) {
          slot.in_use = true;
          slot.pair_count = 0;
          encoder->timestamp_slot = idx;
          encoder->timestamp_open = false;
          timestamp_cursor_ = (idx + 1u) % kTimestampRingSize;
          vkCmdResetQueryPool(encoder->command, slot.pool, 0u, kMaxGpuPassTimings * 2u);
          break;
        }
      }
    }
  }
  return encoder;
}
VoidResult VulkanBackend::Record(NativeEncoder &native, const Operation &operation,
                                 std::span<NativeObject *const> objects) {
  auto &encoder = static_cast<VulkanEncoder &>(native);
  const auto command = encoder.command;
  const auto object = [&](size_t i) -> VulkanObject & {
    return static_cast<VulkanObject &>(*objects[i]);
  };
  return std::visit(
      [&](const auto &op) -> VoidResult {
        using T = std::decay_t<decltype(op)>;
        if constexpr (std::is_same_v<T, RenderingDesc>) {
          std::array<VkRenderingAttachmentInfo, 8> colors{};
          size_t obj_idx = 0;
          const auto build_att = [&](const RenderingAttachment &att,
                                     bool depth) -> Result<VkRenderingAttachmentInfo> {
            const bool integer_color = IntegerFormat(object(obj_idx).texture.format);
            auto view = AttachmentView(object(obj_idx++), att.mip, att.layer, op.layers);
            if (!view)
              return std::unexpected(view.error());
            VkImageView rview = VK_NULL_HANDLE;
            if (att.resolve_texture) {
              auto rv =
                  AttachmentView(object(obj_idx++), att.resolve_mip, att.resolve_layer, op.layers);
              if (!rv)
                return std::unexpected(rv.error());
              rview = *rv;
            }
            return Attachment(att, *view, rview, depth, integer_color);
          };
          for (size_t i = 0; i < op.colors.size(); ++i) {
            auto att = build_att(op.colors[i], false);
            if (!att)
              return std::unexpected(att.error());
            colors[i] = *att;
          }
          VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
          rendering.renderArea.extent = {op.width, op.height};
          rendering.layerCount = op.layers;
          rendering.colorAttachmentCount = static_cast<u32>(op.colors.size());
          rendering.pColorAttachments = colors.data();
          VkRenderingAttachmentInfo depth{};
          VkRenderingAttachmentInfo stencil{};
          if (op.depth_stencil) {
            const auto &texture = object(obj_idx);
            auto att = build_att(*op.depth_stencil, true);
            if (!att)
              return std::unexpected(att.error());
            depth = *att;
            rendering.pDepthAttachment = &depth;
            if (Has(Aspects(texture.texture.format), ImageAspect::Stencil)) {
              const auto &source = *op.depth_stencil;
              if (source.depth_resolve != DepthResolveMode::SampleZero &&
                  !caps.independent_depth_stencil_resolve)
                return Invalid("Device cannot resolve depth and stencil with different modes");
              stencil = depth;
              if (source.stencil_load)
                stencil.loadOp = LoadOpOf(*source.stencil_load);
              if (source.stencil_store)
                stencil.storeOp = StoreOpOf(*source.stencil_store);
              if (stencil.resolveImageView)
                stencil.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
              rendering.pStencilAttachment = &stencil;
            }
          }
          vkCmdBeginRendering(command, &rendering);
        } else if constexpr (std::is_same_v<T, EndRenderingOp>)
          vkCmdEndRendering(command);
        else if constexpr (std::is_same_v<T, Barriers>)
          Barrier(*this, command, Queue(encoder.queue).family, op, objects);
        else if constexpr (std::is_same_v<T, BindPipelineOp>) {
          const auto point =
              op.compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
          vkCmdBindPipeline(command, point, object(0).pipeline);
          bool &bound_set = op.compute ? encoder.bound_compute_set : encoder.bound_graphics_set;
          if (!bound_set) {
            vkCmdBindDescriptorSets(command, point, layout, 0, 1, &descriptor_set, 0, nullptr);
            bound_set = true;
          }
        } else if constexpr (std::is_same_v<T, PushConstantsOp>) {
          VkShaderStageFlags push_stages = VK_SHADER_STAGE_VERTEX_BIT |
                                           VK_SHADER_STAGE_FRAGMENT_BIT |
                                           VK_SHADER_STAGE_COMPUTE_BIT;
          if (caps.tessellation_shader) {
            push_stages |= VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT |
                           VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
          }
          vkCmdPushConstants(command, layout, push_stages, op.offset,
                             static_cast<u32>(op.bytes.size()), op.bytes.data());
        } else if constexpr (std::is_same_v<T, VertexOp>) {
          if (op.slot >= properties.limits.maxVertexInputBindings)
            return Invalid("Invalid Vulkan vertex binding slot");
          vkCmdBindVertexBuffers(command, op.slot, 1, &object(0).buffer, &op.offset);
        } else if constexpr (std::is_same_v<T, IndexOp>) {
          vkCmdBindIndexBuffer(command, object(0).buffer, op.offset,
                               op.format == IndexFormat::UINT16 ? VK_INDEX_TYPE_UINT16
                                                                : VK_INDEX_TYPE_UINT32);
        } else if constexpr (std::is_same_v<T, Viewport>) {
          /* Vulkan 1.1+ negative viewport height aligns Y-up clip space with
           * DX12/Metal while preserving VK_FRONT_FACE_COUNTER_CLOCKWISE. */
          const bool flip_y = op.h > 0.0f;
          const VkViewport viewport{op.x,         flip_y ? (op.y + op.h) : op.y,
                                    op.w,         flip_y ? -op.h : op.h,
                                    op.min_depth, op.max_depth};
          vkCmdSetViewport(command, 0, 1, &viewport);
        } else if constexpr (std::is_same_v<T, Scissor>) {
          const VkRect2D scissor{{op.left, op.top},
                                 {op.right - u32(op.left), op.bottom - u32(op.top)}};
          vkCmdSetScissor(command, 0, 1, &scissor);
        } else if constexpr (std::is_same_v<T, DrawOp>) {
          vkCmdDraw(command, op.vertices, op.instances, op.first_vertex, op.first_instance);
        } else if constexpr (std::is_same_v<T, DrawIndexedOp>) {
          vkCmdDrawIndexed(command, op.indices, op.instances, op.first_index, op.vertex_offset,
                           op.first_instance);
        } else if constexpr (std::is_same_v<T, IndirectOp>) {
          if (op.count > properties.limits.maxDrawIndirectCount)
            return Invalid("Vulkan indirect draw limit exceeded");
          if (objects.size() == 1)
            vkCmdDrawIndexedIndirect(command, object(0).buffer, op.offset, op.count, op.stride);
          else
            vkCmdDrawIndexedIndirectCount(command, object(0).buffer, op.offset, object(1).buffer,
                                          op.count_offset, op.count, op.stride);
        } else if constexpr (std::is_same_v<T, DispatchOp>) {
          const auto &limits = properties.limits.maxComputeWorkGroupCount;
          if (op.x > limits[0] || op.y > limits[1] || op.z > limits[2])
            return Invalid("Vulkan dispatch exceeds device limits");
          vkCmdDispatch(command, op.x, op.y, op.z);
        } else if constexpr (std::is_same_v<T, DispatchIndirectOp>) {
          vkCmdDispatchIndirect(command, object(0).buffer, op.offset);
        } else if constexpr (std::is_same_v<T, BufferCopy>) {
          const VkBufferCopy copy{op.source_offset, op.destination_offset, op.size};
          vkCmdCopyBuffer(command, object(0).buffer, object(1).buffer, 1, &copy);
        } else if constexpr (std::is_same_v<T, FillBufferOp>) {
          /* WholeSize equals VK_WHOLE_SIZE, which stops at the last whole word. */
          vkCmdFillBuffer(command, object(0).buffer, op.offset, op.size, op.value);
        } else if constexpr (std::is_same_v<T, CopyTextureOp>) {
          const VkImageCopy copy{Layers(op.source), Offset(op.source), Layers(op.destination),
                                 Offset(op.destination), Extent(op.source)};
          vkCmdCopyImage(command, object(0).image, Layout(op.src), object(1).image, Layout(op.dst),
                         1, &copy);
        } else if constexpr (std::is_same_v<T, BlitTextureOp>) {
          const VkOffset3D s0 = Offset(op.source);
          const VkOffset3D s1{s0.x + static_cast<i32>(op.source.width),
                              s0.y + static_cast<i32>(op.source.height),
                              s0.z + static_cast<i32>(op.source.depth)};
          const VkOffset3D d0 = Offset(op.destination);
          const VkOffset3D d1{d0.x + static_cast<i32>(op.destination.width),
                              d0.y + static_cast<i32>(op.destination.height),
                              d0.z + static_cast<i32>(op.destination.depth)};
          const VkImageBlit blit{Layers(op.source), {s0, s1}, Layers(op.destination), {d0, d1}};
          vkCmdBlitImage(command, object(0).image, Layout(op.src), object(1).image, Layout(op.dst),
                         1, &blit,
                         op.filter == BlitFilter::Nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
        } else if constexpr (std::is_same_v<T, CopyBufferTextureOp>) {
          const auto &region = op.region.texture;
          const auto block = Footprint(object(1).texture.format, region.aspect);
          if (!block.bytes || !block.width || !block.height)
            return Invalid("Unsupported texture format or aspect for buffer-image copy");
          const u64 row = op.region.row_pitch ? op.region.row_pitch
                                              : Blocks(region.width, block.width) * block.bytes;
          if (!row)
            return Invalid("Invalid buffer-image copy row pitch");
          const VkBufferImageCopy copy{
              op.region.buffer_offset,
              static_cast<u32>(op.region.row_pitch / block.bytes * block.width),
              static_cast<u32>(op.region.slice_pitch / row * block.height),
              Layers(region),
              Offset(region),
              Extent(region)};
          if (op.to_texture)
            vkCmdCopyBufferToImage(command, object(0).buffer, object(1).image, Layout(op.layout), 1,
                                   &copy);
          else
            vkCmdCopyImageToBuffer(command, object(1).image, Layout(op.layout), object(0).buffer, 1,
                                   &copy);
        } else if constexpr (std::is_same_v<T, BeginLabelOp>) {
          if (begin_debug_label) {
            char label_buf[256];
            const size_t copy_len = std::min(op.name.size(), sizeof(label_buf) - 1u);
            std::memcpy(label_buf, op.name.data(), copy_len);
            label_buf[copy_len] = '\0';
            VkDebugUtilsLabelEXT info{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT};
            info.pLabelName = label_buf;
            std::ranges::copy(op.color, info.color);
            begin_debug_label(command, &info);
          }
        } else if constexpr (std::is_same_v<T, EndLabelOp>) {
          if (end_debug_label)
            end_debug_label(command);
        } else if constexpr (std::is_same_v<T, BeginTimestampOp>) {
          if (timestamp_period_ns > 0.0 && encoder.timestamp_slot != InvalidIndex &&
              !encoder.timestamp_open) {
            auto &slot = timestamp_ring_[encoder.timestamp_slot];
            if (slot.pool != VK_NULL_HANDLE && slot.pair_count < kMaxGpuPassTimings) {
              const u32 pair = slot.pair_count;
              const size_t copy_len = std::min(op.label.size(), sizeof(slot.names[pair]) - 1u);
              std::memcpy(slot.names[pair], op.label.data(), copy_len);
              slot.names[pair][copy_len] = '\0';
              vkCmdWriteTimestamp2(command, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, slot.pool,
                                   pair * 2u);
              encoder.timestamp_open = true;
            }
          }
        } else if constexpr (std::is_same_v<T, EndTimestampOp>) {
          if (timestamp_period_ns > 0.0 && encoder.timestamp_slot != InvalidIndex &&
              encoder.timestamp_open) {
            auto &slot = timestamp_ring_[encoder.timestamp_slot];
            if (slot.pool != VK_NULL_HANDLE && slot.pair_count < kMaxGpuPassTimings) {
              vkCmdWriteTimestamp2(command, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, slot.pool,
                                   slot.pair_count * 2u + 1u);
              ++slot.pair_count;
            }
            encoder.timestamp_open = false;
          }
        }
        return {};
      },
      operation);
}

VoidResult VulkanBackend::Submit(QueueType type, NativeEncoder *native, u64 value,
                                 std::span<const NativeWait> waits, NativeObject *wsi) {
  if (native) {
    NativeEncoder *single[1] = {native};
    return SubmitBatch(type, single, value, waits, wsi);
  }
  return SubmitBatch(type, {}, value, waits, wsi);
}

VoidResult VulkanBackend::SubmitBatch(QueueType type, std::span<NativeEncoder *const> encoders,
                                      u64 value, std::span<const NativeWait> waits,
                                      NativeObject *wsi) {
  auto &queue = Queue(type);
  auto *swapchain = static_cast<VulkanObject *>(wsi);
  if (swapchain && (swapchain->release_consumed || swapchain->active_image == InvalidIndex))
    return Invalid("No active Vulkan acquisition to submit");
  std::array<VkSemaphoreSubmitInfo, QueueCount + 1> wait_infos{};
  if (waits.size() + (swapchain ? 1u : 0u) > wait_infos.size())
    return Invalid("Vulkan submit wait count exceeds capacity");
  u32 count = 0;
  for (const auto &wait : waits)
    wait_infos[count++] = SemaphoreInfo(Queue(wait.queue).timeline, wait.value, Stages(wait.stage));
  std::array<VkSemaphoreSubmitInfo, 2> signals{SemaphoreInfo(queue.timeline, value), {}};
  if (swapchain) {
    wait_infos[count++] = SemaphoreInfo(swapchain->CurrentAcquire(), 0,
                                        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
                                            VK_PIPELINE_STAGE_2_TRANSFER_BIT);
    signals[1] = SemaphoreInfo(swapchain->CurrentPresentReady(), 0);
  }
  std::array<VkCommandBufferSubmitInfo, 16> inline_commands{};
  std::vector<VkCommandBufferSubmitInfo> large_commands;
  VkCommandBufferSubmitInfo *command_ptr = inline_commands.data();
  if (encoders.size() > inline_commands.size()) {
    large_commands.resize(encoders.size());
    command_ptr = large_commands.data();
  }
  u32 command_count = 0;
  for (NativeEncoder *native : encoders) {
    if (!native)
      continue;
    VkCommandBuffer cb = static_cast<VulkanEncoder *>(native)->command;
    if (auto result = vkEndCommandBuffer(cb); result != VK_SUCCESS)
      return VkError(result, "End Vulkan RHI command buffer");
    command_ptr[command_count++] =
        VkCommandBufferSubmitInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, cb, 0};
  }
  const VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                             nullptr,
                             0,
                             count,
                             wait_infos.data(),
                             command_count,
                             command_count ? command_ptr : nullptr,
                             swapchain ? 2u : 1u,
                             signals.data()};
  auto result = VkStatus(vkQueueSubmit2(queue.queue, 1, &submit, VK_NULL_HANDLE),
                         "Submit Vulkan RHI commands");
  if (result && swapchain) {
    swapchain->CurrentAcquireConsumed() = value;
    if (auto *submitted = swapchain->CurrentPresentReadySubmitted())
      *submitted = value;
  }
  if (result) {
    for (NativeEncoder *native : encoders) {
      if (!native)
        continue;
      auto *vk_enc = static_cast<VulkanEncoder *>(native);
      if (vk_enc->timestamp_slot != InvalidIndex) {
        std::scoped_lock ts_lock(timestamp_mutex_);
        auto &slot = timestamp_ring_[vk_enc->timestamp_slot];
        slot.submitted_timeline = value;
        slot.has_pending_results = (slot.pair_count > 0u);
        slot.in_use = false;
        vk_enc->timestamp_slot = InvalidIndex;
        vk_enc->timestamp_open = false;
      }
    }
  }
  return result;
}

VoidResult RecordSetStencilReference(NativeEncoder &native, u32 ref) {
  auto &encoder = static_cast<VulkanEncoder &>(native);
  vkCmdSetStencilReference(encoder.command, VK_STENCIL_FACE_FRONT_AND_BACK, ref);
  return {};
}

VoidResult RecordSetBlendConstants(NativeEncoder &native, const f32 rgba[4]) {
  auto &encoder = static_cast<VulkanEncoder &>(native);
  vkCmdSetBlendConstants(encoder.command, rgba);
  return {};
}
} /* namespace mosaic::rhi::detail */
