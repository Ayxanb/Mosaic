#pragma once

/* Shared state, components, presets, and module declarations for Mosaic TPS Sample. */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <mosaic/ai/crowd_agent.hpp>
#include <mosaic/ai/module.hpp>
#include <mosaic/anim_physics/module.hpp>
#include <mosaic/anim_physics/ragdoll.hpp>
#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/animation/animation_system.hpp>
#include <mosaic/animation/components.hpp>
#include <mosaic/animation/foot_placement.hpp>
#include <mosaic/animation/ik.hpp>
#include <mosaic/animation/locomotion.hpp>
#include <mosaic/animation/module.hpp>
#include <mosaic/animation/montage.hpp>
#include <mosaic/animation/skinning.hpp>
#include <mosaic/app/runtime_host.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/audio/audio_runtime.hpp>
#include <mosaic/audio/components.hpp>
#include <mosaic/audio/module.hpp>
#include <mosaic/core/profiler.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/ecs/system.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_3d/forward_3d_pipeline.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx_3d/ecs_render_sync.hpp>
#include <mosaic/gfx/frame_capture.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/gfx/texture_utils.hpp>
#include <mosaic/input/actions.hpp>
#include <mosaic/input/module.hpp>
#include <mosaic/modules/module.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/module.hpp>
#include <mosaic/physics/physics_events.hpp>
#include <mosaic/physics/scene.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/platform/window.hpp>
#include <mosaic/rhi/renderdoc_hook.hpp>
#include <mosaic/rhi/rhi_device.hpp>
#include <mosaic/stats/frame_stats.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>

#if defined(MOSAIC_HAS_ANIM_GFX) && MOSAIC_HAS_ANIM_GFX
#include <mosaic/anim_gfx/gpu_skinning_runtime.hpp>
#endif

namespace tps_sample {

constexpr f32 kPlayerEyeOffset = 0.62f;
constexpr f32 kWalkSpeed = 1.8f;
constexpr f32 kSprintSpeed = 6.2f;
constexpr f32 kJumpSpeed = 4.6f;
constexpr f32 kJumpBufferWindowSec = 0.12f;
constexpr f32 kMouseSensitivity = 0.0022f;
constexpr u8 kSeeThroughLayer = 7u; /* collision layer that the camera arm ignores */
/* Character meshes (Mixamo and the built-in mannequin) are modelled facing +Z;
   this turns them to the engine's -Z forward at yaw zero. */
constexpr f32 kCharacterModelYawOffset = std::numbers::pi_v<f32>;
constexpr glm::vec3 kPlayerSpawnPos{0.0f, 2.55f, 40.5f};

struct ShowcaseViewpoint {
  const char *name;
  glm::vec3 pos;
  f32 yaw;
  f32 pitch;
};

/* Curated P-key showcase viewpoints verified against cam_fwd =
   {-sin(yaw)*cos(pitch), sin(pitch), -cos(yaw)*cos(pitch)} and
   Golden Hour sun_dir = {0.7306, 0.3746, 0.5708} (yaw -2.234, pitch +0.384). */
constexpr std::array<ShowcaseViewpoint, 5> kShowcaseViewpoints = {{
    {"SOUTH TERRACE", kPlayerSpawnPos, 0.0f, -0.14f},
    {"VOLUMETRIC SANCTUARY", {-30.2f, 1.35f, 27.8f}, -2.18f, 0.16f},
    {"SUN FLARE VISTA", {-4.2f, 1.15f, 25.5f}, -2.234f, 0.384f},
    {"TESSELLATED PLAZA", {0.0f, 1.15f, 18.0f}, 0.0f, -0.12f},
    {"PBR GALLERY", {-31.0f, 1.15f, 15.0f}, 0.0f, 0.06f},
}};
constexpr f32 kBoostPadImpulseY = 30.0f;
constexpr u32 kBoostPadCount = 3u;
constexpr u32 kPendulumCount = 2u;
constexpr u32 kMaxProjectiles = 18u;
constexpr u32 kCsmCascadeResolution = 2048u;
constexpr f32 kCameraNearZ = 0.10f;
constexpr f32 kCameraFarZ = 300.0f;
constexpr f32 kDefaultShadowDistance = 115.0f;
constexpr u32 kSentinelCount = 12u;
constexpr f32 kSentinelHeight = 1.15f;
constexpr f32 kSentinelStandoff = 3.5f;
constexpr f32 kSentinelPatrolSpeed = 2.8f;
constexpr f32 kSentinelChaseSpeed = 4.8f;
constexpr f32 kPlayerNoiseRadius = 15.0f;
constexpr f32 kArenaClampBound = 45.5f;
constexpr f32 kPendulumLaunchInterval = 2.8f;
constexpr f32 kFloorTessellationFactor = 8.0f;
constexpr f32 kFloorDisplacementScale = 0.075f;
constexpr f32 kPanelParallaxScale = 0.032f;
constexpr f32 kGridParallaxScale = 0.022f;
constexpr f32 kMetalParallaxScale = 0.016f;
constexpr std::array<glm::vec3, kPendulumCount> kPendulumAnchors = {{
    {-4.5f, 7.15f, 2.0f},
    {4.5f, 7.15f, 2.0f},
}};

enum class MeshKind : u8 {
  Box = 0,
  Sphere = 1,
  Cylinder = 2,
  TessFloor = 3,
};

enum class SurfaceMaterialKind : u8 {
  None = 0,
  Grid = 1,
  Panel = 2,
  BrushedMetal = 3,
};

struct PbrTextureSet {
  mosaic::gfx::GpuTexture2D albedo{};
  mosaic::gfx::GpuTexture2D normal{};
  mosaic::gfx::GpuTexture2D orm{};
  mosaic::gfx::GpuTexture2D height{};
  bool ready = false;

  void Destroy(mosaic::rhi::RhiDevice &rhi) noexcept {
    mosaic::gfx::DestroyTexture2D(rhi, albedo);
    mosaic::gfx::DestroyTexture2D(rhi, normal);
    mosaic::gfx::DestroyTexture2D(rhi, orm);
    mosaic::gfx::DestroyTexture2D(rhi, height);
    ready = false;
  }
};

/* Synthesizes dedicated high-contrast 256x256 grayscale heightmaps (packed in
   RGBA8) tailored to each procedural PBR surface so Hardware Tessellation and
   Steep POM have crisp geometric relief without aliasing. */

struct AtmospherePreset {
  glm::vec3 sun_dir{0.45f, 0.72f, 0.52f};
  f32 sun_intensity = 3.2f;
  glm::vec3 sun_color{1.0f, 0.95f, 0.88f};
  f32 exposure = 1.0f;
  glm::vec3 sky_zenith{0.18f, 0.42f, 0.85f};
  f32 ambient_intensity = 0.50f;
  glm::vec3 sky_horizon{0.76f, 0.82f, 0.90f};
  f32 fog_density = 0.004f;
  f32 fog_height_falloff = 0.14f;
  glm::vec3 ground_color{0.22f, 0.20f, 0.17f};
  f32 fog_start = 22.0f;
};

struct LightingPreset {
  const char *name;
  AtmospherePreset atmosphere;
  f32 bloom_intensity;
  f32 ssao_strength;
  f32 arch_key_scale;
  f32 arch_accent_scale;
  glm::vec3 warm_accent;
  glm::vec3 cool_accent;
  glm::vec3 hero_rim_accent;
  bool enable_cyber_ring;
};

constexpr u32 kLightingPresetCount = 4u;

extern const std::array<LightingPreset, kLightingPresetCount> kLightingPresets;

struct RenderVisual {
  MeshKind mesh = MeshKind::Box;
  SurfaceMaterialKind surface = SurfaceMaterialKind::Grid;
  glm::vec4 color{0.75f, 0.78f, 0.82f, 0.65f}; /* rgb: albedo, a: roughness */
  f32 alpha = 1.0f;
  f32 grid_scale = 0.0f;
  f32 uv_scale = 1.0f;
  f32 normal_scale = 1.0f;
  f32 metallic = 0.05f;
  f32 emissive_strength = 0.0f;
  glm::vec3 emissive_color{1.0f};
  mosaic::gfx::MaterialBlendMode blend_mode = mosaic::gfx::MaterialBlendMode::Opaque;
  bool double_sided = false;
  bool casts_shadow = true;
  bool blocks_camera = true; /* read when the arena is spawned */
  bool allow_tessellation = false;
  bool allow_parallax = true;
  f32 hit_flash = 0.0f;
  bool is_crate = false;
  bool is_projectile = false;
  bool is_beacon = false;
  bool is_boost_pad = false;
  bool is_target = false;
  bool is_sentinel = false;
  bool was_flashing = false;
  mosaic::gfx_3d::MaterialHandle cached_mat{};
};

struct ProjectileComponent {
  glm::vec3 pending_velocity{0.0f};
  glm::vec3 glow_color{0.18f, 0.92f, 1.0f};
  bool launched = false;
  f32 age = 0.0f;
};

struct SentinelBotComponent {
  std::array<glm::vec3, 3> waypoints{};
  u32 current_waypoint = 0u;
  glm::vec3 spawn_pos{0.0f};
  f32 scatter_timer = 0.0f;
  glm::vec3 scatter_dir{0.0f};
  f32 hover_phase = 0.0f;
  bool alerted = false;
};

struct TracerRecord {
  glm::vec3 start{0.0f};
  glm::vec3 end{0.0f};
  glm::vec3 hit_normal{0.0f, 1.0f, 0.0f};
  bool has_hit = false;
  f32 remaining = 0.0f;
};

struct MixamoCharacter {
  bool loaded = false;
  mosaic::assets::LoadedMesh bind_mesh;
  std::vector<mosaic::assets::MeshVertex> skinned_verts;
  f32 auto_scale = 1.0f;
  f32 ground_offset_y = 0.0f;
  glm::vec3 aabb_min{-0.5f, 0.0f, -0.5f};
  glm::vec3 aabb_max{0.5f, 1.8f, 0.5f};
  u32 clip_count = 0u;
  u32 head_joint_index = U32_MAX;
  glm::vec4 base_color{0.78f, 0.82f, 0.88f, 1.0f};
  f32 metallic = 0.08f;
  f32 roughness = 0.50f;
  PbrTextureSet embedded_pbr{};
  std::string status_label = "MANNEQUIN - DROP MIXAMO IN ASSETS/MIXAMO";
};

struct BoostPadHandles {
  mosaic::ecs::Entity trigger = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity visual = mosaic::ecs::InvalidEntity;
  glm::vec3 pos{0.0f};
  f32 launch_vy = 11.5f;
};

struct ArenaHandles {
  mosaic::ecs::Entity player = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity reactor_core = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity spire_beacon = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity spire_ring_outer = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity spire_ring_mid = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity spire_ring_inner = mosaic::ecs::InvalidEntity;
  std::array<BoostPadHandles, kBoostPadCount> boost_pads{};
  std::array<mosaic::ecs::Entity, kPendulumCount> pendulums = {
      mosaic::ecs::InvalidEntity,
      mosaic::ecs::InvalidEntity,
  };
};

std::vector<u8> GenerateSurfaceHeightMap(SurfaceMaterialKind kind, u32 size = 256u);
const char *AntiAliasingLabel(mosaic::gfx_3d::AntiAliasingMode mode) noexcept;
mosaic::gfx_3d::AntiAliasingMode
NextAntiAliasingMode(mosaic::gfx_3d::AntiAliasingMode mode) noexcept;
mosaic::gfx::ProceduralSkyIblDesc MakeIblDesc(const LightingPreset &preset);
mosaic::animation::AnimGraphAsset BuildTpsLocomotionGraph(f32 walk_speed, f32 sprint_speed);
std::string ResolveContentDir(const char *argv0, std::string_view subdir);
bool TryLoadMixamoCharacter(const mosaic::Assets &assets, MixamoCharacter &out,
                            std::vector<mosaic::assets::AnimationClip> &out_clips);
void SkinMixamoVertices(const mosaic::assets::LoadedMesh &bind_mesh,
                        const std::vector<glm::mat4> &palette,
                        std::vector<mosaic::assets::MeshVertex> &out_verts);
f32 WrapAngleRad(f32 a);
void DrawHitmarker(mosaic::gfx::HudRenderer &hud, f32 cx, f32 cy, f32 size, const glm::vec4 &col);
mosaic::ecs::Entity SpawnStaticBox(mosaic::ecs::World &world, const glm::vec3 &pos,
                                   const glm::vec3 &size, const glm::quat &rot,
                                   const glm::vec4 &color, f32 grid_scale,
                                   SurfaceMaterialKind surface = SurfaceMaterialKind::Grid,
                                   f32 metallic = 0.06f, f32 emissive_strength = 0.0f,
                                   const glm::vec3 &emissive_color = {1.0f, 1.0f, 1.0f},
                                   bool casts_shadow = true);
mosaic::ecs::Entity SpawnStaticCylinder(mosaic::ecs::World &world, const glm::vec3 &pos,
                                        const glm::vec3 &size, const glm::vec4 &color, f32 uv_scale,
                                        SurfaceMaterialKind surface, f32 metallic);
mosaic::ecs::Entity SpawnEnergyBarrier(mosaic::ecs::World &world, const glm::vec3 &pos,
                                       const glm::vec3 &size, const glm::quat &rot,
                                       const glm::vec3 &tint = {0.18f, 0.84f, 0.98f},
                                       f32 alpha = 0.28f, f32 emissive = 0.55f,
                                       bool solid_collider = true);
mosaic::ecs::Entity SpawnDynamicCrate(mosaic::ecs::World &world, const glm::vec3 &pos, f32 size,
                                      const glm::vec4 &color);
BoostPadHandles SpawnBoostPad(mosaic::ecs::World &world, const glm::vec3 &pad_pos,
                              const glm::vec3 &sensor_pos, f32 launch_vy);
void SpawnTargetPedestal(mosaic::ecs::World &world, const glm::vec3 &base_pos);
mosaic::ecs::Entity SpawnLightingBall(mosaic::ecs::World &world,
                                      std::vector<mosaic::ecs::Entity> &projectiles,
                                      const glm::vec3 &pos, const glm::vec3 &vel,
                                      const glm::vec3 &glow_color);
mosaic::ecs::Entity SpawnSentinelBot(mosaic::ecs::World &world,
                                     const std::array<glm::vec3, 3> &waypoints, f32 hover_offset);
ArenaHandles SpawnArenaAndPlayer(mosaic::ecs::World &world, mosaic::gfx_3d::MeshHandle sphere_mesh,
                                 mosaic::gfx_3d::MaterialHandle pendulum_material);

struct TpsSampleState {
  const char *argv0 = nullptr;
  mosaic::gfx::ScreenshotOption screenshot{};

  mosaic::rhi::RenderDocHook renderdoc{};
  mosaic::ModuleManager module_manager{};
  mosaic::Assets assets{};
  std::unique_ptr<mosaic::rhi::RhiDevice> rhi{};
  mosaic::gfx::RenderContext render_ctx{};
  mosaic::gfx_3d::GpuScene gpu_scene{};
  mosaic::gfx::StagingUploader uploader{};
  mosaic::gfx_3d::Forward3DPipeline pipeline{};
  glm::uvec4 active_ibl_slots{0u};
  u32 last_draw_calls = 0u;
  u32 last_triangles = 0u;

  PbrTextureSet grid_pbr{};
  PbrTextureSet panel_pbr{};
  PbrTextureSet metal_pbr{};
  mosaic::rhi::SamplerHandle pbr_repeat_sampler{};
  u32 pbr_repeat_sampler_slot = 0u;
  bool has_pbr_repeat_sampler = false;

  std::array<mosaic::gfx::ProceduralIblResources, kLightingPresetCount> preset_ibls{};
  std::array<bool, kLightingPresetCount> preset_ibl_ready{};
  u32 active_lighting_preset = 0u;
  bool sun_orbit_enabled = false;
  f32 sun_orbit_angle = 0.90f;

  mosaic::gfx_3d::MeshHandle box_mesh{};
  mosaic::gfx_3d::MeshHandle sphere_mesh{};
  mosaic::gfx_3d::MeshHandle cylinder_mesh{};
  mosaic::gfx_3d::MeshHandle tess_floor_mesh{};
  mosaic::gfx_3d::MaterialHandle pendulum_material{};
  u32 jump_action_id = mosaic::input::kInvalidId;

  mosaic::ecs::EcsRuntime ecs_runtime{};
  /* Owned by the active modules; valid from RunOnInit to RunOnShutdown. */
  mosaic::physics::Scene *physics_scene = nullptr;
  mosaic::audio::Runtime *audio_runtime = nullptr;
  mosaic::input::ActionMap *actions = nullptr;

  mosaic::ecs::Entity player_entity = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity listener_entity = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity reactor_core_entity = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity spire_beacon_entity = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity spire_ring_outer = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity spire_ring_mid = mosaic::ecs::InvalidEntity;
  mosaic::ecs::Entity spire_ring_inner = mosaic::ecs::InvalidEntity;
  std::array<BoostPadHandles, kBoostPadCount> boost_pads{};
  std::array<mosaic::ecs::Entity, kPendulumCount> pendulums = {
      mosaic::ecs::InvalidEntity,
      mosaic::ecs::InvalidEntity,
  };

  MixamoCharacter mixamo{};
  std::vector<mosaic::assets::AnimationClip> mixamo_clips{};
  bool using_gpu_skinning = false;
  mosaic::gfx_3d::MeshHandle mixamo_mesh{}; /* only when skinning on the CPU */
  glm::mat4 prev_char_model{1.0f};
  bool has_prev_char_model = false;
#if defined(MOSAIC_HAS_ANIM_GFX) && MOSAIC_HAS_ANIM_GFX
  mosaic::anim_gfx::GpuSkinningPass skinning_pass{};
  mosaic::anim_gfx::GpuSkinnedMesh gpu_skinned_mesh{};
#endif

  std::shared_ptr<const mosaic::animation::AnimGraphDef> loco_graph_def{};
  std::vector<glm::mat4> skin_palette_copy{};
  bool skin_palette_dirty = false;
  f32 head_aim_weight = 0.45f; /* fades in again after a ragdoll */

  /* Third-person gameplay, camera, and showcase toggle state */
  f32 cam_yaw = 0.0f;
  f32 cam_pitch = -0.14f;
  f32 char_yaw = std::numbers::pi_v<f32>; /* facing the camera at spawn */
  f32 cam_dist = 4.2f;
  f32 target_cam_dist = 4.2f;
  f32 current_arm_dist = 4.2f;
  f32 pivot_height = 0.88f;
  f32 bob_phase = 0.0f;
  f32 recoil = 0.0f;
  f32 hitmarker_timer = 0.0f;
  f32 eye_height = kPlayerEyeOffset;
  f32 landing_kick = 0.0f;
  bool was_grounded = true;
  bool is_moving = false;
  bool sprinting = false;
  bool char_grounded = true;
  bool char_crouching = false;
  glm::vec3 player_pos{kPlayerSpawnPos};
  glm::vec3 char_vel{0.0f};
  f32 feet_y = 1.65f;
  glm::vec3 cam_pos{0.0f, 3.6f, 44.5f};
  glm::vec3 cam_fwd{0.0f, 0.0f, -1.0f};
  glm::vec3 cam_up{0.0f, 1.0f, 0.0f};

  u32 score = 0u;
  u32 boost_hits = 0u;
  u32 alerted_sentinel_count = 0u;
  f32 player_noise_timer = 0.0f;
  std::array<f32, kPendulumCount> pendulum_nudge_timers = {0.0f, 0.0f};
  std::array<f32, kPendulumCount> pendulum_nudge_signs = {1.0f, -1.0f};
  std::array<f32, kPendulumCount> pendulum_launch_timers = {0.0f, 1.4f};
  u32 pendulum_launch_index = 0u;
  bool player_in_boost_zone = false;
  f32 boost_zone_timer = 0.0f;

  /* Full-showcase rendering feature toggles (all opt-in from game code) */
  bool debug_draw_enabled = false;
  bool bloom_enabled = true;
  bool clustered_lights_enabled = true;
  bool ssao_enabled = true;
  bool gpu_culling_enabled = true;
  bool ibl_enabled = true;
  u32 active_viewpoint = 0u;
  bool tessellation_enabled = true;
  bool parallax_enabled = true;
  mosaic::gfx_3d::AntiAliasingMode aa_mode = mosaic::gfx_3d::AntiAliasingMode::Taa;
  u32 csm_resolution = 1024u;
  f32 cas_sharpness = 0.35f;
  bool show_hud = true;

  f32 elapsed_time = 0.0f;
  f32 fps_accum_time = 0.0f;
  u32 fps_accum_frames = 0u;
  f32 smoothed_fps = 60.0f;

  f64 gpu_skin_ms = 0.0;
  f64 gpu_cull_ms = 0.0;
  f64 gpu_shadow_ms = 0.0;
  f64 gpu_cluster_ms = 0.0;
  f64 gpu_pbr_ms = 0.0;
  f64 gpu_ssao_ms = 0.0;
  f64 gpu_bloom_ms = 0.0;
  f64 gpu_taa_ms = 0.0;
  f64 gpu_postfx_ms = 0.0;

  bool cpu_profile_frame_open = false;
  mosaic::stats::FrameTimeHistory frame_time_history{};
  mosaic::stats::FrameTimePercentiles frame_percentiles{};
  std::string last_notify_name{};
  f32 notify_banner_timer = 0.0f;

  std::vector<TracerRecord> tracers{};
  std::vector<mosaic::ecs::Entity> projectiles{};
  std::vector<mosaic::gfx_3d::MaterialHandle> material_pool{};
  u32 material_cursor = 0u;
  std::vector<mosaic::gfx_3d::MaterialHandle> dynamic_mat_pool{};
  u32 dynamic_mat_cursor = 0u;
  bool materials_dirty = true;
  std::vector<mosaic::gfx_3d::GpuLight> static_lights{};
  std::vector<mosaic::gfx_3d::GpuLight> frame_lights{};
  u32 cached_light_preset = U32_MAX;

  void BindActivePresetIbl() {
    const u32 idx = active_lighting_preset % kLightingPresetCount;
    if (preset_ibl_ready[idx]) {
      const auto &ibl = preset_ibls[idx];
      active_ibl_slots = glm::uvec4(ibl.env_cubemap.bindless_slot, ibl.brdf_lut.bindless_slot,
                                    ibl.env_cubemap.mip_levels, ibl.sampler_bindless);
    }
  }

  /* Where the character mesh is drawn relative to the player entity, whose origin is the middle of
     the capsule and which does not turn. */
  glm::mat4 CharacterMeshToEntity() const {
    glm::mat4 mesh = glm::translate(
        glm::mat4(1.0f), glm::vec3(0.0f, feet_y + mixamo.ground_offset_y - player_pos.y, 0.0f));
    mesh = glm::rotate(mesh, char_yaw + kCharacterModelYawOffset, glm::vec3(0.0f, 1.0f, 0.0f));
    return glm::scale(mesh, glm::vec3(mixamo.auto_scale));
  }
  glm::mat4 CharacterModel() const {
    return glm::translate(glm::mat4(1.0f), player_pos) * CharacterMeshToEntity();
  }

  void ApplyArenaHandles(const ArenaHandles &arena) {
    player_entity = arena.player;
    reactor_core_entity = arena.reactor_core;
    spire_beacon_entity = arena.spire_beacon;
    spire_ring_outer = arena.spire_ring_outer;
    spire_ring_mid = arena.spire_ring_mid;
    spire_ring_inner = arena.spire_ring_inner;
    boost_pads = arena.boost_pads;
    pendulums = arena.pendulums;
  }

  mosaic::gfx_3d::MaterialHandle AllocDynamicMaterial(const mosaic::gfx_3d::GpuMaterial &mat) {
    if (dynamic_mat_cursor < dynamic_mat_pool.size()) {
      const mosaic::gfx_3d::MaterialHandle id = dynamic_mat_pool[dynamic_mat_cursor++];
      (void)gpu_scene.UpdateMaterial(id, mat);
      return id;
    }
    auto id_res = gpu_scene.CreateMaterial(mat);
    if (!id_res) {
      return {};
    }
    dynamic_mat_pool.push_back(*id_res);
    ++dynamic_mat_cursor;
    return *id_res;
  }

  mosaic::gfx_3d::MaterialHandle AllocMaterial(const mosaic::gfx_3d::GpuMaterial &mat) {
    if (material_cursor < material_pool.size()) {
      const mosaic::gfx_3d::MaterialHandle id = material_pool[material_cursor++];
      (void)gpu_scene.UpdateMaterial(id, mat);
      return id;
    }
    auto id_res = gpu_scene.CreateMaterial(mat);
    if (!id_res) {
      return {};
    }
    material_pool.push_back(*id_res);
    ++material_cursor;
    return *id_res;
  }

  void AttachPlayerAnim(mosaic::ecs::World &world, mosaic::ecs::Entity pe) {
    auto &loco = world.Add<mosaic::animation::LocomotionComponent>(pe);
    loco.speed_damp_rate = 10.0f;
    loco.facing_yaw = char_yaw;
    loco.target_yaw = char_yaw;
    loco.reference_run_speed = kSprintSpeed;

    if (mixamo.loaded && mixamo.bind_mesh.skeleton.has_value() && loco_graph_def != nullptr) {
      auto &skel_c = world.Add<mosaic::ecs::SkeletonComponent>(pe);
      skel_c.skeleton = *mixamo.bind_mesh.skeleton;
      skel_c.mesh_to_entity = CharacterMeshToEntity();

      auto &anim_c = world.Add<mosaic::ecs::AnimatorComponent>(pe);
      anim_c.clips = mixamo_clips;
      anim_c.playing = true;
      anim_c.looping = true;

      auto &ag_c = world.Add<mosaic::ecs::AnimationGraphComponent>(pe);
      ag_c.def = loco_graph_def;
      ag_c.context.Init(*loco_graph_def);
      ag_c.loaded = true;

      const f32 step_height = world.Get<mosaic::ecs::CharacterControllerComponent>(pe).step_height;
      world.Add<mosaic::ecs::FootPlacementComponent>(pe).reach = step_height;
      world.Add<mosaic::ecs::RagdollComponent>(pe).layer = kSeeThroughLayer;
    }
  }
};

void BuildArenaLights(TpsSampleState &state, const mosaic::ecs::World &world,
                      const LightingPreset &preset,
                      std::vector<mosaic::gfx_3d::GpuLight> &out_lights);
/* Requires the AI module, whose systems these are ordered against. */
mosaic::VoidResult RegisterSentinelSystems(mosaic::ecs::EcsRuntime &runtime);
/* Consumes this step's notifies, aims the head, and copies the skin palette. */
void ApplyPlayerAnimation(TpsSampleState &state);
mosaic::VoidResult RunOnInit(TpsSampleState &state, mosaic::RuntimeHost &host);
void RunOnResize(TpsSampleState &state, mosaic::RuntimeHost &host, u32 w, u32 h);
void RunOnFixedUpdate(TpsSampleState &state, mosaic::RuntimeHost &host, f64 fixed_dt);
void RunOnUpdate(TpsSampleState &state, mosaic::RuntimeHost &host,
                 const mosaic::RuntimeFrameState &frame);
void RunOnRender(TpsSampleState &state, mosaic::RuntimeHost &host,
                 const mosaic::RuntimeFrameState &frame);
void RunOnShutdown(TpsSampleState &state, mosaic::RuntimeHost &host);

} /* namespace tps_sample */
