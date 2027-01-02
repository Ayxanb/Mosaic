#pragma once
#include <algorithm>
#include <deque>

#include <cstdint>
#include <filesystem>
#include <type_traits>
#include <unordered_map>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef NOGDI
#define NOGDI
#endif
#endif

#if defined(MOSAIC_VULKAN_USE_VOLK)
#include <volk.h>
#else
#include <vulkan/vulkan.h>
#endif

#if defined(_WIN32)
#undef OPAQUE
#undef TRANSPARENT
#undef ERROR
#undef NEAR
#undef FAR
#endif

#include <vk_mem_alloc.h>

#include "../rhi_copy.hpp"
#include "vk_timeline.hpp"
#include "vk_utils.hpp"

namespace mosaic::rhi::detail {
class VulkanBackend;
/* The surface of one window. Shared, because resizing hands it to the swapchain's next object. */
struct VulkanSurface {
  VulkanSurface(VkInstance owner, window::WindowHandle target) : instance(owner), window(target) {}
  VulkanSurface(const VulkanSurface &) = delete;
  VulkanSurface &operator=(const VulkanSurface &) = delete;
  ~VulkanSurface() {
    if (handle)
      vkDestroySurfaceKHR(instance, handle, nullptr);
  }
  const VkInstance instance;
  const window::WindowHandle window;
  VkSurfaceKHR handle = VK_NULL_HANDLE;
  bool lost = false; /* The next swapchain of the window needs a new surface. */
};
struct VulkanObject final : NativeObject {
  explicit VulkanObject(VulkanBackend &owner) : owner(owner) {}
  ~VulkanObject() override;
  VulkanBackend &owner;
  VmaAllocation allocation = VK_NULL_HANDLE;
  VkBuffer buffer = VK_NULL_HANDLE;
  VkImage image = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkImageView storage_view = VK_NULL_HANDLE;
  VkImageView attachment = VK_NULL_HANDLE;
  std::unordered_map<u64, VkImageView> slice_views;
  VkSampler sampler = VK_NULL_HANDLE;
  VkShaderModule shader = VK_NULL_HANDLE;
  VkPipeline pipeline = VK_NULL_HANDLE;
  TextureDesc texture;
  bool borrowed_image = false;
  bool placed = false;
  bool exclusive_sharing = true;
  std::atomic<u32> queue_family{VK_QUEUE_FAMILY_IGNORED};

  struct PresentImage {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkSemaphore ready = VK_NULL_HANDLE;
    VkFence present_done = VK_NULL_HANDLE;
    bool present_pending = false;
  };
  static constexpr u32 kAcquireRingSize = 3;
  std::shared_ptr<VulkanSurface> surface;
  VkSwapchainKHR swapchain = VK_NULL_HANDLE;
  CompositeAlpha composite_alpha = CompositeAlpha::Opaque;
  std::vector<PresentImage> images;
  bool uncertain_present = false;
  VkSemaphore acquire[kAcquireRingSize]{};
  u64 acquire_consumed[kAcquireRingSize]{};
  u32 acquire_cursor = 0;
  u32 active_acquire_idx = 0;
  /* Pooled present-ready semaphores used when VK_KHR_swapchain_maintenance1 is
   * unavailable, preventing binary semaphore reuse before prior presents finish. */
  std::vector<VkSemaphore> present_ready;
  std::vector<u64> present_ready_submitted;
  u32 active_present_ready_idx = 0;
  u32 active_image = InvalidIndex;
  bool needs_resize = false;
  bool retired_swapchain = false;
  bool drained_for_destroy = false;
  bool release_consumed = false;
  std::vector<std::unique_ptr<NativeObject>> recycled_wrappers;

  [[nodiscard]] VkSemaphore CurrentAcquire() const noexcept { return acquire[active_acquire_idx]; }
  [[nodiscard]] u64 &CurrentAcquireConsumed() noexcept {
    return acquire_consumed[active_acquire_idx];
  }
  [[nodiscard]] VkSemaphore CurrentPresentReady() const noexcept {
    return present_ready.empty() ? images[active_image].ready
                                 : present_ready[active_present_ready_idx];
  }
  [[nodiscard]] u64 *CurrentPresentReadySubmitted() noexcept {
    return present_ready_submitted.empty() ? nullptr
                                           : &present_ready_submitted[active_present_ready_idx];
  }
  /* The last graphics timeline value that signals or waits for one of the semaphores. */
  [[nodiscard]] u64 LastSemaphoreUse() const noexcept {
    u64 last = std::ranges::max(acquire_consumed);
    for (const u64 submitted : present_ready_submitted)
      last = std::max(last, submitted);
    return last;
  }
};
struct VulkanEncoder final : NativeEncoder {
  ~VulkanEncoder() override;
  VulkanBackend *owner = nullptr;
  QueueType queue = QueueType::Graphics;
  u32 owner_thread = InvalidIndex;
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer command = VK_NULL_HANDLE;
  u32 timestamp_slot = InvalidIndex;
  bool timestamp_open = false;
  bool bound_graphics_set = false;
  bool bound_compute_set = false;
};

struct VulkanQueue {
  u32 family = InvalidIndex;
  VkQueue queue = VK_NULL_HANDLE;
  VkSemaphore timeline = VK_NULL_HANDLE;
};

class VulkanBackend final : public Backend {
public:
  ~VulkanBackend() override;
  VoidResult Initialize(const DeviceDesc &);
  Result<MemoryRequirements> Requirements(const TextureDesc &) override;
  Result<std::unique_ptr<NativeObject>> CreateObject(const CreateInfo &,
                                                     std::span<NativeObject *const>, u64) override;
  VoidResult SyncMapped(NativeObject &, u64, u64, bool) override;
  Result<std::unique_ptr<NativeEncoder>> Begin(QueueType) override;
  VoidResult Record(NativeEncoder &, const Operation &, std::span<NativeObject *const>) override;
  VoidResult Submit(QueueType, std::span<NativeEncoder *const>, u64, std::span<const NativeWait>,
                    NativeObject *) override;
  Result<u64> Query(QueueType) override;
  Result<bool> Wait(QueueType, u64, u64) override;
  VoidResult Drain() override;
  Result<NativeAcquisition> Acquire(NativeObject &, u64) override;
  Result<SwapchainStatus> Present(NativeObject &, bool &released) override;
  VoidResult Release(NativeObject &) override;
  VoidResult RetireSwapchain(NativeObject &) override;
  void RecycleBorrowed(NativeObject &, std::unique_ptr<NativeObject>) override;
  [[nodiscard]] Format GetSwapchainFormat(const NativeObject &) const override;
  [[nodiscard]] CompositeAlpha GetSwapchainCompositeAlpha(const NativeObject &) const override;
  [[nodiscard]] std::vector<GpuPassTiming> GetLastGpuTimings() const override;
  [[nodiscard]] MemoryBudget QueryMemoryBudget() const override;
  VoidResult FlushPipelineCache() override;
  void OnDeviceLost() override;

  VoidResult Create(VulkanObject &, const TextureViewDesc &, std::span<NativeObject *const>);
  VoidResult Create(VulkanObject &, const BufferDesc &);
  VoidResult Create(VulkanObject &, const TextureDesc &, std::span<NativeObject *const>, u64);
  VoidResult Create(VulkanObject &, const SamplerDesc &);
  VoidResult Create(VulkanObject &, const ShaderDesc &);
  VoidResult Create(VulkanObject &, const GraphicsPipelineDesc &, std::span<NativeObject *const>);
  VoidResult Create(VulkanObject &, const ComputePipelineDesc &, std::span<NativeObject *const>);
  VoidResult Create(VulkanObject &, const TransientHeapDesc &);
  VoidResult Create(VulkanObject &, const SwapchainDesc &, VulkanObject *old);
  Result<std::shared_ptr<VulkanSurface>> CreateSurface(window::WindowHandle window) const;
  VoidResult BindDescriptor(VulkanObject &, DescriptorTable, const VkDescriptorImageInfo *,
                            const VkDescriptorBufferInfo *);
  VkBufferCreateInfo BufferInfo(const BufferDesc &) const;
  VkImageCreateInfo ImageInfo(const TextureDesc &, bool alias) const;
  VoidResult CheckImage(const TextureDesc &, bool alias) const;
  VoidResult CreateViews(VulkanObject &);
  Result<VkImageView> AttachmentView(VulkanObject &, u32 mip, u32 layer, u32 layers);
  VoidResult InitializeDescriptors(const VkPhysicalDeviceVulkan12Properties &);
  void SetDebugObjectName(VkObjectType type, u64 handle, std::string_view name) const noexcept;
  void Recycle(VulkanEncoder &) noexcept;
  void LoadPipelineCache(std::string_view app_name);
  void SavePipelineCache() const;
  VoidResult SavePipelineCacheImpl() const;
  /* `create(cache)` fills `object.pipeline`; `what` names the step in errors. */
  template <typename CreateFn>
  VoidResult CreatePipeline(VulkanObject &object, std::string_view what, std::string_view name,
                            CreateFn create);

  VulkanQueue &Queue(QueueType type) { return queues[QueueIndex(canonical[QueueIndex(type)])]; }
  VkInstance instance = VK_NULL_HANDLE;
  VkDebugUtilsMessengerEXT debug = VK_NULL_HANDLE;
  /* Of DeviceDesc::presentation_window; null for a headless device. */
  std::shared_ptr<VulkanSurface> surface;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  VkPhysicalDeviceProperties properties{};
  VkDevice device = VK_NULL_HANDLE;
  VmaAllocator allocator = VK_NULL_HANDLE;
  std::array<VulkanQueue, QueueCount> queues{};
  struct CommandStorage {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer command = VK_NULL_HANDLE;
  };
  static constexpr size_t CommandCacheSize = 16;
  static constexpr size_t kThreadCommandCacheSize = 8;
  static constexpr size_t kMaxFastThreads = 64;
  struct alignas(64) ThreadCommandCache {
    std::mutex mutex;
    std::array<std::array<CommandStorage, kThreadCommandCacheSize>, QueueCount> pools{};
    std::array<size_t, QueueCount> sizes{};
  };
  std::array<ThreadCommandCache, kMaxFastThreads> thread_command_caches_{};
  std::mutex command_cache_mutex;
  std::array<std::array<CommandStorage, CommandCacheSize>, QueueCount> command_cache{};
  std::array<size_t, QueueCount> command_cache_size{};
  std::vector<u32> families;
  VkDescriptorSetLayout descriptor_layout = VK_NULL_HANDLE;
  VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
  VkDescriptorSet descriptor_set = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  VkPipelineCache pipeline_cache = VK_NULL_HANDLE;
  std::filesystem::path pipeline_cache_path;
  mutable std::mutex pipeline_cache_mutex_;
  std::atomic<u32> dirty_pipelines_{0};
  std::mutex descriptor_mutex;
  std::array<std::deque<u32>, TableCount> free_slots;
  bool mirror_clamp = false;
  bool fill_non_solid = false;
  bool independent_blend = false;
  bool depth_bias_clamp = false;
  PFN_vkReleaseSwapchainImagesKHR release_images = nullptr;
  /* Null unless VK_EXT_device_fault is present and enabled. */
  PFN_vkGetDeviceFaultInfoEXT get_fault_info = nullptr;
  PFN_vkCmdBeginDebugUtilsLabelEXT begin_debug_label = nullptr;
  PFN_vkCmdEndDebugUtilsLabelEXT end_debug_label = nullptr;
  PFN_vkSetDebugUtilsObjectNameEXT set_debug_object_name = nullptr;
  std::mutex slice_views_mutex;

  /* Opt-in zero-stall GPU timestamp profiler state. */
  static constexpr u32 kTimestampRingSize = 6u;
  struct TimestampRingSlot {
    VkQueryPool pool = VK_NULL_HANDLE;
    u64 submitted_timeline = 0;
    u32 pair_count = 0;
    char names[kMaxGpuPassTimings][48]{};
    bool has_pending_results = false;
    bool in_use = false;
  };
  f64 timestamp_period_ns = 0.0;
  u32 timestamp_valid_bits = 0;
  mutable std::mutex timestamp_mutex_;
  std::array<TimestampRingSlot, kTimestampRingSize> timestamp_ring_{};
  u32 timestamp_cursor_ = 0;
  std::array<GpuPassTiming, kMaxGpuPassTimings> last_gpu_timings_{};
  u32 last_gpu_timings_count_ = 0;
};

VkPipelineStageFlags2 Stages(PipelineStage);
VkAccessFlags2 Access(AccessFlags);
VkImageLayout Layout(ImageLayout);
VkImageAspectFlags Aspect(ImageAspect);
} /* namespace mosaic::rhi::detail */

namespace mosaic::rhi::detail {
VkFormat ToVkFormat(Format);
VkCompareOp ToVkCompareOp(ComparisonFunc);
VkBlendFactor ToVkBlendFactor(BlendFactor);
VkBlendOp ToVkBlendOp(BlendOp);
VkPrimitiveTopology ToVkTopology(PrimitiveTopology);
VkCullModeFlags ToVkCullMode(CullMode);
VkPolygonMode ToVkFillMode(FillMode);
VkStencilOp ToVkStencilOp(StencilOp);
VkFilter ToVkFilter(FilterMode);
VkSamplerMipmapMode ToVkMipmapMode(FilterMode);
VkSamplerAddressMode ToVkAddressMode(TextureAddressMode);
} /* namespace mosaic::rhi::detail */
