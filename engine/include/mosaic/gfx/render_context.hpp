#pragma once

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/gfx/frame_graph.hpp>
#include <mosaic/gfx/frame_graph_sink.hpp>
#include <mosaic/rhi/renderdoc_hook.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::gfx {

class FrameBuilder;
class RenderContext;

/// Typed FrameGraph resource handle returned by FrameBuilder::Target, ImportSwapchain,
/// ImportTexture, and ImportBuffer. Valid only in the frame that returned it.
struct GraphHandle {
  u32 id = U32_MAX;

  [[nodiscard]] constexpr bool IsValid() const noexcept { return id != U32_MAX; }
  [[nodiscard]] constexpr explicit operator bool() const noexcept { return IsValid(); }
  constexpr bool operator==(const GraphHandle &) const noexcept = default;
};

/// Descriptor for a pooled render target managed by TargetPool; the slots are bindless indices, 0
/// when the usage gives none.
struct PooledTarget {
  rhi::TextureHandle texture{};
  u32 bindless_slot = 0u;
  u32 storage_slot = 0u;
  rhi::Format format = rhi::Format::UNKNOWN;
  u32 width = 0u;
  u32 height = 0u;
  u32 samples = 1u;
  rhi::TextureUsage usage = rhi::TextureUsage::None;
};

/// A transient target to place in aliased memory. Requests with the same alias_slot have disjoint
/// lifetimes and equal descriptors (ResourceLifetime::alias_slot).
struct TransientTargetRequest {
  std::string name{};
  rhi::Format format = rhi::Format::UNKNOWN;
  u32 width = 0u;
  u32 height = 0u;
  u32 samples = 1u;
  rhi::TextureUsage usage = rhi::TextureUsage::None;
  u32 alias_slot = 0u;
  bool operator==(const TransientTargetRequest &) const = default;
};

/// Named render target pool: dedicated textures, plus transients placed in shared heaps. Targets
/// are recreated when dimensions, format, sample count, or usage change. Replaced textures and
/// heaps are released by the RHI once the GPU is done with them. Destruction releases everything,
/// so the device must outlive the pool.
class MOSAIC_GFX_API TargetPool {
public:
  TargetPool() = default;
  TargetPool(const TargetPool &) = delete;
  TargetPool &operator=(const TargetPool &) = delete;
  TargetPool(TargetPool &&other) noexcept;
  TargetPool &operator=(TargetPool &&other) noexcept;
  ~TargetPool() noexcept;

  /// Returns the dedicated target of that name, creating or recreating it as needed (recreation
  /// changes the texture and slots). Usage None picks a color or depth attachment, plus Sampled
  /// when single-sampled.
  [[nodiscard]] Result<PooledTarget>
  GetOrCreateTarget(rhi::RhiDevice &device, std::string_view name, rhi::Format format, u32 width,
                    u32 height, rhi::TextureUsage usage = rhi::TextureUsage::None,
                    u32 samples = 1u);

  /// Places every request in a transient heap, requests of one alias_slot at one offset. The same
  /// set of requests as last time allocates nothing; any change replaces all placed targets and
  /// their heaps, so memory of frames in flight is never written again. A target that cannot be
  /// placed gets a dedicated texture. The caller records the aliasing barriers.
  [[nodiscard]] VoidResult PlaceTransient(rhi::RhiDevice &device,
                                          std::vector<TransientTargetRequest> requests);
  /// Destroys heaps that no target is placed in.
  void ReleaseUnusedHeaps(rhi::RhiDevice &device) noexcept;

  /// Null when unknown; invalidated by the next call that creates or destroys targets.
  [[nodiscard]] const PooledTarget *Find(std::string_view name) const noexcept;
  /// Heap and offset of a placed target; empty for a dedicated or unknown one.
  [[nodiscard]] std::optional<rhi::Placement> PlacementOf(std::string_view name) const noexcept;
  [[nodiscard]] u32 Count() const noexcept { return static_cast<u32>(entries_.size()); }
  /// Memory held: the transient heaps plus every dedicated target.
  [[nodiscard]] u64 EstimatedBytes() const noexcept;
  /// Memory the same targets would take without aliasing.
  [[nodiscard]] u64 UnaliasedBytes() const noexcept;

  /// Layout a persistent target was left in by the last submitted frame.
  [[nodiscard]] rhi::ImageLayout Layout(std::string_view name) const noexcept;
  void SetLayout(std::string_view name, rhi::ImageLayout layout) noexcept;

  void DestroyAll(rhi::RhiDevice &device) noexcept;
  void DestroyAll() noexcept;

private:
  struct Entry {
    std::string name{};
    PooledTarget target{};
    u64 bytes = 0u;
    rhi::Placement placement{}; // no heap for a dedicated texture
    rhi::ImageLayout layout = rhi::ImageLayout::Undefined;
  };

  struct Heap {
    rhi::MemoryHeapHandle handle{};
    u64 size = 0u;
  };

  [[nodiscard]] Entry *FindEntry(std::string_view name) noexcept;
  [[nodiscard]] const Entry *FindEntry(std::string_view name) const noexcept;
  // Creates name's texture, placed when placement has a heap, replacing any previous one.
  [[nodiscard]] VoidResult Create(rhi::RhiDevice &device, std::string_view name,
                                  const rhi::TextureDesc &desc, rhi::Placement placement);

  rhi::RhiDevice *device_ = nullptr;
  std::vector<Entry> entries_{};
  std::vector<Heap> heaps_{};
  std::vector<TransientTargetRequest> placed_{};
};

/// Startup configuration for RenderContext. Set create_swapchain = false for headless or
/// offscreen-only rendering.
struct RenderContextConfig {
  u32 width = 1280u;
  u32 height = 720u;
  bool vsync = true;
  bool enable_gpu_profiler = true;
  bool create_swapchain = true;
  /// See rhi::SwapchainDesc. Another window than the device's needs its own RenderContext.
  rhi::CompositeAlpha composite_alpha = rhi::CompositeAlpha::Opaque;
  window::WindowHandle window{};
  /// Share memory between transient targets with disjoint lifetimes. Off gives every target its own
  /// texture, to tell an aliasing bug from others.
  bool alias_targets = true;
  gfx::FrameGraphConfig frame_graph{};
};

/// Execution context passed to every FrameGraph pass callback. Callbacks run inside EndFrame,
/// record into encoder and open their own rendering scope; width and height are the frame's, or
/// those of the view the pass was added in (FrameBuilder::BeginView).
struct RenderPassCtx {
  RenderPassCtx(rhi::RhiDevice &dev, rhi::CommandEncoder &enc, u32 w, u32 h, u64 fi, bool gpu_prof,
                const FrameBuilder *f = nullptr) noexcept
      : device(dev), encoder(enc), width(w), height(h), frame_index(fi),
        gpu_profiler_enabled(gpu_prof), frame_(f) {}

  rhi::RhiDevice &device;
  rhi::CommandEncoder &encoder;
  u32 width = 0u;
  u32 height = 0u;
  u64 frame_index = 0u;
  bool gpu_profiler_enabled = true;

  /// The accessors return a null handle, 0 or UNKNOWN for an invalid handle. A transient target has
  /// a texture only if the pass declared it.
  [[nodiscard]] MOSAIC_GFX_API rhi::TextureHandle Texture(GraphHandle handle) const noexcept;
  [[nodiscard]] MOSAIC_GFX_API rhi::BufferHandle Buffer(GraphHandle handle) const noexcept;
  [[nodiscard]] MOSAIC_GFX_API u32 BindlessSlot(GraphHandle handle) const noexcept;
  [[nodiscard]] MOSAIC_GFX_API u32 StorageSlot(GraphHandle handle) const noexcept;
  [[nodiscard]] MOSAIC_GFX_API rhi::Format TextureFormat(GraphHandle handle) const noexcept;

private:
  friend class RenderContext;
  const FrameBuilder *frame_ = nullptr;
};

/// Fluent builder for declaring a FrameGraph pass's reads, writes, ordering, side-effect flag and
/// execution callback. Declarations with an invalid handle are ignored.
class MOSAIC_GFX_API PassBuilder {
public:
  /// PipelineStage::None derives the stage (see gfx::ResourceUsage): a shader read on the graphics
  /// queue means the fragment stage, so name the stage for vertex or compute reads.
  PassBuilder &Read(GraphHandle resource,
                    rhi::ImageLayout layout = rhi::ImageLayout::ShaderReadOnly,
                    rhi::PipelineStage stage = rhi::PipelineStage::None,
                    rhi::AccessFlags access = rhi::AccessFlags::ShaderRead);

  PassBuilder &ReadBuffer(GraphHandle resource, rhi::PipelineStage stage = rhi::PipelineStage::None,
                          rhi::AccessFlags access = rhi::AccessFlags::ShaderRead);

  /// AccessFlags::None derives the access from the layout.
  PassBuilder &Write(GraphHandle resource,
                     rhi::ImageLayout layout = rhi::ImageLayout::ColorAttachment,
                     rhi::PipelineStage stage = rhi::PipelineStage::None,
                     rhi::AccessFlags access = rhi::AccessFlags::None);

  PassBuilder &WriteBuffer(GraphHandle resource,
                           rhi::PipelineStage stage = rhi::PipelineStage::None,
                           rhi::AccessFlags access = rhi::AccessFlags::ShaderWrite);

  /// Runs this pass after the named one; EndFrame fails if no pass has that name. Inside a view, a
  /// pass of the view is preferred to one declared outside of it.
  PassBuilder &After(std::string_view pass_name);
  /// Keeps the pass even when nothing consumes its writes.
  PassBuilder &SideEffect(bool enabled = true);
  /// Sets the callback. It runs inside EndFrame, so captured references must live until then; an
  /// error aborts the frame.
  void Execute(std::function<VoidResult(RenderPassCtx &)> fn);

private:
  friend class FrameBuilder;
  PassBuilder(FrameBuilder *owner, size_t pass_index) noexcept
      : owner_(owner), pass_index_(pass_index) {}

  FrameBuilder *owner_ = nullptr;
  size_t pass_index_ = 0u;
};

/// Per-frame FrameGraph builder returned by RenderContext::BeginFrame(). Passes are culled unless
/// they have a side effect or lead to a write of an imported or history resource. Destroying it
/// without EndFrame abandons the frame and releases the swapchain image. On a skipped frame
/// (IsSkipped) declare nothing; EndFrame does nothing.
class MOSAIC_GFX_API FrameBuilder {
  struct View {
    std::string prefix{};
    u32 width = 0u; // 0 for the frame's size
    u32 height = 0u;
  };

public:
  /// Ends a view when destroyed. Views end in the reverse order of their start, before the
  /// FrameBuilder is moved, ended or destroyed.
  class [[nodiscard]] ViewScope {
  public:
    ViewScope(const ViewScope &) = delete;
    ViewScope &operator=(const ViewScope &) = delete;
    ~ViewScope() { frame_.view_ = std::move(outer_); }

  private:
    friend class FrameBuilder;
    ViewScope(FrameBuilder &frame, View outer) noexcept : frame_(frame), outer_(std::move(outer)) {}

    FrameBuilder &frame_;
    View outer_;
  };

  FrameBuilder(const FrameBuilder &) = delete;
  FrameBuilder &operator=(const FrameBuilder &) = delete;
  FrameBuilder(FrameBuilder &&other) noexcept;
  FrameBuilder &operator=(FrameBuilder &&other) noexcept;
  ~FrameBuilder();

  /// Starts one of several views in this frame, such as a split 3D view or a preview: until the
  /// scope ends, `prefix` is put before the names of passes and resources, and width and height
  /// replace the frame's, here and in RenderPassCtx. Code that uses fixed names then runs once per
  /// view. A zero size keeps the current one; views may nest. Use the same prefix every frame, as
  /// history targets are found by name.
  ViewScope BeginView(std::string_view prefix, u32 width, u32 height);

  /// The acquired backbuffer; EndFrame transitions it for presentation. Fails the frame without a
  /// swapchain.
  [[nodiscard]] GraphHandle ImportSwapchain();

  /// A transient target: contents are undefined at its first use in a frame, and it may share
  /// memory with targets whose lifetimes do not overlap. Its texture is created when EndFrame
  /// compiles the graph, so a pass may use it only if it declares it with Read or Write. Calling
  /// Texture, BindlessSlot or StorageSlot here, before that, gives the target a dedicated texture
  /// for the frame, so the value returned stays right. A zero width or height takes Width() or
  /// Height(); usage None picks a color or depth attachment, plus Sampled when single-sampled. A
  /// name declared twice in a frame must have equal parameters and yields the same handle.
  [[nodiscard]] GraphHandle Target(std::string_view name, rhi::Format format, u32 width = 0u,
                                   u32 height = 0u,
                                   rhi::TextureUsage usage = rhi::TextureUsage::None,
                                   u32 samples = 1u);

  /// A target that keeps its contents into later frames (until its parameters change) and never
  /// aliases. Writes to it keep their pass alive, and a read declared before this frame's write
  /// sees the previous contents. Passes must leave it in the layout they declare.
  [[nodiscard]] GraphHandle HistoryTarget(std::string_view name, rhi::Format format, u32 width = 0u,
                                          u32 height = 0u,
                                          rhi::TextureUsage usage = rhi::TextureUsage::None,
                                          u32 samples = 1u);

  /// Brings a caller-owned texture, which must outlive the frame's GPU work, into the graph. The
  /// graph assumes ImageLayout::Undefined at the start, so earlier contents are not guaranteed to
  /// survive the first transition. is_external keeps the passes that write it alive. The slots are
  /// what BindlessSlot and StorageSlot return.
  [[nodiscard]] GraphHandle ImportTexture(std::string_view name, rhi::TextureHandle texture,
                                          rhi::Format format, u32 width, u32 height,
                                          u32 bindless_slot = 0u, u32 storage_slot = 0u,
                                          bool is_external = true);

  /// Brings a caller-owned buffer into the graph. No barrier waits for work from earlier frames;
  /// that is the caller's to record. is_indirect also synchronizes shader accesses with indirect
  /// argument reads.
  [[nodiscard]] GraphHandle ImportBuffer(std::string_view name, rhi::BufferHandle buffer,
                                         u64 size_bytes, bool is_indirect = false,
                                         bool is_external = true);

  /// Names must be unique in a frame ("SwapchainPresent" is taken); EndFrame fails otherwise. All
  /// passes are recorded on one graphics command buffer.
  [[nodiscard]] PassBuilder AddPass(std::string_view name,
                                    rhi::QueueType queue = rhi::QueueType::Graphics);

  /// The size of the current view, or of the frame outside of views.
  [[nodiscard]] u32 Width() const noexcept { return view_.width > 0u ? view_.width : width_; }
  [[nodiscard]] u32 Height() const noexcept { return view_.height > 0u ? view_.height : height_; }
  [[nodiscard]] u64 FrameIndex() const noexcept { return frame_index_; }
  [[nodiscard]] rhi::Format SwapchainFormat() const noexcept { return swapchain_format_; }
  /// True when there is nothing to render: zero size, minimized, out of date or no image available.
  [[nodiscard]] bool IsSkipped() const noexcept { return skipped_; }
  /// The swapchain was recreated or changed size in this BeginFrame.
  [[nodiscard]] bool WasResized() const noexcept { return resized_; }

  /// Registers fn to run inside RenderContext::EndFrame with the timeline point of this frame's
  /// successful submission, in registration order and before EndFrame returns. fn never runs when
  /// the frame is skipped, abandoned, or fails before or during submit. Whatever fn refers to must
  /// stay alive and unmoved until EndFrame returns.
  void OnSubmitted(std::function<void(rhi::TimelinePoint)> fn);

  /// Marks the frame as failed: EndFrame submits nothing and returns the first such error.
  void Fail(Error error);

  /// These three give a transient target a dedicated texture; see Target.
  [[nodiscard]] rhi::TextureHandle Texture(GraphHandle handle) noexcept;
  [[nodiscard]] rhi::BufferHandle Buffer(GraphHandle handle) const noexcept;
  [[nodiscard]] u32 BindlessSlot(GraphHandle handle) noexcept;
  [[nodiscard]] u32 StorageSlot(GraphHandle handle) noexcept;
  [[nodiscard]] rhi::Format TextureFormat(GraphHandle handle) const noexcept;
  [[nodiscard]] u32 SampleCount(GraphHandle handle) const noexcept;
  /// Width and height of a texture resource; zero for buffers and invalid handles.
  [[nodiscard]] std::array<u32, 2> Extent(GraphHandle handle) const noexcept;

private:
  friend class PassBuilder;
  friend class RenderContext;
  friend struct RenderPassCtx;

  struct ResourceEntry {
    rhi::ResourceKind kind = rhi::ResourceKind::Texture;
    rhi::TextureHandle texture{};
    rhi::BufferHandle buffer{};
    rhi::Format format = rhi::Format::UNKNOWN;
    u32 width = 0u;
    u32 height = 0u;
    u32 bindless_slot = 0u;
    u32 storage_slot = 0u;
    u32 samples = 1u;
    bool is_depth = false;
    bool has_stencil = false;
    bool is_indirect = false;
    bool pooled = false; // owned by the TargetPool under name
    bool history = false;
    std::string name{};
    rhi::TextureUsage usage = rhi::TextureUsage::None;
  };

  struct PendingPass {
    gfx::GraphPassDesc desc{};
    std::function<VoidResult(RenderPassCtx &)> callback{};
    View view{};
  };

  FrameBuilder() noexcept = default;

  [[nodiscard]] const ResourceEntry *Entry(GraphHandle handle) const noexcept;
  [[nodiscard]] GraphHandle AddTarget(std::string_view base_name, rhi::Format format, u32 width,
                                      u32 height, rhi::TextureUsage usage, u32 samples,
                                      bool history);
  // Gives a pooled target its own texture now.
  [[nodiscard]] VoidResult Dedicate(ResourceEntry &entry);
  void Pin(GraphHandle handle) noexcept;

  RenderContext *ctx_ = nullptr;
  rhi::RhiDevice *device_ = nullptr;
  std::optional<rhi::CommandEncoder> encoder_{};
  rhi::Acquisition acquisition_{};
  bool has_acquisition_ = false;
  bool skipped_ = true;
  bool resized_ = false;
  bool ended_ = false;
  u32 width_ = 0u;
  u32 height_ = 0u;
  View view_{};
  u64 frame_index_ = 0u;
  rhi::Format swapchain_format_ = rhi::Format::UNKNOWN;
  GraphHandle swapchain_handle_{};
  std::vector<ResourceEntry> resources_{};
  std::vector<PendingPass> passes_{};
  std::vector<std::function<void(rhi::TimelinePoint)>> on_submitted_{};
  VoidResult first_error_{};
};

/// Minimal, genre-agnostic per-frame RHI + FrameGraph orchestrator. Owns only swapchain lifecycle,
/// TargetPool, FrameGraph + FrameGraphSink orchestration, frame-in-flight fences, and GPU pass
/// timings (zero hardcoded passes/shaders). Use from one thread; the device must outlive it.
class MOSAIC_GFX_API RenderContext {
public:
  static constexpr u32 kMaxFramesInFlight = 2u;

  RenderContext() = default;
  RenderContext(const RenderContext &) = delete;
  RenderContext &operator=(const RenderContext &) = delete;
  RenderContext(RenderContext &&other) noexcept;
  RenderContext &operator=(RenderContext &&other) noexcept;
  ~RenderContext() noexcept;

  /// Destroys any earlier state first.
  [[nodiscard]] VoidResult Initialize(rhi::RhiDevice &device, const RenderContextConfig &cfg = {});
  /// Waits for this context's frames and resizes the swapchain; a zero size makes frames skip until
  /// the next Resize. Call it between frames.
  [[nodiscard]] VoidResult Resize(rhi::RhiDevice &device, u32 width, u32 height);
  /// Turns waiting for the display on or off, recreating the swapchain. Call it between frames.
  [[nodiscard]] VoidResult SetVsync(rhi::RhiDevice &device, bool vsync);
  [[nodiscard]] bool Vsync() const noexcept { return swapchain_desc_.vsync; }

  /// Waits for the frame slot (kMaxFramesInFlight) and acquires the swapchain image. Only one
  /// FrameBuilder may be open at a time. An error is a device or setup failure; having nothing to
  /// draw is reported by FrameBuilder::IsSkipped.
  [[nodiscard]] Result<FrameBuilder> BeginFrame(rhi::RhiDevice &device);
  /// Compiles and records the frame graph, submits, and presents. On an error before submission
  /// nothing is submitted and the image is released. A non-null renderdoc captures this frame,
  /// bracketing recording through present.
  [[nodiscard]] VoidResult EndFrame(rhi::RhiDevice &device, FrameBuilder &frame,
                                    rhi::RenderDocHook *renderdoc = nullptr);

  /// One whole frame: BeginFrame, `record(FrameBuilder &)` returning VoidResult, and EndFrame.
  /// `record` is not called while there is nothing to draw into, and its error abandons the frame.
  template <typename Record>
  [[nodiscard]] VoidResult RenderFrame(rhi::RhiDevice &device, Record &&record) {
    MOSAIC_TRY_ASSIGN(FrameBuilder frame, BeginFrame(device));
    if (frame.IsSkipped()) {
      return {};
    }
    MOSAIC_TRY(std::forward<Record>(record)(frame));
    return EndFrame(device, frame);
  }

  /// Waits for the frames submitted by this context only.
  void WaitIdle(rhi::RhiDevice &device);
  void Destroy(rhi::RhiDevice &device) noexcept;
  void Destroy() noexcept;

  [[nodiscard]] bool IsReady() const noexcept { return initialized_; }
  [[nodiscard]] bool HasSwapchain() const noexcept { return static_cast<bool>(swapchain_); }
  /// For queries; the context owns the swapchain.
  [[nodiscard]] rhi::SwapchainHandle Swapchain() const noexcept { return swapchain_; }
  [[nodiscard]] u32 Width() const noexcept { return width_; }
  [[nodiscard]] u32 Height() const noexcept { return height_; }
  [[nodiscard]] rhi::Format SwapchainFormat() const noexcept { return swapchain_format_; }
  [[nodiscard]] u64 FrameIndex() const noexcept { return frame_index_; }
  [[nodiscard]] rhi::TimelinePoint LastSubmittedPoint() const noexcept {
    return last_submitted_point_;
  }

  /// Takes effect from the next BeginFrame.
  void SetTargetAliasing(bool enabled) noexcept { alias_targets_ = enabled; }
  [[nodiscard]] bool TargetAliasing() const noexcept { return alias_targets_; }

  [[nodiscard]] TargetPool &Targets() noexcept { return target_pool_; }
  [[nodiscard]] const TargetPool &Targets() const noexcept { return target_pool_; }
  [[nodiscard]] const gfx::FrameGraph &LastFrameGraph() const noexcept { return frame_graph_; }
  [[nodiscard]] const FrameGraphSink &LastSink() const noexcept { return sink_; }
  /// Updated by EndFrame; lags by a frame or more (see RhiDevice::GetLastGpuTimings).
  [[nodiscard]] const std::vector<rhi::GpuPassTiming> &LastGpuTimings() const noexcept {
    return last_gpu_timings_;
  }
  /// FrameIndex() of the frame that LastGpuTimings() measured; empty when there are none or they
  /// are not from a frame of this context.
  [[nodiscard]] std::optional<u64> LastGpuTimingsFrame() const noexcept;
  /// How long the last EndFrame was held up by presenting, which may wait for the display, in
  /// milliseconds.
  [[nodiscard]] f64 LastPresentMs() const noexcept { return last_present_ms_; }

  void SetFrameGraphConfig(const gfx::FrameGraphConfig &cfg) noexcept {
    frame_graph_.SetConfig(cfg);
  }
  [[nodiscard]] const gfx::FrameGraphConfig &FrameGraphConfig() const noexcept {
    return frame_graph_.Config();
  }
  /// Borrowed: hooks must stay alive while set.
  void SetDebugHooks(const gfx::FrameDebugHooks *hooks) noexcept { debug_hooks_ = hooks; }
  void SetGpuProfilerEnabled(bool enabled) noexcept { enable_gpu_profiler_ = enabled; }
  [[nodiscard]] bool GpuProfilerEnabled() const noexcept { return enable_gpu_profiler_; }

private:
  friend class FrameBuilder;
  void ResetMovedFrom() noexcept;
  // Creates the textures of the compiled graph's pooled targets.
  [[nodiscard]] VoidResult ResolveTargets(rhi::RhiDevice &device, FrameBuilder &frame);

  rhi::RhiDevice *device_ = nullptr;
  bool initialized_ = false;
  u32 width_ = 0u;
  u32 height_ = 0u;
  bool enable_gpu_profiler_ = true;
  bool has_swapchain_ = false;
  bool alias_targets_ = true;

  rhi::SwapchainDesc swapchain_desc_{};
  rhi::SwapchainHandle swapchain_{};
  rhi::Format swapchain_format_ = rhi::Format::UNKNOWN;

  TargetPool target_pool_{};
  gfx::FrameGraph frame_graph_{};
  FrameGraphSink sink_{};
  const gfx::FrameDebugHooks *debug_hooks_ = nullptr;

  std::array<rhi::TimelinePoint, kMaxFramesInFlight> frame_fences_{};
  std::array<bool, kMaxFramesInFlight> frame_fence_valid_{};
  rhi::TimelinePoint last_submitted_point_{};
  u32 frame_slot_ = 0u;
  u64 frame_index_ = 0u;

  std::vector<rhi::GpuPassTiming> last_gpu_timings_{};
  // Timeline values of the last frames, at frame index modulo the size; 0 for none.
  std::array<u64, 8> frame_timelines_{};
  f64 last_present_ms_ = 0.0;
};

} // namespace mosaic::gfx
