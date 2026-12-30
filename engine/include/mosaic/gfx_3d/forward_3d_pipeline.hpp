#pragma once

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/gfx_3d/clustered_lighting.hpp>
#include <mosaic/gfx_3d/debug_draw.hpp>
#include <mosaic/gfx_3d/decal_pass.hpp>
#include <mosaic/gfx_3d/ecs_render_sync.hpp>
#include <mosaic/gfx_3d/gpu_cull_pass.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/gfx/hud_renderer.hpp>
#include <mosaic/gfx_3d/outline_pass.hpp>
#include <mosaic/gfx_3d/particle_3d_pass.hpp>
#include <mosaic/gfx_3d/post_process_pass.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/shader_hot_reload.hpp>
#include <mosaic/gfx_3d/render_passes.hpp>
#include <mosaic/gfx_3d/ssao_pass.hpp>
#include <mosaic/gfx_3d/water_surface_pass.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::gfx_3d {

/// Which features a Forward3DPipeline owns. A disabled feature creates no GPU resources and cannot
/// be turned on per frame.
/// Ambient occlusion reads the depth pre-pass, so Create fails for ssao without gpu_culling. Anti-
/// aliasing runs in the HDR post pass: without hdr_post, Create still succeeds and aa_mode (here
/// and per frame) is silently ignored.
struct Forward3DConfig {
  bool shadows = true;
  bool clustered_lights = true;
  /// GPU-driven draws, depth/velocity pre-pass and Hi-Z occlusion.
  bool gpu_culling = true;
  bool ssao = true;
  /// HDR scene target, bloom and tonemap; required for any anti-aliasing.
  bool hdr_post = true;
  bool sky = true;
  bool debug_draw = true;
  bool hud = true;
  /// World passes, the only features that are off by default.
  bool water = false;
  bool decals = false;
  bool outlines = false;
  bool particles_3d = false;
  /// Width and height in texels of one shadow cascade; the atlas is twice as large on each side.
  u32 csm_resolution = 1024u;
  /// Taa and Fxaa are also skipped if their shaders were not available at Create.
  AntiAliasingMode aa_mode = AntiAliasingMode::Taa;
};

/// Graph resources of the frame being built, handed to the pipeline hooks.
struct Forward3DTargets {
  /// Scene color: the HDR target, or output without hdr_post.
  gfx::GraphHandle color{};
  /// Single-sampled scene depth, Reverse-Z.
  gfx::GraphHandle depth{};
  /// What AddToGraph returns.
  gfx::GraphHandle output{};
  /// Invalid when the producing pass does not run this frame; so are velocity and
  /// ambient_occlusion.
  gfx::GraphHandle shadow_map{};
  gfx::GraphHandle velocity{};
  gfx::GraphHandle ambient_occlusion{};
  /// Post-opaque + sky scene snapshots; invalid unless snapshot is active (hdr_post && !msaa).
  gfx::GraphHandle color_snapshot{};
  gfx::GraphHandle depth_snapshot{};
  /// Planar reflection color texture when water reflection ran this frame.
  gfx::GraphHandle planar_reflection{};
  /// Name of the last pass that wrote the scene color, for PassBuilder::After.
  std::string_view last_scene_pass{};
};

/// Called during AddToGraph to add passes to the frame.
using Forward3DHook = std::function<void(gfx::FrameBuilder &, const Forward3DTargets &)>;

/// Per-frame inputs of Forward3DPipeline. The feature toggles only narrow Forward3DConfig.
struct Forward3DFrameInput {
  /// Required. Its queue is read when the graph executes, so leave it unchanged until EndFrame
  /// returns.
  const GpuScene *scene = nullptr;
  /// Unjittered perspective camera; the pipeline applies TAA jitter.
  RenderCameraDesc camera{};
  /// direction points toward the sun and must be non-zero. No shadows are rendered when the
  /// intensity is (near) zero.
  DirectionalSunDesc sun{};
  /// World space; copied by AddToGraph. Ignored without clustered lighting.
  std::span<const GpuLight> lights{};

  bool shadows = true;
  bool clustered_lights = true;
  /// Turning this off also drops the depth pre-pass, Hi-Z and SSAO for the frame.
  bool gpu_culling = true;
  bool ssao = true;
  bool sky = true;
  bool hud = true;
  /// Overrides Forward3DConfig::aa_mode with any mode; ignored without hdr_post.
  std::optional<AntiAliasingMode> aa_mode{};

  /// An object is drawn when its layer_mask shares a bit with this.
  u32 layer_mask = 0xFFFFFFFFu;
  /// The same test for shadow casters.
  u32 shadow_layer_mask = 0xFFFFFFFFu;
  /// View-space distance covered by the shadow cascades.
  f32 shadow_distance = 90.0f;
  /// Cascade split scheme, 0 (uniform) to 1 (logarithmic).
  f32 cascade_lambda = 0.55f;
  /// 0 disables fog.
  f32 fog_density = 0.0f;
  /// Used by both the lighting uniforms and the tonemapper.
  f32 exposure = 1.0f;
  SsaoSettings ssao_settings{};
  /// 0 to 1; how strongly occlusion darkens the lighting.
  f32 ssao_strength = 0.85f;
  /// Bloom, tonemap, sharpening and TAA tuning. The exposure, history, jitter, reprojection,
  /// taa_enabled and fxaa_enabled fields are set by the pipeline.
  HdrPostProcessSettings post{};
  /// A default value disables image-based lighting.
  IblInput ibl{};
  std::array<f32, 4> clear_color{0.10f, 0.14f, 0.21f, 1.0f};
  /// World-space clip plane (xyz: normal, w: offset). All zeros disables. Set here (not in
  /// edit_uniforms) so DepthVelocityPrePass and the hardware-clip fallback see it.
  glm::vec4 clip_plane{0.0f};

  /// Runs last on the frame uniforms, e.g. to set sky colors. Called during AddToGraph.
  std::function<void(FrameUniforms &)> edit_uniforms{};
  /// Buffers the scene geometry depends on, written by passes added before this call.
  std::span<const gfx::GraphHandle> geometry_reads{};
  /// Adds passes over the scene color and depth, after sky and debug lines, before post.
  Forward3DHook before_post{};
  /// Adds passes over the output, after post and before the HUD.
  Forward3DHook before_hud{};

  /// World passes, each drawn only if its Forward3DConfig flag is set. An empty span costs nothing.
  std::span<const WaterSurfaceInstance> water_surfaces{};
  std::span<const GpuDecalData> decals{};
  std::span<const OutlineObject> outline_targets{};
  std::span<const GpuParticle3D> particles_3d{};
  Particle3DBlendMode particles_3d_blend = Particle3DBlendMode::Alpha;
  bool water_planar_reflection = true;
  f32 time_sec = 0.0f;

  /// Splits ForwardPBR around a SkyDome + SceneSnapshot copy so transparent/water passes can
  /// sample opaque + sky color and depth. Ignored without hdr_post or with MSAA (0 allocations when
  /// off).
  bool capture_scene_snapshot = false;
  /// Camera cut: drop TAA history and last frame's occlusion.
  bool reset_history = false;
  /// Defaults to the swapchain backbuffer. Everything is rendered at its size, so the camera's
  /// projection needs its aspect ratio.
  gfx::GraphHandle output{};
  /// Tells the pipelines of one frame apart: it is put before the names of their passes and
  /// targets, so each needs its own, the same every frame. Hooks run inside that view.
  std::string_view target_prefix{};
};

/// Counters of the last built frame. The draw counts are complete once EndFrame returns.
struct Forward3DStats {
  GpuScene::FrameStats shadow{};
  GpuScene::FrameStats forward{};
  GpuScene::FrameStats forward_transparent{};
  u32 objects_considered = 0u;
  /// Objects handed to the GPU cull: those in the camera's frustum.
  u32 cull_submitted = 0u;
  /// Lights passed in, before the clustered pass caps them.
  u32 lights = 0u;
  u32 shadow_cascades = 0u;
  u32 water_surfaces = 0u;
  u32 decals = 0u;
  u32 outline_targets = 0u;
  u32 particles_3d = 0u;
  bool gpu_driven = false;
  bool scene_snapshot_captured = false;
  bool planar_reflection_rendered = false;

  /// Objects handed to the GPU cull, or to the CPU path. Not a visibility count: the CPU does not
  /// learn how many survive culling.
  [[nodiscard]] u32 ObjectsSubmitted() const noexcept {
    return gpu_driven ? cull_submitted : forward.submitted_objects;
  }
};

/// Owns the passes a forward 3D frame needs and wires them in one AddToGraph: clustered lights, GPU
/// cull, cascaded shadows, depth/velocity, Hi-Z, SSAO, forward PBR, sky, debug lines, HDR post with
/// TAA history, and HUD, plus the frame uniforms. Move-only. Like the passes it owns, it must not
/// be moved or destroyed between AddToGraph and EndFrame. The device must outlive it.
class MOSAIC_GFX_3D_API Forward3DPipeline {
public:
  Forward3DPipeline() = default;
  Forward3DPipeline(const Forward3DPipeline &) = delete;
  Forward3DPipeline &operator=(const Forward3DPipeline &) = delete;
  Forward3DPipeline(Forward3DPipeline &&other) noexcept;
  Forward3DPipeline &operator=(Forward3DPipeline &&other) noexcept;
  ~Forward3DPipeline() noexcept;

  /// Fails with InvalidArgument for ssao without gpu_culling, and with the underlying error if an
  /// enabled feature cannot be created.
  [[nodiscard]] static Result<Forward3DPipeline>
  Create(rhi::RhiDevice &device, const Assets &assets, const Forward3DConfig &cfg = {});
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return device_ != nullptr; }

  /// Call once per frame; several pipelines may share a frame and a scene, see
  /// Forward3DFrameInput::target_prefix. Returns the output handle, so callers can append passes
  /// after the pipeline. A skipped frame adds nothing and returns an invalid handle. Fails with
  /// InvalidArgument without a valid pipeline, scene or output, or with the error from updating the
  /// frame uniforms.
  [[nodiscard]] Result<gfx::GraphHandle> AddToGraph(gfx::FrameBuilder &frame,
                                                    const Forward3DFrameInput &in);

  /// Subscribes to the built-in shaders this configuration uses, until the pipeline is destroyed.
  /// Reloaded shaders take effect in ReloadChangedShaders. The subscriptions follow the pipeline
  /// when it moves.
  void AttachHotReload(gfx::ShaderHotReloader &reloader);
  /// Creates the passes again if a subscribed shader reloaded since the last call; false if none
  /// did. Call it between frames, after ShaderHotReloader::PollAndReload. On an error the pipeline
  /// stays as it was. Settings changed on the passes themselves, queued debug and HUD primitives,
  /// and pointers to passes are lost.
  [[nodiscard]] Result<bool> ReloadChangedShaders(const Assets &assets);

  /// Drops TAA history and occlusion data for the next frame.
  void ResetHistory() noexcept { has_history_ = false; }

  /// CPU-side batcher in world space. The pipeline never clears it, so call Clear each frame.
  /// Without the matching feature the primitives are never drawn.
  [[nodiscard]] DebugDraw &Debug() noexcept { return debug_; }
  /// Like Debug, in pixels of the output; also not cleared by the pipeline.
  [[nodiscard]] gfx::HudRenderer &Hud() noexcept { return hud_; }

  [[nodiscard]] const Forward3DConfig &Config() const noexcept { return config_; }
  [[nodiscard]] const Forward3DStats &Stats() const noexcept { return stats_; }

  /// The owned passes, for custom pipelines and shader reload; null when the feature is off.
  /// Advanced API, like the pass classes.
  [[nodiscard]] ForwardPbrPass *Pbr() noexcept { return IsValid() ? &pbr_ : nullptr; }
  [[nodiscard]] SkyDomePass *Sky() noexcept { return sky_.IsValid() ? &sky_ : nullptr; }
  [[nodiscard]] CascadeShadowPass *Shadows() noexcept {
    return shadows_.IsValid() ? &shadows_ : nullptr;
  }
  [[nodiscard]] ClusteredLightingPass *Clustered() noexcept {
    return clustered_.IsValid() ? &clustered_ : nullptr;
  }
  [[nodiscard]] GpuCullPass *Cull() noexcept { return cull_.IsValid() ? &cull_ : nullptr; }
  [[nodiscard]] SsaoPass *Ssao() noexcept { return ssao_.IsValid() ? &ssao_ : nullptr; }
  [[nodiscard]] HdrPostProcessPass *Post() noexcept { return post_.IsValid() ? &post_ : nullptr; }
  [[nodiscard]] WaterSurfacePass *Water() noexcept { return water_.IsValid() ? &water_ : nullptr; }
  [[nodiscard]] DecalPass *Decals() noexcept { return decals_.IsValid() ? &decals_ : nullptr; }
  [[nodiscard]] OutlinePass *Outlines() noexcept {
    return outlines_.IsValid() ? &outlines_ : nullptr;
  }
  [[nodiscard]] Particle3DPass *Particles3D() noexcept {
    return particles_3d_.IsValid() ? &particles_3d_ : nullptr;
  }

private:
  [[nodiscard]] VoidResult Init(rhi::RhiDevice &device, const Assets &assets,
                                const Forward3DConfig &cfg);

  rhi::RhiDevice *device_ = nullptr;
  Forward3DConfig config_{};

  std::vector<gfx::ShaderSubscription> shader_subscriptions_{};
  /// Shared with the subscriptions, so that they need no pointer to this movable object.
  std::shared_ptr<bool> shaders_changed_{};

  FrameUniformBuffer uniforms_{};
  FrameUniformBuffer reflection_uniforms_{};
  ForwardPbrPass pbr_{};
  SkyDomePass sky_{};
  CascadeShadowPass shadows_{};
  ClusteredLightingPass clustered_{};
  GpuCullPass cull_{};
  GpuCullPass shadow_cull_{};
  DepthVelocityPass depth_velocity_{};
  HzbPyramidPass hzb_{};
  SsaoPass ssao_{};
  WaterSurfacePass water_{};
  DecalPass decals_{};
  OutlinePass outlines_{};
  Particle3DPass particles_3d_{};
  HdrPostProcessPass post_{};
  DebugDraw debug_{};
  gfx::HudRenderer hud_{};

  Forward3DStats stats_{};

  /// Temporal state, advanced only by frames that were submitted.
  glm::mat4 prev_view_proj_{1.0f};
  /// RenderCameraDesc::world_origin that prev_view_proj_ is relative to.
  glm::dvec3 prev_origin_{0.0};
  bool has_history_ = false;
  bool hzb_built_ = false;
  u32 jitter_index_ = 0u;
  u32 width_ = 0u;
  u32 height_ = 0u;
};

} // namespace mosaic::gfx_3d
