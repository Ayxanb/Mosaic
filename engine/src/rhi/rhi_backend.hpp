#pragma once

#include <atomic>
#include <deque>
#include <mutex>
#include <shared_mutex>
#include <variant>
#include <vector>

#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::rhi::detail {

inline std::unexpected<Error> Invalid(std::string_view message) {
  return std::unexpected(Error{ErrorCategory::InvalidArgument, std::string(message)});
}
inline std::unexpected<Error> Failure(std::string_view message) {
  return std::unexpected(Error{ErrorCategory::DeviceFailure, std::string(message)});
}

template <typename Enum> constexpr bool Has(Enum value, Enum bit) { return (value & bit) == bit; }

inline constexpr size_t QueueCount = 3;
inline constexpr size_t TableCount = static_cast<size_t>(DescriptorTable::Count);
inline constexpr u32 InvalidIndex = ~u32{0};
inline constexpr u32 SlotMask = (1u << 20) - 1;
inline constexpr u32 GenerationMask = (1u << 24) - 1;
inline constexpr size_t QueueIndex(QueueType queue) { return static_cast<size_t>(queue); }
inline constexpr bool ValidQueue(QueueType queue) { return QueueIndex(queue) < QueueCount; }
inline constexpr u64 Encode(u32 slot, u32 generation, u16 device, ResourceKind kind) {
  return u64(slot) | (u64(generation) << 20) | (u64(device) << 44) | (u64(kind) << 60);
}

struct NativeObject {
  virtual ~NativeObject() = default;
  std::array<u32, TableCount> descriptor{InvalidIndex, InvalidIndex, InvalidIndex, InvalidIndex,
                                         InvalidIndex};
  std::span<std::byte> mapped;
  u64 address = 0;
  u32 memory_type = InvalidIndex;
  HeapKind heap_kind = HeapKind::GpuOnly;
};
struct NativeEncoder {
  virtual ~NativeEncoder() = default;
};
struct NativeAcquisition {
  std::unique_ptr<NativeObject> image;
  TextureDesc desc;
  SwapchainStatus status = SwapchainStatus::Ready;
};
struct NativeWait {
  QueueType queue;
  u64 value;
  PipelineStage stage;
};

struct EndRenderingOp {};
struct BindPipelineOp {
  bool compute;
};
struct PushConstantsOp {
  u32 offset;
  std::span<const std::byte> bytes;
};
struct VertexOp {
  u32 slot;
  u64 offset;
};
struct IndexOp {
  IndexFormat format;
  u64 offset;
};
struct DrawOp {
  u32 vertices, instances, first_vertex, first_instance;
};
struct DrawIndexedOp {
  u32 indices, instances, first_index;
  i32 vertex_offset;
  u32 first_instance;
};
struct IndirectOp {
  u64 offset, count_offset;
  u32 count, stride;
};
struct DispatchOp {
  u32 x, y, z;
};
struct DispatchIndirectOp {
  u64 offset;
};
struct CopyTextureOp {
  ImageLayout src, dst;
  TextureRegion source, destination;
};
struct BlitTextureOp {
  ImageLayout src, dst;
  TextureRegion source, destination;
  BlitFilter filter;
};
struct CopyBufferTextureOp {
  ImageLayout layout;
  BufferTextureCopy region;
  bool to_texture;
};
struct BeginLabelOp {
  std::string_view name;
  std::array<f32, 4> color;
};
struct EndLabelOp {};
struct BeginTimestampOp {
  std::string_view label;
};
struct EndTimestampOp {};
struct FillBufferOp {
  u64 offset, size;
  u32 value;
};
using Operation =
    std::variant<RenderingDesc, EndRenderingOp, Barriers, BindPipelineOp, PushConstantsOp, VertexOp,
                 IndexOp, Viewport, Scissor, DrawOp, DrawIndexedOp, IndirectOp, DispatchOp,
                 DispatchIndirectOp, BufferCopy, CopyTextureOp, BlitTextureOp, CopyBufferTextureOp,
                 BeginLabelOp, EndLabelOp, BeginTimestampOp, EndTimestampOp, FillBufferOp>;

using CreateInfo =
    std::variant<BufferDesc, TextureDesc, SamplerDesc, ShaderDesc, GraphicsPipelineDesc,
                 ComputePipelineDesc, TransientHeapDesc, SwapchainDesc, TextureViewDesc>;
using ResourceInfo = std::variant<std::monostate, BufferDesc, TextureDesc, ShaderStage, bool,
                                  TransientHeapDesc, SwapchainDesc, TextureViewDesc>;

class Backend {
public:
  virtual ~Backend() = default;
  DeviceCaps caps;
  std::atomic<bool> device_lost{false};
  /* Set by backends whose only purpose for misuse is to report it: operations are
     validated even when DeviceDesc::validation is off. */
  bool always_validate = false;
  /* Called once when the device is first found lost. */
  virtual void OnDeviceLost() {}
  std::array<QueueType, QueueCount> canonical{QueueType::Graphics, QueueType::Compute,
                                              QueueType::Transfer};
  virtual Result<MemoryRequirements> Requirements(const BufferDesc &) = 0;
  virtual Result<MemoryRequirements> Requirements(const TextureDesc &) = 0;
  virtual Result<std::unique_ptr<NativeObject>>
  CreateObject(const CreateInfo &, std::span<NativeObject *const> dependencies, u64 offset) = 0;
  virtual VoidResult SyncMapped(NativeObject &, u64, u64, bool flush) = 0;
  virtual Result<std::unique_ptr<NativeEncoder>> Begin(QueueType) = 0;
  virtual VoidResult Record(NativeEncoder &, const Operation &, std::span<NativeObject *const>) = 0;
  virtual VoidResult Submit(QueueType, NativeEncoder *, u64, std::span<const NativeWait>,
                            NativeObject *) = 0;
  virtual VoidResult SubmitBatch(QueueType queue, std::span<NativeEncoder *const> encoders,
                                 u64 value, std::span<const NativeWait> waits, NativeObject *wsi) {
    if (encoders.empty())
      return Submit(queue, nullptr, value, waits, wsi);
    if (encoders.size() == 1)
      return Submit(queue, encoders[0], value, waits, wsi);
    for (size_t i = 0; i < encoders.size(); ++i) {
      const bool first = (i == 0);
      const bool last = (i + 1 == encoders.size());
      if (auto r = Submit(queue, encoders[i], last ? value : 0,
                          first ? waits : std::span<const NativeWait>{}, last ? wsi : nullptr);
          !r)
        return r;
    }
    return {};
  }
  virtual Result<u64> Query(QueueType) = 0;
  virtual Result<bool> Wait(QueueType, u64, u64) = 0;
  virtual VoidResult Drain() = 0;
  virtual Result<NativeAcquisition> Acquire(NativeObject &, u64) = 0;
  virtual Result<SwapchainStatus> Present(NativeObject &, bool &released) = 0;
  virtual VoidResult Release(NativeObject &) = 0;
  virtual VoidResult RetireSwapchain(NativeObject &) = 0;
  virtual void RecycleBorrowed(NativeObject &, std::unique_ptr<NativeObject>) {}
  [[nodiscard]] virtual Format GetSwapchainFormat(const NativeObject &) const = 0;
  [[nodiscard]] virtual CompositeAlpha GetSwapchainCompositeAlpha(const NativeObject &) const = 0;
  [[nodiscard]] virtual std::vector<GpuPassTiming> GetLastGpuTimings() const = 0;
  [[nodiscard]] virtual MemoryBudget QueryMemoryBudget() const { return {}; }
  virtual VoidResult FlushPipelineCache() { return {}; }
};
Result<std::unique_ptr<Backend>> CreateBackend(const DeviceDesc &);

struct Slot {
  std::unique_ptr<NativeObject> native;
  ResourceInfo info;
  std::array<u64, QueueCount> last_use{};
  u64 retire_through = 0;
  std::atomic<u32> generation{1};
  std::atomic<u32> pins{0};
  u32 parent = InvalidIndex;
  u32 next_free = InvalidIndex;
  ResourceKind kind{};
  std::atomic<bool> live{false};
  u64 acquisition = 0;
  u32 image = InvalidIndex;
  bool submitted = false;
  bool wsi_image = false;
  u64 heap_offset = 0;
  u64 heap_size = 0;
  /* Live views of a texture slot; they are retired with it. */
  std::vector<u32> views;
};

/* Lock-free paged slot table providing stable Slot addresses for concurrent
 * hot-path command recording without holding DeviceState::mutex. */
class SlotTable {
public:
  static constexpr u32 kPageShift = 10u;
  static constexpr u32 kPageSize = 1u << kPageShift;
  static constexpr u32 kPageMask = kPageSize - 1u;
  static constexpr u32 kMaxPages = (SlotMask + 1u + kPageSize - 1u) / kPageSize;

  SlotTable() = default;
  SlotTable(const SlotTable &) = delete;
  SlotTable &operator=(const SlotTable &) = delete;
  ~SlotTable() {
    for (auto &page : pages_) {
      delete[] page.load(std::memory_order_relaxed);
    }
  }

  [[nodiscard]] u32 size() const noexcept { return count_.load(std::memory_order_acquire); }

  [[nodiscard]] Slot &operator[](u32 index) noexcept {
    Slot *page = pages_[index >> kPageShift].load(std::memory_order_acquire);
    return page[index & kPageMask];
  }
  [[nodiscard]] const Slot &operator[](u32 index) const noexcept {
    const Slot *page = pages_[index >> kPageShift].load(std::memory_order_acquire);
    return page[index & kPageMask];
  }

  /* Must be called while holding DeviceState::mutex exclusively. */
  Slot &emplace_back() {
    const u32 index = count_.load(std::memory_order_relaxed);
    const u32 page_idx = index >> kPageShift;
    Slot *page = pages_[page_idx].load(std::memory_order_relaxed);
    if (!page) {
      page = new Slot[kPageSize];
      pages_[page_idx].store(page, std::memory_order_release);
    }
    count_.store(index + 1u, std::memory_order_release);
    return page[index & kPageMask];
  }

private:
  std::array<std::atomic<Slot *>, kMaxPages> pages_{};
  std::atomic<u32> count_{0};
};

struct RetiredEncoder {
  std::unique_ptr<NativeEncoder> native;
  TimelinePoint point;
};

/* Exported, like EncoderState, for the retirement tests, which drive both with a mock backend. */
struct MOSAIC_RHI_API DeviceState {
  explicit DeviceState(std::unique_ptr<Backend> impl, u16 tag, bool validation = false)
      : backend(std::move(impl)), device(tag),
        validation_enabled(validation || backend->always_validate) {}
  ~DeviceState();
  std::unique_ptr<Backend> backend;
  /* Lock order: wsi_mutex -> submit_mutex -> mutex -> backend leaf mutexes. */
  std::mutex wsi_mutex;
  std::mutex submit_mutex;
  std::shared_mutex mutex;
  const u16 device;
  const bool validation_enabled;
  /* Slots that still own a native swapchain, retired ones included until they are collected. */
  std::vector<u32> swapchains;
  window::WindowHandle presentation_window{};
  std::atomic<bool> lost{false};
  SlotTable slots;
  std::vector<u32> retired;
  std::vector<RetiredEncoder> commands;
  std::array<u64, QueueCount> issued{};
  /* Highest value handed to the backend. Ahead of `issued` while a submission is in progress, when
   * the GPU may already have completed it. */
  std::array<u64, QueueCount> submitting{};
  u64 next_recording = 1;
  std::vector<u64> recordings;
  std::array<u64, QueueCount> complete{};
  u32 free_head = InvalidIndex;
  u64 next_acquisition = 1;

  std::unexpected<Error> Lost() const {
    return std::unexpected(Error{ErrorCategory::DeviceLost, "RHI device is lost"});
  }
  void MarkLost() {
    const bool first = !lost.exchange(true, std::memory_order_acq_rel);
    if (backend) {
      backend->device_lost.store(true, std::memory_order_relaxed);
      if (first)
        backend->OnDeviceLost();
    }
  }
  template <typename T> Result<T> Observe(Result<T> result) {
    if (!result && result.error().category == ErrorCategory::DeviceLost)
      MarkLost();
    return result;
  }
  Slot *Lookup(u64 bits, ResourceKind kind);
  [[nodiscard]] bool HasSwapchain(window::WindowHandle window) const;
  Result<u32> Allocate(ResourceKind, ResourceInfo, std::unique_ptr<NativeObject>,
                       u32 parent = InvalidIndex, u64 heap_offset = 0, u64 heap_size = 0,
                       bool publish_live = true);
  VoidResult Retire(u32 slot);
  VoidResult Collect();
  Result<TimelinePoint> Submit(QueueType, struct EncoderState *, const SubmitDesc &);
  Result<TimelinePoint> SubmitBatch(QueueType, std::span<struct EncoderState *const>,
                                    const SubmitDesc &);
  Result<u32> Create(ResourceKind, const CreateInfo &, ResourceInfo, u64 heap = 0, u64 offset = 0);
  Slot *LookupAcquisition(const Acquisition &);
  void InvalidateAcquisition(Slot &);
};

struct MOSAIC_RHI_API EncoderState {
  EncoderState(DeviceState &owner, QueueType type, std::unique_ptr<NativeEncoder> command)
      : device(owner), queue(type), native(std::move(command)) {}
  ~EncoderState();
  u64 recording = 0;
  DeviceState &device;
  QueueType queue;
  std::unique_ptr<NativeEncoder> native;
  std::vector<u32> references;
  /* O(1) dynamic bitset tracking pinned slot indices for this encoder. */
  std::vector<u64> pinned_bits;
  bool rendering = false;
  std::optional<bool> compute_pipeline;
  bool index_bound = false;

  struct Reference {
    u64 bits;
    ResourceKind kind;
  };
  struct Resolved {
    Slot *slot;
    u32 index;
  };
  [[nodiscard]] bool IsPinned(u32 slot) const noexcept {
    const size_t word = slot >> 6;
    return word < pinned_bits.size() && (pinned_bits[word] & (u64{1} << (slot & 63u))) != 0;
  }
  Result<Resolved> Resolve(Reference);
  void Pin(u32 slot);
  Result<Resolved> AcquirePin(Reference);
  void RollbackPins(size_t target_size) noexcept;
  VoidResult Record(const Operation &, std::span<const Reference> = {});
  VoidResult Use(Reference);
};
} /* namespace mosaic::rhi::detail */
