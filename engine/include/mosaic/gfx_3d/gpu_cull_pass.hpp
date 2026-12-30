#pragma once

// Advanced API: may change in a minor release. See docs/reference/versioning-and-abi.md.

#include <array>
#include <cstddef>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace mosaic {
class Assets;
}
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::gfx_3d {

class CascadeShadowPass;

inline constexpr u32 kMaxHzbPyramidMips = 12u;

/// Input draw of cull.slang (48 bytes).
struct GpuCullCommand {
  /// aabb_min and aabb_max are in world space.
  glm::vec3 aabb_min{0.0f};
  u32 index_count = 0u;
  glm::vec3 aabb_max{0.0f};
  u32 first_index = 0u;
  i32 vertex_offset = 0;
  u32 first_instance = 0u;
  u32 instance_count = 1u;
  /// Bucket index in the compacted GPU-driven mode.
  u32 padding = 0u;
};
static_assert(sizeof(GpuCullCommand) == 48u,
              "GpuCullCommand must match 48-byte CullCommand layout in "
              "cull.slang.");
static_assert(offsetof(GpuCullCommand, aabb_min) == 0u);
static_assert(offsetof(GpuCullCommand, index_count) == 12u);
static_assert(offsetof(GpuCullCommand, aabb_max) == 16u);
static_assert(offsetof(GpuCullCommand, first_index) == 28u);
static_assert(offsetof(GpuCullCommand, vertex_offset) == 32u);
static_assert(offsetof(GpuCullCommand, first_instance) == 36u);
static_assert(offsetof(GpuCullCommand, instance_count) == 40u);
static_assert(offsetof(GpuCullCommand, padding) == 44u);

/// Indirect draw written by cull.slang; matches VkDrawIndexedIndirectCommand.
struct GpuIndirectDrawCommand {
  u32 index_count = 0u;
  u32 instance_count = 0u;
  u32 first_index = 0u;
  i32 vertex_offset = 0;
  u32 first_instance = 0u;
};
static_assert(sizeof(GpuIndirectDrawCommand) == 20u,
              "GpuIndirectDrawCommand must match 20-byte IndirectDrawCommand "
              "layout in cull.slang.");
static_assert(offsetof(GpuIndirectDrawCommand, index_count) == 0u);
static_assert(offsetof(GpuIndirectDrawCommand, instance_count) == 4u);
static_assert(offsetof(GpuIndirectDrawCommand, first_index) == 8u);
static_assert(offsetof(GpuIndirectDrawCommand, vertex_offset) == 12u);
static_assert(offsetof(GpuIndirectDrawCommand, first_instance) == 16u);

/// Per-object storage buffer entry read by forward_pbr.slang and depth_velocity.slang (208 bytes).
struct alignas(16) GpuObjectData {
  glm::mat4 model{1.0f};
  glm::mat4 prev_model{1.0f};
  /// rgb: albedo, a: roughness.
  glm::vec4 base_color{1.0f, 1.0f, 1.0f, 0.5f};
  /// rgb: emissive, a: strength.
  glm::vec4 emissive_color{1.0f, 1.0f, 1.0f, 0.0f};
  /// x: detail, y: metallic, z: uv_scale, w: normal_scale.
  glm::vec4 material_params{0.0f, 0.0f, 1.0f, 1.0f};
  /// x: albedo | (height << 16), y: normal, z: orm, w: emissive | (alpha_cutoff_u16 << 16).
  glm::uvec4 tex_slots{0u};
  /// x: sampler | (custom << 16), y: flags | (transparency_u16 << 16), z: lod | (tess_u8 << 8) |
  /// (displacement_u16 << 16), w: previous skinned vertex buffer slot.
  glm::uvec4 meta{0u};
};
static_assert(sizeof(GpuObjectData) == 208u, "GpuObjectData must match 208-byte shader layout.");

/// Per-instance storage buffer entry read by forward_pbr.slang, depth_velocity.slang, and
/// shadow_depth.slang (144 bytes, matches GpuInstanceData in vertex_pull.slang).
struct alignas(16) GpuInstanceData {
  glm::mat4 model{1.0f};
  glm::mat4 prev_model{1.0f};
  u32 object_index = 0u;
  u32 vertex_stream_slot = 0u;   ///< Replaces the draw's vertex buffer slot unless 0.
  u32 prev_skinned_vb_slot = 0u; ///< Last frame's skinned vertices, for motion vectors; 0: none.
  u32 flags = 0u;
};
static_assert(sizeof(GpuInstanceData) == 144u,
              "GpuInstanceData must match 144-byte shader layout in vertex_pull.slang.");
static_assert(offsetof(GpuInstanceData, model) == 0u);
static_assert(offsetof(GpuInstanceData, prev_model) == 64u);
static_assert(offsetof(GpuInstanceData, object_index) == 128u);
static_assert(offsetof(GpuInstanceData, vertex_stream_slot) == 132u);
static_assert(offsetof(GpuInstanceData, prev_skinned_vb_slot) == 136u);
static_assert(offsetof(GpuInstanceData, flags) == 140u);

/// Instance entry of a queued object whose material data is at `object_index`.
[[nodiscard]] MOSAIC_GFX_3D_API GpuInstanceData MakeGpuInstance(const RenderObject &object,
                                                                u32 object_index) noexcept;

/// Where a bucket's surviving draws go: first element in the indirect buffer and index of its draw
/// count.
struct GpuCullBucketInfo {
  u32 indirect_base = 0u;
  u32 draw_count_index = 0u;
};
static_assert(sizeof(GpuCullBucketInfo) == 8u);

/// Per-dispatch Hi-Z and bucket table data read by cull.slang (128 bytes).
struct alignas(16) GpuHzbCullInfo {
  glm::mat4 view_proj{1.0f};
  glm::vec2 hzb_base_size{0.0f, 0.0f};
  u32 mip_count = 0u;
  u32 buckets_slot = 0u;
  std::array<u32, kMaxHzbPyramidMips> mip_slots{};
};
static_assert(sizeof(GpuHzbCullInfo) == 128u);

/// Hi-Z occlusion input, normally from HzbPyramidPass::BuildCullInput. prev_view_proj is that of
/// the frame that built the pyramid.
struct GpuHzbInput {
  glm::mat4 prev_view_proj{1.0f};
  /// Size of mip 0 in pixels.
  glm::vec2 base_size{0.0f, 0.0f};
  std::array<u32, kMaxHzbPyramidMips> mip_slots{};
  u32 mip_count = 0u;
  u32 sampler_slot = 0u;
  /// False disables occlusion culling.
  bool valid = false;
};

/// Objects drawn by one indirect-count draw: they share pipeline, vertex buffer and index buffer.
struct GpuDrawBucket {
  MeshHandle mesh{};
  rhi::BufferHandle vertex_buffer{};
  rhi::BufferHandle index_buffer{};
  u32 vertex_buffer_slot = 0u;
  rhi::PipelineHandle custom_pipeline{};
  /// Main view: 0 opaque, 1 opaque double-sided, 2 transparent, 3 transparent double-sided, 4
  /// tessellated, 5 additive, 6 additive double-sided. Shadow cascades: 0 opaque, 1 alpha clip, 2
  /// alpha clip double-sided.
  u8 pipeline_variant = 0u;
  /// First draw of the bucket, in draws; max_draws follow it.
  u32 indirect_base = 0u;
  u32 max_draws = 0u;
  /// Index of the bucket's u32 in the draw count buffer.
  u32 draw_count_index = 0u;
  u32 index_count = 0u;
  /// Sum over the bucket's objects before culling.
  u64 total_indices = 0ull;
  bool is_transparent = false;
  bool has_alpha_clip = false;
  f32 sort_dist_sq = 0.0f;
};

/// Push constants of cull.slang (120 bytes).
struct GpuCullPush {
  std::array<glm::vec4, 6> planes{};
  u32 commands_slot = 0u;
  u32 draws_slot = 0u;
  u32 batch_count = 0u;
  /// Bit 0: Hi-Z test, bit 1: compaction, bits 16..31: draw count slot.
  u32 use_hzb = 0u;
  /// Low 16 bits: sampler slot, high 16 bits: GpuHzbCullInfo slot.
  u32 hzb_sampler_slot = 0u;
  /// Offset into the bucket table, used to give each shadow cascade its own buckets.
  u32 frame_slot = 0u;
};
static_assert(sizeof(GpuCullPush) == 120u,
              "GpuCullPush must match 120-byte CullPush layout in cull.slang.");
static_assert(sizeof(GpuCullPush) <= rhi::MaxPushConstants,
              "GpuCullPush exceeds RHI push constant limit.");
static_assert(offsetof(GpuCullPush, planes) == 0u);
static_assert(offsetof(GpuCullPush, commands_slot) == 96u);
static_assert(offsetof(GpuCullPush, draws_slot) == 100u);
static_assert(offsetof(GpuCullPush, batch_count) == 104u);
static_assert(offsetof(GpuCullPush, use_hzb) == 108u);
static_assert(offsetof(GpuCullPush, hzb_sampler_slot) == 112u);
static_assert(offsetof(GpuCullPush, frame_slot) == 116u);

/// The 6 normalized inward-facing planes (left, right, bottom, top, far, near) of a Reverse-Z view-
/// projection matrix. Points inside satisfy dot(plane.xyz, p) + plane.w >= 0.
[[nodiscard]] MOSAIC_GFX_3D_API std::array<glm::vec4, 6>
ExtractFrustumPlanesReverseZ(const glm::mat4 &view_proj) noexcept;

/// World-space (min, max) box of a local box under an affine transform.
[[nodiscard]] MOSAIC_GFX_3D_API std::pair<glm::vec3, glm::vec3>
TransformAabb(const glm::vec3 &local_min, const glm::vec3 &local_max,
              const glm::mat4 &model) noexcept;

/// CPU mirror of the frustum test in cull.slang: true when the box intersects or lies inside the
/// planes (conservative).
[[nodiscard]] MOSAIC_GFX_3D_API bool IsAabbVisible(const std::array<glm::vec4, 6> &planes,
                                                   const glm::vec3 &aabb_min,
                                                   const glm::vec3 &aabb_max) noexcept;

/// Creation descriptor for GpuCullPass.
struct GpuCullDesc {
  std::string_view shader_path = "assets/shaders/cull.compute";
  /// Initial capacity, non-zero; buffers grow on demand.
  u32 max_commands = 4096u;
};

/// Per-frame inputs of GpuCullPass. With a scene, the queued objects matching layer_mask are LOD-
/// selected, culled and compacted into per-bucket indirect draws. Without one, commands is culled
/// against view_proj and yields one indirect draw per command, with instance_count 0 when culled.
struct GpuCullInput {
  /// Must stay unchanged until EndFrame returns.
  const GpuScene *scene = nullptr;
  /// Copied by AddToGraph.
  std::span<const GpuCullCommand> commands{};
  glm::mat4 view_proj{1.0f};
  /// camera_pos and fovy_rad (vertical, radians) drive LOD selection and draw ordering.
  glm::vec3 camera_pos{0.0f};
  f32 fovy_rad = 1.04719755f;
  GpuHzbInput hzb{};
  u32 layer_mask = 0xFFFFFFFFu;
  /// Buffers the scene's geometry depends on, e.g. a compute-skinned vertex buffer.
  std::span<const gfx::GraphHandle> reads{};
  /// If set, receives the number of draws handed to the cull (not the survivors) while the graph
  /// executes.
  u32 *out_submitted = nullptr;
};

/// GPU frustum and Hi-Z occlusion culling into indirect draws, with per-frame buffer rings. Add it
/// at most once per frame; a second view or the shadow cascades need their own instance. The device
/// must outlive the pass, and the pass must not be moved or destroyed between AddToGraph and
/// EndFrame.
class MOSAIC_GFX_3D_API GpuCullPass {
public:
  static constexpr u32 kFramesInFlight = 3u;

  GpuCullPass() = default;
  GpuCullPass(const GpuCullPass &) = delete;
  GpuCullPass &operator=(const GpuCullPass &) = delete;
  GpuCullPass(GpuCullPass &&other) noexcept;
  GpuCullPass &operator=(GpuCullPass &&other) noexcept;
  ~GpuCullPass() noexcept;

  [[nodiscard]] static Result<GpuCullPass> Create(rhi::RhiDevice &device, const Assets &assets,
                                                  const GpuCullDesc &desc = {});

  /// Releases the pass's own GPU objects, not a caller's custom pipeline.
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return device_ != nullptr; }

  /// Culls on the GPU and returns the indirect draw buffer for depth and forward passes to read.
  /// Returns an invalid handle on a skipped frame; if the buffers cannot grow, the frame is failed.
  [[nodiscard]] gfx::GraphHandle AddToGraph(gfx::FrameBuilder &frame, const GpuCullInput &input);

  /// Caller-owned compute pipeline that takes GpuCullPush; an empty handle restores the built-in
  /// one.
  void SetCustomPipeline(rhi::PipelineHandle custom_pipeline) noexcept;

  /// The accessors below describe the last recorded cull, so use them from passes that run after
  /// it.
  [[nodiscard]] rhi::BufferHandle IndirectBuffer() const noexcept {
    return indirect_buffers_[frame_cursor_].Get();
  }
  /// The indirect buffer the next recorded cull will write.
  [[nodiscard]] rhi::BufferHandle NextIndirectBuffer() const noexcept {
    return indirect_buffers_[(frame_cursor_ + 1u) % kFramesInFlight].Get();
  }
  [[nodiscard]] rhi::BufferHandle DrawCountBuffer() const noexcept {
    return draw_count_buffers_[frame_cursor_].Get();
  }
  [[nodiscard]] rhi::BufferHandle ObjectsBuffer() const noexcept {
    return objects_ring_.Buffer(frame_cursor_);
  }
  [[nodiscard]] u32 ObjectsBindlessSlot() const noexcept {
    return objects_ring_.BindlessSlot(frame_cursor_);
  }
  [[nodiscard]] rhi::BufferHandle InstancesBuffer() const noexcept {
    return instances_ring_.Buffer(frame_cursor_);
  }
  [[nodiscard]] u32 InstancesBindlessSlot() const noexcept {
    return instances_ring_.BindlessSlot(frame_cursor_);
  }
  [[nodiscard]] rhi::BufferHandle CommandsBuffer() const noexcept {
    return commands_ring_.Buffer(frame_cursor_);
  }
  [[nodiscard]] const std::vector<GpuDrawBucket> &OpaqueBuckets() const noexcept {
    return opaque_buckets_;
  }
  [[nodiscard]] const std::vector<GpuDrawBucket> &TransparentBuckets() const noexcept {
    return transparent_buckets_;
  }
  [[nodiscard]] const std::array<std::vector<GpuDrawBucket>, 4> &CascadeBuckets() const noexcept {
    return cascade_buckets_;
  }
  [[nodiscard]] bool HasCompactedDraws() const noexcept {
    return compacted_active_ && (!opaque_buckets_.empty() || !transparent_buckets_.empty());
  }
  [[nodiscard]] bool HasCascadeDraws() const noexcept { return cascade_active_; }
  [[nodiscard]] u32 IndirectStride() const noexcept {
    return static_cast<u32>(sizeof(GpuIndirectDrawCommand));
  }
  /// Draws processed by the last cull, counted once per cascade for shadows.
  [[nodiscard]] u32 LastBatchCount() const noexcept { return last_batch_count_; }
  /// Current capacity in draws.
  [[nodiscard]] u32 MaxCommands() const noexcept { return max_commands_; }
  [[nodiscard]] rhi::PipelineHandle Pipeline() const noexcept {
    return custom_pipeline_ ? custom_pipeline_ : default_pipeline_.Get();
  }

private:
  friend class CascadeShadowPass;

  void Release(rhi::RhiDevice &device) noexcept;
  /// Full GPU-driven path: selects LODs, uploads GpuObjectData, groups objects into
  /// DrawIndexedIndirectCount buckets, zeroes the GPU counters and dispatches cull.slang.
  [[nodiscard]] Result<u32> DispatchGpuDriven(rhi::RhiDevice &device, rhi::CommandEncoder &enc,
                                              const GpuScene &scene, const glm::mat4 &view_proj,
                                              const glm::vec3 &cam_pos, f32 fovy_rad,
                                              const GpuHzbInput &hzb, u32 layer_mask,
                                              bool record_timestamp);
  /// Culls the shadow casters once per cascade frustum into per-cascade indirect slices.
  [[nodiscard]] Result<u32> DispatchShadowCascades(rhi::RhiDevice &device, rhi::CommandEncoder &enc,
                                                   const GpuScene &scene,
                                                   const CascadeShadowData &cascades,
                                                   u32 layer_mask, bool record_timestamp);
  [[nodiscard]] VoidResult DispatchCommands(rhi::RhiDevice &device, rhi::CommandEncoder &enc,
                                            std::span<const GpuCullCommand> commands,
                                            const glm::mat4 &view_proj, bool record_timestamp);
  [[nodiscard]] VoidResult EnsureCapacity(rhi::RhiDevice &device, u32 required_commands);
  /// Grows the buffers for everything queued in the scene, once per view. Call before importing
  /// NextIndirectBuffer() into a frame graph: growing replaces it.
  [[nodiscard]] VoidResult Reserve(const GpuScene &scene, u32 views);

  rhi::RhiDevice *device_ = nullptr;
  gfx::MovableHandle<rhi::ShaderHandle> shader_{};
  gfx::MovableHandle<rhi::PipelineHandle> default_pipeline_{};
  rhi::PipelineHandle custom_pipeline_{};
  gfx::UploadStorageRing<GpuCullCommand, kFramesInFlight> commands_ring_{};
  gfx::UploadStorageRing<GpuObjectData, kFramesInFlight> objects_ring_{};
  gfx::UploadStorageRing<GpuInstanceData, kFramesInFlight> instances_ring_{};
  gfx::UploadStorageRing<GpuCullBucketInfo, kFramesInFlight> buckets_ring_{};
  gfx::UploadStorageRing<GpuHzbCullInfo, kFramesInFlight> hzb_info_ring_{};
  std::array<gfx::MovableHandle<rhi::BufferHandle>, kFramesInFlight> indirect_buffers_{};
  std::array<u32, kFramesInFlight> indirect_slots_{};
  std::array<gfx::MovableHandle<rhi::BufferHandle>, kFramesInFlight> draw_count_buffers_{};
  std::array<u32, kFramesInFlight> draw_count_slots_{};
  u32 frame_cursor_ = 0u;
  u32 max_commands_ = 0u;
  u32 last_batch_count_ = 0u;
  bool compacted_active_ = false;
  bool cascade_active_ = false;
  std::vector<GpuCullCommand> scratch_commands_{};
  std::vector<GpuCullCommand> graph_commands_{};
  std::vector<GpuObjectData> scratch_objects_{};
  std::vector<GpuInstanceData> scratch_instances_{};
  std::vector<GpuCullBucketInfo> scratch_bucket_infos_{};
  std::vector<GpuDrawBucket> opaque_buckets_{};
  std::vector<GpuDrawBucket> transparent_buckets_{};
  std::array<std::vector<GpuDrawBucket>, 4> cascade_buckets_{};
  struct SortObj {
    u32 obj_idx = 0u, lod_level = 0u;
    u32 batch_idx = 0u, instance_idx = 0u;
    MeshHandle resolved_mesh{};
    const GpuMesh *mesh = nullptr;
    const GpuMaterial *mat = nullptr;
    rhi::PipelineHandle custom_pipeline{};
    u8 variant = 0u;
    bool is_transparent = false, alpha_clip = false, is_instanced = false;
    f32 dist_sq = 0.0f;
  };
  struct ShadowItem {
    u32 obj_idx = 0u;
    u32 batch_idx = 0u, instance_idx = 0u;
    const GpuMesh *mesh = nullptr;
    const GpuMaterial *mat = nullptr;
    u8 variant = 0u;
    bool is_instanced = false;
    glm::vec3 world_min{0.0f}, world_max{0.0f};
  };
  struct ShadowBaseBucket {
    u32 indirect_offset = 0u, max_draws = 0u, index_count = 0u, vb_slot = 0u;
    u8 variant = 0u;
    rhi::BufferHandle vb{}, ib{};
    u64 total_indices = 0ull;
  };
  std::vector<SortObj> scratch_sort_{};
  std::vector<ShadowItem> scratch_shadow_{};
  std::vector<ShadowBaseBucket> scratch_base_buckets_{};
};

} // namespace mosaic::gfx_3d
