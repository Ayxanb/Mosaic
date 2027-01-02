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
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::gfx_3d {

/// Cluster grid: screen tiles in X and Y, logarithmic depth slices in Z. A cluster's index is z *
/// DimX * DimY + y * DimX + x, with y = 0 at the top of the screen. The shaders hard-code these
/// values.
inline constexpr u32 kClusterDimX = 16u;
inline constexpr u32 kClusterDimY = 9u;
inline constexpr u32 kClusterDimZ = 24u;
inline constexpr u32 kClusterCount = kClusterDimX * kClusterDimY * kClusterDimZ;
/// Further lights touching a cluster are dropped.
inline constexpr u32 kMaxLightsPerCluster = 64u;
/// Lights past this count are ignored, with a warning in the log.
inline constexpr u32 kMaxClusteredLights = 1024u;
inline constexpr u32 kLightBatchSize = 64u;

inline constexpr u32 kLightTypePoint = 0u;
inline constexpr u32 kLightTypeSpot = 1u;
inline constexpr u32 kLightFlagEnabled = 1u << 0u;

/// 64-byte light record read by cluster_cull.slang (in view space) and forward_pbr.slang (in world
/// space).
struct alignas(16) GpuLight {
  /// xyz: position, w: range in world units; a light with range <= 0 is ignored.
  glm::vec4 pos_range{0.0f, 0.0f, 0.0f, 1.0f};
  /// rgb: linear color, a: intensity.
  glm::vec4 color_intensity{1.0f, 1.0f, 1.0f, 1.0f};
  /// xyz: unit spot direction, w: cos(outer half-angle).
  glm::vec4 dir_cos_outer{0.0f, -1.0f, 0.0f, 0.0f};
  /// x: type, y: bits of cos(inner half-angle), z: flags, w: bits of f32 source_radius (metres).
  glm::uvec4 params{kLightTypePoint, 0u, kLightFlagEnabled, 0u};

  /// Negative range, intensity, and source_radius are clamped to 0.
  [[nodiscard]] static MOSAIC_GFX_3D_API GpuLight Point(const glm::vec3 &pos, f32 range,
                                                        const glm::vec3 &color,
                                                        f32 intensity = 1.0f,
                                                        f32 source_radius = 0.05f) noexcept;

  /// Cone half-angles are radians, with inner clamped to at most outer. dir need not be normalized;
  /// a zero dir points down.
  [[nodiscard]] static MOSAIC_GFX_3D_API GpuLight Spot(const glm::vec3 &pos, const glm::vec3 &dir,
                                                       f32 range, const glm::vec3 &color,
                                                       f32 intensity = 1.0f,
                                                       f32 inner_angle = 0.34906585f,
                                                       f32 outer_angle = 0.61086524f,
                                                       f32 source_radius = 0.05f) noexcept;
};
static_assert(sizeof(GpuLight) == 64u,
              "GpuLight must match 64-byte layout in cluster_cull.slang and "
              "forward_pbr.slang.");
static_assert(offsetof(GpuLight, pos_range) == 0u);
static_assert(offsetof(GpuLight, color_intensity) == 16u);
static_assert(offsetof(GpuLight, dir_cos_outer) == 32u);
static_assert(offsetof(GpuLight, params) == 48u);

/// View-space cluster bounds (32 bytes); w components are unused.
struct alignas(16) ClusterAabb {
  glm::vec4 min_pt{0.0f, 0.0f, 0.0f, 0.0f};
  glm::vec4 max_pt{0.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(ClusterAabb) == 32u,
              "ClusterAabb must match 32-byte layout in cluster_cull.slang.");
static_assert(offsetof(ClusterAabb, min_pt) == 0u);
static_assert(offsetof(ClusterAabb, max_pt) == 16u);

/// A cluster's range in the light index buffer (8 bytes).
struct ClusterGridEntry {
  u32 offset = 0u;
  u32 count = 0u;
};
static_assert(sizeof(ClusterGridEntry) == 8u,
              "ClusterGridEntry must match 8-byte layout in cluster_cull.slang "
              "and forward_pbr.slang.");
static_assert(offsetof(ClusterGridEntry, offset) == 0u);
static_assert(offsetof(ClusterGridEntry, count) == 4u);

/// Parameter block of cluster_cull.slang (160 bytes).
struct alignas(16) ClusterCullParams {
  glm::mat4 inv_proj{1.0f};
  glm::mat4 view{1.0f};
  /// x: z_near, y: z_far, z: viewport width, w: viewport height.
  glm::vec4 depth_viewport{0.1f, 200.0f, 1100.0f, 900.0f};
  /// xyz: grid dimensions, w: light count.
  glm::uvec4 dims_count{kClusterDimX, kClusterDimY, kClusterDimZ, 0u};
};
static_assert(sizeof(ClusterCullParams) == 160u, "ClusterCullParams must match 160-byte layout in "
                                                 "cluster_cull.slang.");
static_assert(offsetof(ClusterCullParams, inv_proj) == 0u);
static_assert(offsetof(ClusterCullParams, view) == 64u);
static_assert(offsetof(ClusterCullParams, depth_viewport) == 128u);
static_assert(offsetof(ClusterCullParams, dims_count) == 144u);

/// Push constants of cluster_cull.slang: bindless storage buffer slots. The shader does nothing if
/// any is 0.
struct ClusterCullPush {
  u32 params_slot = 0u;
  u32 lights_slot = 0u;
  u32 grid_slot = 0u;
  u32 light_indices_slot = 0u;
  u32 aabb_slot = 0u;
};
static_assert(sizeof(ClusterCullPush) == 20u, "ClusterCullPush must match 20-byte layout in "
                                              "cluster_cull.slang.");
static_assert(sizeof(ClusterCullPush) <= rhi::MaxPushConstants,
              "ClusterCullPush exceeds RHI push constant limit.");
static_assert(offsetof(ClusterCullPush, params_slot) == 0u);
static_assert(offsetof(ClusterCullPush, lights_slot) == 4u);
static_assert(offsetof(ClusterCullPush, grid_slot) == 8u);
static_assert(offsetof(ClusterCullPush, light_indices_slot) == 12u);
static_assert(offsetof(ClusterCullPush, aabb_slot) == 16u);

/// CPU mirror of the shaders' logarithmic depth slicing, for a positive view depth -view_pos.z,
/// clamped to [z_near, z_far].
[[nodiscard]] MOSAIC_GFX_3D_API u32 ComputeClusterDepthSlice(f32 linear_depth, f32 z_near,
                                                             f32 z_far,
                                                             u32 dim_z = kClusterDimZ) noexcept;

/// [near, far] view depths of a slice.
[[nodiscard]] MOSAIC_GFX_3D_API std::pair<f32, f32>
ComputeClusterSliceDepthRange(u32 slice, f32 z_near, f32 z_far, u32 dim_z = kClusterDimZ) noexcept;

/// View-space (min, max) of one cluster for a right-handed, Reverse-Z perspective projection. cy
/// counts from the top of the screen; indices are clamped to the grid.
[[nodiscard]] MOSAIC_GFX_3D_API std::pair<glm::vec3, glm::vec3>
ComputeClusterAabbViewSpace(u32 cx, u32 cy, u32 cz, const glm::mat4 &inv_proj, f32 z_near,
                            f32 z_far, u32 dim_x = kClusterDimX, u32 dim_y = kClusterDimY,
                            u32 dim_z = kClusterDimZ) noexcept;

/// All kClusterCount bounds at once, in cluster index order.
MOSAIC_GFX_3D_API void
ComputeClusterAabbsViewSpace(const glm::mat4 &inv_proj, f32 z_near, f32 z_far,
                             std::span<ClusterAabb, kClusterCount> out_aabbs) noexcept;

/// Copy of a world-space light with its position (and spot direction) in view space. The range is
/// not scaled, so view must be rigid.
[[nodiscard]] MOSAIC_GFX_3D_API GpuLight TransformLightToViewSpace(const GpuLight &light,
                                                                   const glm::mat4 &view) noexcept;

/// CPU mirror of the culling test in cluster_cull.slang. light is in world space, the box in view
/// space. Conservative for spot lights; false for disabled or zero-range lights.
[[nodiscard]] MOSAIC_GFX_3D_API bool
TestLightAgainstClusterAabb(const GpuLight &light, const glm::mat4 &view, const glm::vec3 &aabb_min,
                            const glm::vec3 &aabb_max) noexcept;

/// Creation descriptor for ClusteredLightingPass.
struct ClusteredLightingDesc {
  /// Resolved through Assets.
  std::string_view shader_path = "assets/shaders/cluster_cull.compute";
};

/// Per-frame inputs of ClusteredLightingPass.
struct ClusteredLightingInput {
  /// World space; copied by AddToGraph.
  std::span<const GpuLight> lights{};
  glm::mat4 view{1.0f};
  /// Unjittered perspective projection.
  glm::mat4 proj{1.0f};
  f32 near_z = 0.1f;
  f32 far_z = 200.0f;
};

/// Clustered light culling on the GPU over a kClusterDimX x kClusterDimY x kClusterDimZ grid.
/// Cluster bounds are recomputed only when the projection, depth range or frame size changes. The
/// grid and index buffers are made readable by fragment shaders. The device must outlive the pass,
/// and the pass must not be moved or destroyed between AddToGraph and EndFrame.
class MOSAIC_GFX_3D_API ClusteredLightingPass {
public:
  static constexpr u32 kFramesInFlight = 3u;

  ClusteredLightingPass() = default;
  ClusteredLightingPass(const ClusteredLightingPass &) = delete;
  ClusteredLightingPass &operator=(const ClusteredLightingPass &) = delete;
  ClusteredLightingPass(ClusteredLightingPass &&other) noexcept;
  ClusteredLightingPass &operator=(ClusteredLightingPass &&other) noexcept;
  ~ClusteredLightingPass() noexcept;

  [[nodiscard]] static Result<ClusteredLightingPass>
  Create(rhi::RhiDevice &device, const Assets &assets, const ClusteredLightingDesc &desc = {});

  /// Releases the pass's own GPU objects, not a caller's custom pipeline.
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return device_ != nullptr; }

  /// Caller-owned compute pipeline that takes ClusterCullPush; an empty handle restores the built-
  /// in one.
  void SetCustomPipeline(rhi::PipelineHandle custom_pipeline) noexcept;

  /// Call once per frame. Culls the lights into the cluster grid and returns the grid buffer, or an
  /// invalid handle on a skipped frame. The next ring slot is claimed immediately, so
  /// LightsBufferSlot() already names this frame's buffer when FrameUniforms are filled.
  [[nodiscard]] gfx::GraphHandle AddToGraph(gfx::FrameBuilder &frame,
                                            const ClusteredLightingInput &input);

  /// Bindless slot of this frame's world-space lights.
  [[nodiscard]] u32 LightsBufferSlot() const noexcept { return lights_slots_[frame_cursor_]; }
  [[nodiscard]] u32 ViewLightsBufferSlot() const noexcept {
    return view_lights_slots_[frame_cursor_];
  }
  [[nodiscard]] u32 AabbBufferSlot() const noexcept { return cluster_aabb_slots_[frame_cursor_]; }
  [[nodiscard]] u32 GridBufferSlot() const noexcept { return grid_slot_; }
  [[nodiscard]] rhi::BufferHandle GridBuffer() const noexcept { return grid_buf_; }
  [[nodiscard]] u32 IndicesBufferSlot() const noexcept { return indices_slot_; }
  /// Lights uploaded by the last recorded pass, after the cap; set while the graph executes.
  [[nodiscard]] u32 LightCount() const noexcept { return light_count_; }
  [[nodiscard]] u64 AabbRebuildCount() const noexcept { return aabb_rebuild_count_; }
  [[nodiscard]] rhi::PipelineHandle Pipeline() const noexcept {
    return custom_pipeline_ ? custom_pipeline_ : default_pipeline_;
  }

private:
  void Release(rhi::RhiDevice &device) noexcept;

  /// Waits on the fence of the ring slot at frame_cursor_, uploads into it, and
  /// records cluster culling. Callers advance frame_cursor_ first.
  [[nodiscard]] VoidResult RecordSlot(rhi::RhiDevice &device, rhi::CommandEncoder &enc,
                                      std::span<const GpuLight> lights, const glm::mat4 &view,
                                      const glm::mat4 &proj, f32 z_near, f32 z_far, u32 viewport_w,
                                      u32 viewport_h, bool record_timestamp);

  rhi::RhiDevice *device_ = nullptr;
  rhi::ShaderHandle shader_{};
  rhi::PipelineHandle default_pipeline_{};
  rhi::PipelineHandle custom_pipeline_{};
  std::array<rhi::BufferHandle, kFramesInFlight> params_bufs_{};
  std::array<rhi::BufferHandle, kFramesInFlight> lights_bufs_{};
  std::array<rhi::BufferHandle, kFramesInFlight> view_lights_bufs_{};
  std::array<rhi::BufferHandle, kFramesInFlight> cluster_aabb_bufs_{};
  rhi::BufferHandle grid_buf_{};
  rhi::BufferHandle indices_buf_{};
  std::array<u32, kFramesInFlight> params_slots_{};
  std::array<u32, kFramesInFlight> lights_slots_{};
  std::array<u32, kFramesInFlight> view_lights_slots_{};
  std::array<u32, kFramesInFlight> cluster_aabb_slots_{};
  std::array<u64, kFramesInFlight> aabb_slot_generations_{};
  std::array<rhi::TimelinePoint, kFramesInFlight> slot_fences_{};
  u32 frame_cursor_ = 0u;
  u32 grid_slot_ = 0u;
  u32 indices_slot_ = 0u;
  u32 light_count_ = 0u;
  glm::mat4 cached_proj_{0.0f};
  glm::mat4 cached_inv_proj_{1.0f};
  f32 cached_z_near_ = 0.0f;
  f32 cached_z_far_ = 0.0f;
  u32 cached_viewport_w_ = 0u;
  u32 cached_viewport_h_ = 0u;
  bool aabb_cache_valid_ = false;
  u64 aabb_generation_ = 0u;
  u64 aabb_rebuild_count_ = 0u;
  std::vector<ClusterAabb> cached_aabbs_{};
  std::vector<GpuLight> graph_lights_{};
};

} // namespace mosaic::gfx_3d
