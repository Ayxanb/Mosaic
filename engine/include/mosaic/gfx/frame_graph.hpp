#pragma once

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/gfx/pass.hpp>
#include <mosaic/rhi/rhi_contract.hpp>

namespace mosaic::gfx {

/// A resource of the graph; AddResource returns its id. An external resource keeps the passes that
/// write it alive and is never aliased.
struct GraphResourceDesc {
  std::string name{};
  rhi::ResourceKind kind = rhi::ResourceKind::Texture;
  bool is_external = false; ///< Swapchain/backbuffer or offscreen export.
  u32 width = 0;
  u32 height = 0;
  u64 buffer_bytes = 0; ///< Size of a buffer resource.
  rhi::Format format = rhi::Format::R8G8B8A8_UNORM;
  rhi::TextureUsage usage = rhi::TextureUsage::None;
  u32 samples = 1;
  /// A transient that shares its alias slot with no other resource.
  bool dedicated = false;
  /// Layout the resource holds when the frame starts. Anything but Undefined keeps the contents and
  /// makes the first use wait for all earlier writes.
  rhi::ImageLayout initial_layout = rhi::ImageLayout::Undefined;
};

/// One access of a pass to a resource. Stage None is derived from the queue, access and layout; on
/// the graphics queue a shader access is then taken as the fragment stage, so name other stages.
/// layout is ignored for buffers.
struct ResourceUsage {
  u32 resource_id = 0;
  rhi::AccessFlags access = rhi::AccessFlags::ShaderRead;
  rhi::ImageLayout layout = rhi::ImageLayout::ShaderReadOnly;
  rhi::PipelineStage stage = rhi::PipelineStage::None;
};

/// A pass. name must be unique and non-empty. A reader consumes the version written by the last
/// earlier-added writer (or, for a transient with none, the first later one), and writers of a
/// resource run in the order added. after_passes names further passes that must run first.
/// Attachments add the matching writes (or depth reads) themselves but do not begin rendering:
/// execute does.
struct GraphPassDesc {
  std::string name{};
  rhi::QueueType queue = rhi::QueueType::Graphics;
  std::vector<ResourceUsage> reads{};
  std::vector<ResourceUsage> writes{};
  std::vector<std::string> after_passes{};
  std::vector<rhi::PassAttachmentDesc> attachments{};
  std::function<VoidResult(PassContext &)> execute{};
  bool side_effect = false; ///< Keep even without a downstream reader.
};

/// Executed-pass range [first_exec_order, last_exec_order] in which a transient (non-external)
/// resource is used. Resources sharing an alias_slot have disjoint ranges and equal kind, so they
/// may share memory: a texture slot also matches format, extent, usage and samples, and a buffer
/// slot is as large as its first occupant. A dedicated resource has a slot to itself. Contents are
/// undefined at first use.
struct ResourceLifetime {
  u32 resource_id = 0;
  u32 first_exec_order = 0;
  u32 last_exec_order = 0;
  u32 alias_slot = 0;
};

struct PassBarrierBucket {
  std::vector<rhi::TextureBarrierDesc> texture_barriers{};
  std::vector<rhi::BufferBarrierDesc> buffer_barriers{};
};

/// Result of Compile. per_pass_barriers is parallel to executed_pass_indices and may hold extra
/// empty entries; the flat barrier lists hold the same barriers in order.
struct CompiledFrameGraph {
  std::vector<u32> executed_pass_indices{};
  std::vector<u32> culled_pass_indices{};
  std::vector<rhi::TextureBarrierDesc> texture_barriers{};
  std::vector<rhi::BufferBarrierDesc> buffer_barriers{};
  std::vector<PassBarrierBucket> per_pass_barriers{};
  std::vector<ResourceLifetime> resource_lifetimes{};
  u32 alias_slot_count = 0;
};

/// Runtime diagnostics and capture configuration for FrameGraph execution.
struct FrameGraphConfig {
  /// Logs the compiled graph whenever it differs from the last one logged. Pass App::DumpGraphs(),
  /// which --dump-graphs sets.
  bool dump_graphs = false;
  u64 capture_frame = ~0ull; ///< --capture-frame N
};

/// Zero-link-dependency debug label and RenderDoc capture hooks; null members are skipped.
/// trigger_capture runs before the first pass of the frame whose index is capture_frame.
struct FrameDebugHooks {
  void (*begin_pass_label)(std::string_view pass_name) = nullptr;
  void (*end_pass_label)() = nullptr;
  void (*trigger_capture)(u64 frame_index) = nullptr;
  u64 capture_frame = ~0ull; ///< --capture-frame N
  bool dump_graphs = false;  ///< --dump-graphs
  void (*dump_graph_sink)(std::string_view dump) = nullptr;
};

/// Three phases: declare resources and passes, Compile, Execute. Compile orders passes by their
/// dependencies (failing on a cycle, naming it), culls passes that do not lead to an external write
/// or a side effect, assigns alias slots to transients and derives the barriers. All passes are
/// recorded on one queue in order. Not thread safe.
class FrameGraph {
public:
  FrameGraph() = default;
  explicit FrameGraph(FrameGraphConfig cfg) noexcept : config_(cfg) {}

  void SetConfig(const FrameGraphConfig &cfg) noexcept { config_ = cfg; }
  [[nodiscard]] const FrameGraphConfig &Config() const noexcept { return config_; }

  [[nodiscard]] MOSAIC_GFX_API u32 AddResource(GraphResourceDesc desc);
  /// Fails on an empty or duplicate name, or conflicting layouts for an attachment.
  [[nodiscard]] MOSAIC_GFX_API VoidResult AddPass(GraphPassDesc desc);
  /// Fails on an unknown resource id or after_passes name, and on a cycle.
  [[nodiscard]] MOSAIC_GFX_API VoidResult Compile();
  /// Needs a successful Compile since the last change. A failing pass callback stops the frame,
  /// calls the sink's AbortFrame and returns its error; otherwise returns the sink's FinishFrame.
  [[nodiscard]] MOSAIC_GFX_API VoidResult Execute(PassContext &ctx,
                                                  const FrameDebugHooks *hooks = nullptr);
  /// Removes all resources and passes.
  MOSAIC_GFX_API void Reset();

  /// Takes a resource out of aliasing; effective from the next Compile.
  void SetDedicated(u32 resource_id) noexcept {
    if (resource_id < resources_.size()) {
      resources_[resource_id].dedicated = true;
    }
  }

  /// Layout a texture is left in by the compiled passes; its initial_layout if none use it.
  [[nodiscard]] rhi::ImageLayout FinalLayout(u32 resource_id) const noexcept {
    if (resource_id < scratch_.states.size() && scratch_.states[resource_id].last_pass != U32_MAX) {
      return scratch_.states[resource_id].last_layout;
    }
    return resource_id < resources_.size() ? resources_[resource_id].initial_layout
                                           : rhi::ImageLayout::Undefined;
  }

  [[nodiscard]] const CompiledFrameGraph &Compiled() const noexcept { return compiled_; }
  /// What was declared since Reset, for tools. The ids of resources and the pass indices of
  /// Compiled() are indices into these; both spans end with the next change.
  [[nodiscard]] std::span<const GraphResourceDesc> Resources() const noexcept { return resources_; }
  [[nodiscard]] std::span<const GraphPassDesc> Passes() const noexcept { return passes_; }
  [[nodiscard]] MOSAIC_GFX_API std::string DumpGraphOneLine() const;

private:
  struct AliasSlot {
    u32 last_exec_order = 0u;
    u32 last_resource_id = U32_MAX;
    rhi::ResourceKind kind = rhi::ResourceKind::Texture;
    rhi::Format format = rhi::Format::UNKNOWN;
    u32 width = 0u;
    u32 height = 0u;
    u64 buffer_bytes = 0u;
    rhi::TextureUsage usage = rhi::TextureUsage::None;
    u32 samples = 1u;
    u32 first_resource_id = U32_MAX;
    bool dedicated = false;
  };

  struct ResourceState {
    rhi::PipelineStage writer_stage = rhi::PipelineStage::None;
    rhi::AccessFlags writer_access = rhi::AccessFlags::None;
    u32 last_pass = U32_MAX;
    rhi::PipelineStage last_stage = rhi::PipelineStage::None;
    rhi::AccessFlags last_access = rhi::AccessFlags::None;
    rhi::ImageLayout last_layout = rhi::ImageLayout::Undefined;
    rhi::PipelineStage accumulated_read_stages = rhi::PipelineStage::None;
    rhi::AccessFlags accumulated_read_accesses = rhi::AccessFlags::None;
    bool has_accumulated_reads = false;
  };

  /// Persistent scratch workspace reused across Compile() calls to eliminate
  /// per-frame heap allocations.
  struct CompileScratch {
    std::unordered_map<std::string_view, u32> name_to_idx{};
    std::vector<std::vector<u32>> writers{};
    std::vector<std::vector<u32>> readers{};
    std::vector<std::vector<u32>> adj{};
    std::vector<std::vector<u32>> rev_adj{};
    std::vector<u32> uniq_writers{};
    std::vector<u32> indegree{};
    std::vector<u32> ready_heap{};
    std::vector<u32> topo_order{};
    std::vector<u8> alive{};
    std::vector<u32> worklist{};
    std::vector<u32> first_use{};
    std::vector<u32> last_use{};
    std::vector<ResourceLifetime> lifetimes{};
    std::vector<AliasSlot> alias_slots{};
    std::vector<u32> alias_predecessor{};
    std::vector<u8> aliased{};
    std::vector<ResourceState> states{};
  };

  void ClearCompiledRetainingCapacity() noexcept;

  FrameGraphConfig config_{};
  std::vector<GraphResourceDesc> resources_;
  std::vector<GraphPassDesc> passes_;
  CompiledFrameGraph compiled_{};
  CompileScratch scratch_{};
  std::string last_dump_{};
  bool compiled_ok_ = false;
};

} // namespace mosaic::gfx
