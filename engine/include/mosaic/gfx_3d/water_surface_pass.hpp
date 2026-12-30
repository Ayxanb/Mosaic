#pragma once

// Advanced API: may change in a minor release. See docs/reference/versioning-and-abi.md.

#include <cstddef>
#include <string_view>

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::gfx_3d {

/// Creation descriptor for WaterSurfacePass. Pipelines and reflection targets are
/// created lazily on the first AddToGraph call that submits a water surface.
struct WaterSurfaceDesc {
  std::string_view vert_path = "assets/shaders/water_surface.vertex";
  std::string_view frag_path = "assets/shaders/water_surface.fragment";
  rhi::Format color_format = rhi::Format::R16G16B16A16_FLOAT;
  rhi::Format depth_format = rhi::Format::D32_FLOAT;
  /// Procedural grid subdivisions per axis (total quads = grid_subdivs * grid_subdivs).
  u32 grid_subdivs = 32u;
};

/// One horizontal planar water surface submitted for a frame.
struct WaterSurfaceInstance {
  /// World-space plane height (y = plane_height).
  f32 plane_height = 0.0f;
  /// World-space XZ center of the water rectangle.
  glm::vec2 center_xz{0.0f, 0.0f};
  /// World-space half-extents along X and Z.
  glm::vec2 half_extents{32.0f, 32.0f};

  /// Linear RGB colors for Beer-Lambert shallow-to-deep absorption.
  glm::vec3 shallow_color{0.10f, 0.42f, 0.48f};
  glm::vec3 deep_color{0.02f, 0.09f, 0.16f};
  /// Exponential depth absorption coefficient (1 / world units).
  f32 absorption_rate = 0.35f;

  /// Dual-scrolling procedural and Gerstner wave controls.
  f32 wave_amplitude = 0.08f;
  f32 wave_frequency = 0.45f;
  f32 wave_speed = 1.15f;
  f32 normal_strength = 0.55f;

  /// Shoreline contact foam parameters (world-space depth range).
  f32 foam_depth = 0.85f;
  f32 foam_intensity = 0.75f;

  /// Optical surface tuning.
  f32 roughness = 0.06f;
  f32 fresnel_f0 = 0.02f;
  f32 refraction_strength = 0.035f;
  f32 reflection_strength = 0.045f;

  /// Planar reflection controls (allocated only when enabled and submitted).
  bool reflection_enabled = true;
  /// Scale relative to the main color target (0.5 = half-res).
  f32 reflection_res_scale = 0.5f;
};

/// 128-byte push constant payload matching water_surface.slang.
struct alignas(16) WaterSurfacePush {
  /// xyz: world center (center_xz.x, plane_height, center_xz.y), w: half_extent_x.
  glm::vec4 world_pos_half_x{0.0f};
  /// x: half_extent_z, y: time_sec, z: wave_amplitude, w: wave_frequency.
  glm::vec4 wave_params{0.0f};
  /// x: wave_speed, y: normal_strength, z: foam_depth, w: foam_intensity.
  glm::vec4 foam_params{0.0f};
  /// rgb: shallow_color (linear), a: roughness.
  glm::vec4 shallow_color_rough{0.0f};
  /// rgb: deep_color (linear), a: absorption_rate.
  glm::vec4 deep_color_abs{0.0f};
  /// x: refraction_strength, y: reflection_strength, z: fresnel_f0, w: inv_grid_subdivs.
  glm::vec4 optical_params{0.0f};
  /// x: frame_ubo_slot, y: color_snapshot_slot, z: depth_snapshot_slot, w: reflection_tex_slot.
  glm::uvec4 slots0{0u};
  /// x: linear_clamp_sampler_slot, y: grid_subdivs, z: flags, w: reserved.
  glm::uvec4 slots1{0u};
};
static_assert(sizeof(WaterSurfacePush) == 128u,
              "WaterSurfacePush must match 128-byte water_surface.slang push layout.");
static_assert(sizeof(WaterSurfacePush) <= rhi::MaxPushConstants,
              "WaterSurfacePush exceeds RHI push constant limit.");
static_assert(offsetof(WaterSurfacePush, world_pos_half_x) == 0u);
static_assert(offsetof(WaterSurfacePush, wave_params) == 16u);
static_assert(offsetof(WaterSurfacePush, foam_params) == 32u);
static_assert(offsetof(WaterSurfacePush, shallow_color_rough) == 48u);
static_assert(offsetof(WaterSurfacePush, deep_color_abs) == 64u);
static_assert(offsetof(WaterSurfacePush, optical_params) == 80u);
static_assert(offsetof(WaterSurfacePush, slots0) == 96u);
static_assert(offsetof(WaterSurfacePush, slots1) == 112u);

inline constexpr u32 kWaterFlagHasReflection = 1u << 0u;
inline constexpr u32 kWaterFlagHasRefraction = 1u << 1u;

/// Result of ComputePlanarReflectionViewProj.
struct PlanarReflectionCamera {
  glm::mat4 view{1.0f};
  glm::mat4 view_proj{1.0f};
  glm::vec3 position{0.0f};
  /// World-space clip plane for FrameUniforms: dot(p, xyz) + w < 0 discards.
  glm::vec4 clip_plane{0.0f};
};

/// Computes reflected view, Reverse-Z view_proj, camera position, and world-space clip plane
/// for a horizontal plane y = plane_height.
[[nodiscard]] MOSAIC_GFX_3D_API PlanarReflectionCamera ComputePlanarReflectionViewProj(
    const glm::mat4 &camera_view, const glm::mat4 &camera_proj, const glm::vec3 &camera_pos,
    f32 plane_height, f32 clip_bias = 0.05f) noexcept;

/// Per-frame inputs of WaterSurfacePass.
struct WaterSurfaceInput {
  gfx::GraphHandle color_target{};
  gfx::GraphHandle depth_target{};
  /// Optional snapshots captured after opaque ForwardPBR.
  gfx::GraphHandle color_snapshot{};
  gfx::GraphHandle depth_snapshot{};
  /// Optional pre-rendered planar reflection color texture.
  gfx::GraphHandle reflection_color{};
  rhi::BoundBuffer frame_ubo{};
  const WaterSurfaceInstance *surface = nullptr;
  f32 time_sec = 0.0f;
  std::string_view pass_name = "WaterSurface";
  std::string_view after_pass{};
};

/// Renders procedural horizontal water surfaces using vertex-ID grid generation (zero vertex
/// input layout), reading color_snapshot, Reverse-Z depth_snapshot, optional planar reflection,
/// and FrameUniforms. Move-only. The device must outlive the pass.
class MOSAIC_GFX_3D_API WaterSurfacePass {
public:
  struct ReflectionTargets {
    gfx::GraphHandle color{};
    gfx::GraphHandle depth{};
  };

  WaterSurfacePass() = default;
  WaterSurfacePass(const WaterSurfacePass &) = delete;
  WaterSurfacePass &operator=(const WaterSurfacePass &) = delete;
  WaterSurfacePass(WaterSurfacePass &&other) noexcept;
  WaterSurfacePass &operator=(WaterSurfacePass &&other) noexcept;
  ~WaterSurfacePass() noexcept;

  [[nodiscard]] static Result<WaterSurfacePass> Create(rhi::RhiDevice &device, const Assets &assets,
                                                       const WaterSurfaceDesc &desc = {});
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return device_ != nullptr; }

  /// Lazy: returns color_target unchanged when frame is skipped, pass is invalid, or surface is
  /// null.
  [[nodiscard]] gfx::GraphHandle AddToGraph(gfx::FrameBuilder &frame,
                                            const WaterSurfaceInput &input);

  /// Lazily declares transient reflection targets when surface.reflection_enabled is true.
  [[nodiscard]] ReflectionTargets AcquireReflectionTargets(gfx::FrameBuilder &frame, u32 main_width,
                                                           u32 main_height,
                                                           const WaterSurfaceInstance &surface,
                                                           rhi::Format color_format) const;

private:
  [[nodiscard]] VoidResult Init(rhi::RhiDevice &device, const Assets &assets,
                                const WaterSurfaceDesc &desc);
  [[nodiscard]] VoidResult EnsurePipeline(rhi::RhiDevice &device, rhi::Format color_format,
                                          rhi::Format depth_format);
  void Release(rhi::RhiDevice &device) noexcept;

  rhi::RhiDevice *device_ = nullptr;
  WaterSurfaceDesc desc_{};
  gfx::MovableHandle<rhi::ShaderHandle> vertex_shader_{};
  gfx::MovableHandle<rhi::ShaderHandle> fragment_shader_{};
  gfx::MovableHandle<rhi::PipelineHandle> pipeline_{};
  gfx::MovableHandle<rhi::SamplerHandle> linear_clamp_sampler_{};
  u32 linear_clamp_sampler_slot_ = 0u;
  rhi::Format color_format_ = rhi::Format::UNKNOWN;
  rhi::Format depth_format_ = rhi::Format::UNKNOWN;
};

} // namespace mosaic::gfx_3d
