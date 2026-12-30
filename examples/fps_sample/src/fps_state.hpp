#pragma once

/* Shared state, components, constants, and module entry points for Mosaic FPS Sample. */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <mosaic/ai/crowd_agent.hpp>
#include <mosaic/ai/module.hpp>
#include <mosaic/ai/navigation.hpp>
#include <mosaic/app/runtime_host.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/procedural_mesh.hpp>
#include <mosaic/audio/audio_runtime.hpp>
#include <mosaic/audio/components.hpp>
#include <mosaic/audio/module.hpp>
#include <mosaic/base/reflect.hpp>
#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/ecs_runtime.hpp>
#include <mosaic/ecs/system.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_3d/forward_3d_pipeline.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx/frame_capture.hpp>
#include <mosaic/gfx_3d/gpu_scene.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/gfx/texture_utils.hpp>
#include <mosaic/stats/frame_stats.hpp>
#include <mosaic/input/actions.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/input/module.hpp>
#include <mosaic/modules/module.hpp>
#include <mosaic/physics/components.hpp>
#include <mosaic/physics/module.hpp>
#include <mosaic/physics/physics_events.hpp>
#include <mosaic/physics/scene.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/platform/gamepad.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/platform/window.hpp>
#include <mosaic/rhi/renderdoc_hook.hpp>
#include <mosaic/rhi/rhi_device.hpp>
#include <mosaic/scene/prefab.hpp>
#include <mosaic/ecs/transforms.hpp>
#include <mosaic/ecs/world_hierarchy.hpp>
#include <mosaic/core/profiler.hpp>

#include "fps_config.hpp"
#include "fps_sentinels.hpp"

namespace fps_sample {

constexpr f32 kPlayerEyeOffset = 0.62f;
constexpr f32 kJumpBufferSeconds = 0.14f;
constexpr glm::vec3 kPlayerSpawnPos{0.0f, 1.35f, 12.0f};
constexpr f32 kBoostPadJumpSpeed = 12.5f;
constexpr f32 kBoostPadImpulseY = 28.0f;
constexpr glm::vec3 kBoostPadPos{0.0f, 0.05f, 5.5f};
constexpr glm::vec3 kBoostSensorPos{0.0f, 0.65f, 5.5f};
constexpr f32 kDeckHeight = 1.80f;
constexpr f32 kMouseSensitivity = 0.0022f;
constexpr u32 kMaxProjectiles = 48u;
constexpr f32 kProjectileFuseSec = 3.0f;
constexpr f32 kBlastRadius = 3.5f;
constexpr f32 kBlastImpulse = 22.0f;
constexpr u32 kCascadeShadowRes = 1024u;
constexpr u32 kPbrTextureSize = 256u;
constexpr u32 kLayerWorld = 1u;
constexpr u32 kLayerViewmodel = 2u;
constexpr f32 kPlayerNoiseRadius = 12.0f;
constexpr const char *kAmbiencePath = "audio/ambience.ogg";
constexpr f32 kAmbienceGain = 0.25f;

enum class MeshKind : u8 {
  Box = 0,
  Sphere = 1,
};

enum class MaterialSurface : u8 {
  None = 0,
  Grid = 1,
  Panel = 2,
  Metal = 3,
};

struct PbrTextureSet {
  mosaic::gfx::GpuTexture2D albedo{};
  mosaic::gfx::GpuTexture2D normal{};
  mosaic::gfx::GpuTexture2D orm{};

  [[nodiscard]] bool IsValid() const noexcept {
    return static_cast<bool>(albedo.texture) && static_cast<bool>(normal.texture) &&
           static_cast<bool>(orm.texture);
  }

  void Destroy(mosaic::rhi::RhiDevice &device) noexcept {
    mosaic::gfx::DestroyTexture2D(device, orm);
    mosaic::gfx::DestroyTexture2D(device, normal);
    mosaic::gfx::DestroyTexture2D(device, albedo);
  }

  void UseResources(mosaic::rhi::CommandEncoder &enc) const {
    if (albedo.texture) {
      (void)enc.UseResource(albedo.texture);
    }
    if (normal.texture) {
      (void)enc.UseResource(normal.texture);
    }
    if (orm.texture) {
      (void)enc.UseResource(orm.texture);
    }
  }
};

struct RenderVisual {
  MeshKind mesh = MeshKind::Box;
  MaterialSurface surface = MaterialSurface::Grid;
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
  f32 hit_flash = 0.0f;
  bool is_crate = false;
  bool is_projectile = false;
  bool is_beacon = false;
  bool is_target = false;
  bool is_boost_pad = false;
  bool is_sentinel = false;
};

struct ProjectileComponent {
  glm::vec3 pending_velocity{0.0f};
  bool launched = false;
  f32 age = 0.0f;
};

struct TracerRecord {
  glm::vec3 start{0.0f};
  glm::vec3 end{0.0f};
  glm::vec3 hit_normal{0.0f, 1.0f, 0.0f};
  bool has_hit = false;
  f32 remaining = 0.0f;
};

struct BoostPadHandles {
  mosaic::ecs::Entity trigger{};
  mosaic::ecs::Entity visual{};
};

struct ArenaHandles {
  mosaic::ecs::Entity player{};
  mosaic::ecs::Entity beacon{};
  mosaic::ecs::Entity boost_pad{};
  mosaic::ecs::Entity boost_pad_visual{};
  u32 prefab_instances = 0u;
};

std::string ResolveContentDir(const char *argv0, std::string_view subdir);
void DrawHudHitmarker(mosaic::gfx::HudRenderer &hud, f32 cx, f32 cy, f32 size,
                      const glm::vec4 &col);
mosaic::ecs::Entity SpawnStaticBox(mosaic::ecs::World &world, const glm::vec3 &pos,
                                   const glm::vec3 &size, const glm::quat &rot,
                                   const glm::vec4 &color, f32 grid_scale);
mosaic::ecs::Entity SpawnEnergyBarrier(mosaic::ecs::World &world, const glm::vec3 &pos,
                                       const glm::vec3 &size, const glm::quat &rot);
mosaic::ecs::Entity SpawnDynamicCrate(mosaic::ecs::World &world, const glm::vec3 &pos, f32 size,
                                      const glm::vec4 &color);
void RegisterArenaPrefabs(mosaic::serialize::TypeRegistry &type_registry,
                          mosaic::scene::PrefabRegistry &prefab_registry, const TargetLook &look);
BoostPadHandles SpawnBoostPad(mosaic::ecs::World &world, const glm::vec3 &pad_pos,
                              const glm::vec3 &sensor_pos);
mosaic::ecs::Entity SpawnSentinelBot(mosaic::ecs::World &world,
                                     const std::array<glm::vec3, 3> &waypoints, f32 hover_offset,
                                     const std::shared_ptr<mosaic::ai::BehaviorTree> &tree);
ArenaHandles SpawnArenaAndPlayer(mosaic::ecs::World &world,
                                 const mosaic::serialize::TypeRegistry &type_registry,
                                 const mosaic::scene::PrefabRegistry &prefab_registry,
                                 std::span<const SentinelRoute> sentinel_routes,
                                 const std::shared_ptr<mosaic::ai::BehaviorTree> &tree);
const char *AaModeName(mosaic::gfx_3d::AntiAliasingMode mode) noexcept;
mosaic::gfx_3d::AntiAliasingMode CycleAaMode(mosaic::gfx_3d::AntiAliasingMode mode) noexcept;
f32 CycleSharpenStrength(f32 current) noexcept;

struct FpsSampleState {
  const char *argv0 = nullptr;
  std::vector<std::string> mods{}; /* directory names under content/mods */
  ArenaConfig config{};
  std::shared_ptr<mosaic::ai::BehaviorTree> sentinel_tree{};
  mosaic::gfx::ScreenshotOption screenshot{};

  mosaic::rhi::RenderDocHook renderdoc{};
  mosaic::ModuleManager module_manager{};
  mosaic::Assets assets{};
  std::unique_ptr<mosaic::rhi::RhiDevice> rhi{};
  mosaic::gfx::RenderContext render_ctx{};
  mosaic::gfx_3d::GpuScene gpu_scene{};
  mosaic::gfx::StagingUploader uploader{};
  mosaic::gfx_3d::Forward3DPipeline pipeline{};
  mosaic::gfx::ProceduralIblResources procedural_ibl{};
  bool has_procedural_ibl = false;

  mosaic::gfx_3d::MeshHandle box_mesh{};
  mosaic::gfx_3d::MeshHandle sphere_mesh{};

  PbrTextureSet grid_tex_set{};
  PbrTextureSet panel_tex_set{};
  PbrTextureSet metal_tex_set{};
  mosaic::gfx::GpuTexture2D crate_albedo{};
  bool has_ambience = false;
  mosaic::rhi::SamplerHandle pbr_sampler{};
  u32 pbr_sampler_slot = 0u;

  mosaic::gfx_3d::MaterialHandle vm_receiver_mat{};
  mosaic::gfx_3d::MaterialHandle vm_shroud_mat{};
  mosaic::gfx_3d::MaterialHandle vm_rail_mat{};
  mosaic::gfx_3d::MaterialHandle vm_core_mat{};
  mosaic::gfx_3d::MaterialHandle vm_flash_mat{};
  std::vector<mosaic::gfx_3d::MaterialHandle> world_material_ids{};

  mosaic::ecs::EcsRuntime ecs_runtime{};
  /* Owned by the active modules; valid from OnInit to OnShutdown. */
  mosaic::physics::Scene *physics_scene = nullptr;
  mosaic::audio::Runtime *audio_runtime = nullptr;
  mosaic::input::ActionMap *actions = nullptr;
  mosaic::serialize::TypeRegistry type_registry{};
  mosaic::scene::PrefabRegistry prefab_registry{};
  mosaic::ecs::Entity player_entity{};
  mosaic::ecs::Entity beacon_entity{};
  mosaic::ecs::Entity listener_entity{};
  mosaic::ecs::Entity boost_pad_entity{};
  mosaic::ecs::Entity boost_pad_visual_entity{};
  /* Active while the cursor is locked; without it the clicks and keys belong to the desktop. */
  u32 gameplay_context = mosaic::input::kInvalidId;
  u32 jump_action_id = mosaic::input::kInvalidId;
  u32 fire_action_id = mosaic::input::kInvalidId;
  u32 throw_action_id = mosaic::input::kInvalidId;

  /* FPS gameplay & camera state */
  f32 cam_yaw = 0.0f;
  f32 cam_pitch = -0.06f;
  f32 bob_phase = 0.0f;
  f32 recoil = 0.0f;
  f32 muzzle_flash = 0.0f;
  f32 hitmarker_timer = 0.0f;
  f32 eye_height = kPlayerEyeOffset;
  f32 landing_kick = 0.0f;
  bool was_grounded = true;
  bool is_moving = false;
  glm::vec3 cam_pos{0.0f, 1.97f, 12.0f};
  glm::vec3 cam_fwd{0.0f, 0.0f, -1.0f};
  glm::vec3 cam_right{1.0f, 0.0f, 0.0f};
  glm::vec3 cam_up{0.0f, 1.0f, 0.0f};
  glm::vec3 muzzle_pos{0.0f};
  u32 score = 0u;
  u32 trigger_count = 0u;
  u32 last_ray_hits = 0u;
  u32 prefab_instance_count = 0u;
  f32 boost_zone_timer = 0.0f;
  bool player_in_boost_zone = false;

  /* Live render feature toggles (F1-F10) */
  bool debug_draw_enabled = false;
  bool bloom_enabled = true;
  bool clustered_lights_enabled = true;
  bool ssao_enabled = true;
  bool gpu_culling_enabled = true;
  bool shadows_enabled = true;
  bool world_fx_enabled = false;
  f32 world_fx_time_sec = 0.0f;
  bool tessellation_supported = false;
  bool tessellation_enabled = false;
  mosaic::gfx_3d::AntiAliasingMode aa_mode = mosaic::gfx_3d::AntiAliasingMode::Taa;
  f32 sharpen_strength = 0.25f;
  bool reset_taa_next_frame = true;
  bool parallax_enabled = true;

  /* Telemetry, AI squad & transient entities */
  mosaic::stats::FrameTimeHistory frame_time_history{};
  u32 alerted_sentinel_count = 0u;
  f32 player_noise_timer = 0.0f;
  f32 trace_export_timer = 0.0f;
  u32 footstep_count = 0u;
  bool trace_export_ok = false;
  bool profiler_frame_open = false;
  f32 smoothed_fps = 60.0f;
  f64 fps_accum_time = 0.0;
  u32 fps_accum_frames = 0u;
  u32 last_active_lights = 0u;
  std::vector<TracerRecord> tracers{};
  std::vector<mosaic::ecs::Entity> projectiles{};

  void EnsureProfilerFrameStarted() noexcept {
    if (!profiler_frame_open) {
      profiler_frame_open = true;
    }
  }

  void FinishProfilerFrame() noexcept {
    if (profiler_frame_open) {
      profiler_frame_open = false;
    }
  }

  void BindPbrSet(mosaic::gfx_3d::GpuMaterial &mat, const PbrTextureSet &set, f32 uv_scale,
                  f32 normal_scale) const {
    if (pbr_sampler_slot != 0u && set.IsValid()) {
      mat.albedo_bindless = set.albedo.bindless_slot;
      mat.normal_bindless = set.normal.bindless_slot;
      mat.orm_bindless = set.orm.bindless_slot;
      mat.sampler_bindless = pbr_sampler_slot;
      mat.uv_scale = uv_scale;
      mat.normal_scale = normal_scale;
    }
  }

  mosaic::gfx_3d::MaterialHandle CreateViewmodelMaterial(const glm::vec3 &albedo, f32 roughness,
                                                         f32 metallic, f32 emissive,
                                                         bool use_brushed_metal) {
    mosaic::gfx_3d::GpuMaterial mat{};
    mat.base_color = glm::vec4(albedo, 1.0f);
    mat.roughness = roughness;
    mat.metallic = metallic;
    mat.emissive_strength = emissive;
    mat.emissive_color = albedo;
    mat.receive_shadows = false;
    mat.apply_fog = false;
    if (use_brushed_metal) {
      BindPbrSet(mat, metal_tex_set, 2.0f, 0.75f);
    }
    auto id_res = gpu_scene.CreateMaterial(mat);
    return id_res ? *id_res : mosaic::gfx_3d::MaterialHandle{};
  }

  void SetupActions(std::string_view app_name);
  void SetPlaying(bool playing);
  void Detonate(mosaic::ecs::Entity projectile);
  [[nodiscard]] glm::vec3 FreeSpawnPoint(const SentinelBotComponent &bot,
                                         mosaic::ecs::Entity self) const;

  mosaic::VoidResult OnInit(mosaic::RuntimeHost &host);
  void OnFixedUpdate(mosaic::RuntimeHost &host, f64 fixed_dt);
  void OnUpdate(mosaic::RuntimeHost &host, const mosaic::RuntimeFrameState &frame);
  void OnResize(mosaic::RuntimeHost &host, u32 width, u32 height);
  void OnRender(mosaic::RuntimeHost &host, const mosaic::RuntimeFrameState &frame);
  void OnShutdown(mosaic::RuntimeHost &host);
};

} /* namespace fps_sample */

/* Prefab wire format for the "render_visual" scene component: the authored
   look only. Runtime state (alpha, hit_flash, gameplay tags other than
   is_target) is deliberately left out. */
MOSAIC_REFLECT_ENUM(::fps_sample::MeshKind, Box, Sphere)
MOSAIC_REFLECT_ENUM(::fps_sample::MaterialSurface, None, Grid, Panel, Metal)
MOSAIC_REFLECT_BEGIN(::fps_sample::RenderVisual)
MOSAIC_REFLECT_FIELD(mesh)
MOSAIC_REFLECT_FIELD(surface)
MOSAIC_REFLECT_FIELD(color)
MOSAIC_REFLECT_FIELD(uv_scale)
MOSAIC_REFLECT_FIELD(normal_scale)
MOSAIC_REFLECT_FIELD(metallic)
MOSAIC_REFLECT_FIELD(emissive_strength)
MOSAIC_REFLECT_FIELD(emissive_color)
MOSAIC_REFLECT_FIELD(casts_shadow)
MOSAIC_REFLECT_FIELD(is_target)
MOSAIC_REFLECT_END()
