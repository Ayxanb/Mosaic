#include "tps_state.hpp"

namespace tps_sample {

std::vector<u8> GenerateSurfaceHeightMap(SurfaceMaterialKind kind, u32 size) {
  std::vector<u8> rgba(static_cast<size_t>(size) * static_cast<size_t>(size) * 4u, 255u);
  auto hash01 = [](u32 x, u32 y) -> f32 {
    u32 h = x * 374761393u + y * 668265263u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    return static_cast<f32>((h ^ (h >> 16u)) & 0xFFFFu) * (1.0f / 65535.0f);
  };
  auto smoothstep_f = [](f32 e0, f32 e1, f32 x) -> f32 {
    const f32 t = std::clamp((x - e0) / std::max(e1 - e0, 1e-5f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
  };

  for (u32 y = 0u; y < size; ++y) {
    const f32 v = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(size);
    for (u32 x = 0u; x < size; ++x) {
      const f32 u = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(size);
      f32 h = 0.5f;

      if (kind == SurfaceMaterialKind::Grid) {
        /* Architectural chamfered pavers: 2x2 large stone slabs with deep mortar
           channels, beveled shoulders, and subtle per-tile height variation. */
        const f32 su = u * 2.0f;
        const f32 sv = v * 2.0f;
        const u32 tx = static_cast<u32>(su);
        const u32 ty = static_cast<u32>(sv);
        const f32 fu = su - std::floor(su);
        const f32 fv = sv - std::floor(sv);
        const f32 edge = std::min(std::min(fu, 1.0f - fu), std::min(fv, 1.0f - fv));
        const f32 bevel = smoothstep_f(0.035f, 0.14f, edge);
        const f32 tile_bias = 0.84f + 0.14f * hash01(tx + 7u, ty + 19u);
        const f32 macro_wave =
            0.035f * std::sin(u * 12.56637f + 0.4f) * std::cos(v * 12.56637f - 0.3f);
        const f32 micro = (hash01(x / 4u, y / 4u) - 0.5f) * 0.04f;
        h = std::clamp(bevel * (tile_bias + macro_wave + micro), 0.0f, 1.0f);
      } else if (kind == SurfaceMaterialKind::Panel) {
        /* Brutalist architectural coffered panel: raised outer frame, deeply
           recessed inner coffer, mid-rib, and 4 corner bolt wells. */
        const f32 ex = std::min(u, 1.0f - u);
        const f32 ey = std::min(v, 1.0f - v);
        const f32 border = std::min(ex, ey);
        const f32 outer_grout = smoothstep_f(0.018f, 0.055f, border);
        const f32 coffer_mask = smoothstep_f(0.14f, 0.22f, ex) * smoothstep_f(0.14f, 0.22f, ey);
        const f32 frame_h = 0.96f;
        const f32 inner_h = 0.36f;
        f32 panel_h = outer_grout * (frame_h + (inner_h - frame_h) * coffer_mask);
        /* Subtle central architectural rib inside the coffer. */
        const f32 rib = 1.0f - smoothstep_f(0.015f, 0.045f, std::fabs(v - 0.5f));
        panel_h = std::max(panel_h, outer_grout * (inner_h + 0.26f * rib * coffer_mask));
        /* Four recessed corner fastener wells. */
        const std::array<glm::vec2, 4> bolts = {{
            {0.10f, 0.10f},
            {0.90f, 0.10f},
            {0.10f, 0.90f},
            {0.90f, 0.90f},
        }};
        for (const glm::vec2 &b : bolts) {
          const f32 d = std::hypot(u - b.x, v - b.y);
          const f32 well = smoothstep_f(0.018f, 0.038f, d);
          panel_h *= (0.28f + 0.72f * well);
        }
        h = std::clamp(panel_h, 0.0f, 1.0f);
      } else if (kind == SurfaceMaterialKind::BrushedMetal) {
        /* Anisotropic brushed titanium plating with crisp recessed panel seams. */
        const f32 seam_x = smoothstep_f(0.015f, 0.045f, std::min(u, 1.0f - u));
        const f32 seam_y = smoothstep_f(0.015f, 0.045f, std::min(v, 1.0f - v));
        const f32 brush = 0.5f + 0.5f * std::sin(v * 188.4955f + hash01(0u, y) * 1.4f);
        h = std::clamp(seam_x * seam_y * (0.82f + 0.14f * brush), 0.0f, 1.0f);
      }

      const f32 shaped_h = smoothstep_f(0.16f, 0.68f, std::sqrt(std::clamp(h, 0.0f, 1.0f)));
      const u8 q = static_cast<u8>(std::clamp(shaped_h * 255.0f + 0.5f, 0.0f, 255.0f));
      const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(size) + x) * 4u;
      rgba[idx + 0u] = q;
      rgba[idx + 1u] = q;
      rgba[idx + 2u] = q;
      rgba[idx + 3u] = 255u;
    }
  }
  return rgba;
}

const char *AntiAliasingLabel(mosaic::gfx_3d::AntiAliasingMode mode) noexcept {
  switch (mode) {
  case mosaic::gfx_3d::AntiAliasingMode::None:
    return "OFF";
  case mosaic::gfx_3d::AntiAliasingMode::Fxaa:
    return "FXAA 3.11";
  case mosaic::gfx_3d::AntiAliasingMode::Taa:
    return "TAA";
  case mosaic::gfx_3d::AntiAliasingMode::Msaa4x:
    return "MSAA 4X";
  }
  return "TAA";
}

mosaic::gfx_3d::AntiAliasingMode
NextAntiAliasingMode(mosaic::gfx_3d::AntiAliasingMode mode) noexcept {
  switch (mode) {
  case mosaic::gfx_3d::AntiAliasingMode::Msaa4x:
    return mosaic::gfx_3d::AntiAliasingMode::Taa;
  case mosaic::gfx_3d::AntiAliasingMode::Taa:
    return mosaic::gfx_3d::AntiAliasingMode::Fxaa;
  case mosaic::gfx_3d::AntiAliasingMode::Fxaa:
    return mosaic::gfx_3d::AntiAliasingMode::None;
  case mosaic::gfx_3d::AntiAliasingMode::None:
    return mosaic::gfx_3d::AntiAliasingMode::Msaa4x;
  }
  return mosaic::gfx_3d::AntiAliasingMode::Msaa4x;
}

const std::array<LightingPreset, kLightingPresetCount> kLightingPresets = {{
    /* 0: GOLDEN HOUR CITADEL (Default)
       Low 22-deg warm sun carving long diagonal shadows & golden god rays through
       the West Cathedral louver beams, rich cobalt zenith, amber-peach horizon. */
    {
        .name = "GOLDEN HOUR CITADEL",
        .atmosphere =
            {
                .sun_dir = {0.7306f, 0.3746f, 0.5708f},
                .sun_intensity = 3.55f,
                .sun_color = {1.00f, 0.78f, 0.52f},
                .exposure = 1.04f,
                .sky_zenith = {0.10f, 0.24f, 0.62f},
                .ambient_intensity = 0.44f,
                .sky_horizon = {0.92f, 0.64f, 0.44f},
                .fog_density = 0.0040f,
                .fog_height_falloff = 0.09f,
                .ground_color = {0.18f, 0.13f, 0.10f},
                .fog_start = 26.0f,
            },
        .bloom_intensity = 0.12f,
        .ssao_strength = 0.82f,
        .arch_key_scale = 1.00f,
        .arch_accent_scale = 0.85f,
        .warm_accent = {1.00f, 0.64f, 0.26f},
        .cool_accent = {0.22f, 0.82f, 1.00f},
        .hero_rim_accent = {1.00f, 0.80f, 0.42f},
        .enable_cyber_ring = false,
    },
    /* 1: NEON CYBER TWILIGHT
       Deep indigo dusk sky, cool moonlit god rays, high-contrast Clustered
       Forward+ showcase (90+ active lights) with lush neon bloom. */
    {
        .name = "NEON CYBER TWILIGHT",
        .atmosphere =
            {
                .sun_dir = {-0.6725f, 0.3090f, -0.6725f},
                .sun_intensity = 0.85f,
                .sun_color = {0.58f, 0.74f, 1.00f},
                .exposure = 0.96f,
                .sky_zenith = {0.025f, 0.035f, 0.12f},
                .ambient_intensity = 0.22f,
                .sky_horizon = {0.14f, 0.12f, 0.28f},
                .fog_density = 0.0064f,
                .fog_height_falloff = 0.075f,
                .ground_color = {0.04f, 0.04f, 0.07f},
                .fog_start = 18.0f,
            },
        .bloom_intensity = 0.24f,
        .ssao_strength = 0.75f,
        .arch_key_scale = 1.65f,
        .arch_accent_scale = 1.85f,
        .warm_accent = {1.00f, 0.56f, 0.14f},
        .cool_accent = {0.08f, 0.92f, 1.00f},
        .hero_rim_accent = {1.00f, 0.14f, 0.68f},
        .enable_cyber_ring = true,
    },
    /* 2: ARCHITECTURAL NOON
       Crisp high 62-deg daylight, neutral-white sun, strong sky fill + maximum
       SSAO contact occlusion for the West PBR Material Calibration Gallery. */
    {
        .name = "ARCHITECTURAL NOON",
        .atmosphere =
            {
                .sun_dir = {0.2488f, 0.8829f, 0.3981f},
                .sun_intensity = 3.65f,
                .sun_color = {1.00f, 0.98f, 0.94f},
                .exposure = 0.96f,
                .sky_zenith = {0.16f, 0.42f, 0.88f},
                .ambient_intensity = 0.64f,
                .sky_horizon = {0.68f, 0.80f, 0.94f},
                .fog_density = 0.0022f,
                .fog_height_falloff = 0.14f,
                .ground_color = {0.24f, 0.23f, 0.21f},
                .fog_start = 38.0f,
            },
        .bloom_intensity = 0.06f,
        .ssao_strength = 1.00f,
        .arch_key_scale = 0.55f,
        .arch_accent_scale = 0.70f,
        .warm_accent = {1.00f, 0.92f, 0.78f},
        .cool_accent = {0.68f, 0.86f, 1.00f},
        .hero_rim_accent = {0.40f, 0.88f, 1.00f},
        .enable_cyber_ring = false,
    },
    /* 3: CRIMSON FOUNDRY
       Dramatic 12-deg crimson sunset rim sun, smoky ember volumetric beams,
       blazing industrial furnace uplights against stark cyan energy barriers. */
    {
        .name = "CRIMSON FOUNDRY",
        .atmosphere =
            {
                .sun_dir = {-0.9069f, 0.2079f, 0.3664f},
                .sun_intensity = 3.25f,
                .sun_color = {1.00f, 0.34f, 0.18f},
                .exposure = 0.98f,
                .sky_zenith = {0.12f, 0.06f, 0.14f},
                .ambient_intensity = 0.30f,
                .sky_horizon = {0.72f, 0.24f, 0.16f},
                .fog_density = 0.0058f,
                .fog_height_falloff = 0.065f,
                .ground_color = {0.14f, 0.06f, 0.05f},
                .fog_start = 20.0f,
            },
        .bloom_intensity = 0.20f,
        .ssao_strength = 0.88f,
        .arch_key_scale = 1.40f,
        .arch_accent_scale = 1.35f,
        .warm_accent = {1.00f, 0.36f, 0.08f},
        .cool_accent = {0.10f, 0.95f, 1.00f},
        .hero_rim_accent = {1.00f, 0.18f, 0.08f},
        .enable_cyber_ring = false,
    },
}};

mosaic::gfx::ProceduralSkyIblDesc MakeIblDesc(const LightingPreset &preset) {
  mosaic::gfx::ProceduralSkyIblDesc d{};
  d.sun_dir = glm::normalize(preset.atmosphere.sun_dir);
  d.sun_color = preset.atmosphere.sun_color;
  d.sky_zenith = preset.atmosphere.sky_zenith;
  d.sky_horizon = preset.atmosphere.sky_horizon;
  d.ground_color = preset.atmosphere.ground_color;
  d.cubemap_size = 64u;
  d.brdf_lut_size = 128u;
  return d;
}

f32 WrapAngleRad(f32 a) {
  constexpr f32 kPi = 3.14159265f;
  while (a > kPi) {
    a -= 2.0f * kPi;
  }
  while (a < -kPi) {
    a += 2.0f * kPi;
  }
  return a;
}

void DrawHitmarker(mosaic::gfx::HudRenderer &hud, f32 cx, f32 cy, f32 size, const glm::vec4 &col) {
  const f32 t = 2.0f;
  for (int i = 0; i < 4; ++i) {
    const f32 d = 4.0f + static_cast<f32>(i) * (size * 0.25f);
    hud.DrawRect(cx - d - t * 0.5f, cy - d - t * 0.5f, t, t, col);
    hud.DrawRect(cx + d - t * 0.5f, cy - d - t * 0.5f, t, t, col);
    hud.DrawRect(cx - d - t * 0.5f, cy + d - t * 0.5f, t, t, col);
    hud.DrawRect(cx + d - t * 0.5f, cy + d - t * 0.5f, t, t, col);
  }
}

mosaic::ecs::Entity SpawnStaticBox(mosaic::ecs::World &world, const glm::vec3 &pos,
                                   const glm::vec3 &size, const glm::quat &rot,
                                   const glm::vec4 &color, f32 grid_scale,
                                   SurfaceMaterialKind surface, f32 metallic, f32 emissive_strength,
                                   const glm::vec3 &emissive_color, bool casts_shadow) {
  const auto e = world.Create();
  auto &tr = mosaic::ecs::AddTransform(world, e);
  tr.position = pos;
  tr.rotation = rot;
  tr.scale = size;
  tr.dirty = true;

  auto &col = world.Add<mosaic::ecs::ColliderComponent>(e);
  col.shape = mosaic::ecs::ColliderShape::Box;
  col.half_extents = {0.5f, 0.5f, 0.5f};
  col.friction = 0.72f;
  col.restitution = 0.08f;

  auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(e);
  rb.motion_type = mosaic::ecs::MotionType::Static;

  world.Add<RenderVisual>(e, RenderVisual{
                                 .mesh = MeshKind::Box,
                                 .surface = surface,
                                 .color = color,
                                 .grid_scale = grid_scale,
                                 .uv_scale = std::max(grid_scale, 1.0f),
                                 .normal_scale = 0.90f,
                                 .metallic = metallic,
                                 .emissive_strength = emissive_strength,
                                 .emissive_color = emissive_color,
                                 .casts_shadow = casts_shadow,
                             });
  return e;
}

mosaic::ecs::Entity SpawnStaticCylinder(mosaic::ecs::World &world, const glm::vec3 &pos,
                                        const glm::vec3 &size, const glm::vec4 &color, f32 uv_scale,
                                        SurfaceMaterialKind surface, f32 metallic) {
  const auto e = world.Create();
  auto &tr = mosaic::ecs::AddTransform(world, e);
  tr.position = pos;
  tr.scale = size;
  tr.dirty = true;

  auto &col = world.Add<mosaic::ecs::ColliderComponent>(e);
  col.shape = mosaic::ecs::ColliderShape::Box;
  col.half_extents = {0.5f, 0.5f, 0.5f};
  col.friction = 0.72f;
  col.restitution = 0.08f;

  auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(e);
  rb.motion_type = mosaic::ecs::MotionType::Static;

  world.Add<RenderVisual>(e, RenderVisual{
                                 .mesh = MeshKind::Cylinder,
                                 .surface = surface,
                                 .color = color,
                                 .uv_scale = uv_scale,
                                 .normal_scale = 0.85f,
                                 .metallic = metallic,
                             });
  return e;
}

mosaic::ecs::Entity SpawnEnergyBarrier(mosaic::ecs::World &world, const glm::vec3 &pos,
                                       const glm::vec3 &size, const glm::quat &rot,
                                       const glm::vec3 &tint, f32 alpha, f32 emissive,
                                       bool solid_collider) {
  const auto e = world.Create();
  auto &tr = mosaic::ecs::AddTransform(world, e);
  tr.position = pos;
  tr.rotation = rot;
  tr.scale = size;
  tr.dirty = true;

  if (solid_collider) {
    auto &col = world.Add<mosaic::ecs::ColliderComponent>(e);
    col.shape = mosaic::ecs::ColliderShape::Box;
    col.half_extents = {0.5f, 0.5f, 0.5f};
    col.friction = 0.2f;
    col.restitution = 0.35f;

    auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(e);
    rb.motion_type = mosaic::ecs::MotionType::Static;
  }

  world.Add<RenderVisual>(e, RenderVisual{
                                 .mesh = MeshKind::Box,
                                 .surface = SurfaceMaterialKind::None,
                                 .color = {tint.r, tint.g, tint.b, 0.10f},
                                 .alpha = alpha,
                                 .metallic = 0.10f,
                                 .emissive_strength = emissive,
                                 .emissive_color = tint,
                                 .blend_mode = mosaic::gfx::MaterialBlendMode::AlphaBlend,
                                 .double_sided = true,
                                 .casts_shadow = false,
                                 .blocks_camera = false,
                                 .allow_parallax = false,
                             });
  return e;
}

mosaic::ecs::Entity SpawnDynamicCrate(mosaic::ecs::World &world, const glm::vec3 &pos, f32 size,
                                      const glm::vec4 &color) {
  const auto e = world.Create();
  auto &tr = mosaic::ecs::AddTransform(world, e);
  tr.position = pos;
  tr.scale = {size, size, size};
  tr.dirty = true;

  auto &col = world.Add<mosaic::ecs::ColliderComponent>(e);
  col.shape = mosaic::ecs::ColliderShape::Box;
  col.half_extents = {0.5f, 0.5f, 0.5f};
  col.friction = 0.6f;
  col.restitution = 0.18f;

  auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(e);
  rb.motion_type = mosaic::ecs::MotionType::Dynamic;
  rb.mass = 4.0f;

  world.Add<RenderVisual>(e, RenderVisual{
                                 .mesh = MeshKind::Box,
                                 .surface = SurfaceMaterialKind::Panel,
                                 .color = color,
                                 .grid_scale = 2.0f,
                                 .uv_scale = 1.0f,
                                 .normal_scale = 1.0f,
                                 .metallic = 0.16f,
                                 .is_crate = true,
                             });
  return e;
}

BoostPadHandles SpawnBoostPad(mosaic::ecs::World &world, const glm::vec3 &pad_pos,
                              const glm::vec3 &sensor_pos, f32 launch_vy) {
  BoostPadHandles out{};
  out.pos = pad_pos;
  out.launch_vy = launch_vy;

  out.visual = world.Create();
  {
    auto &tr = mosaic::ecs::AddTransform(world, out.visual);
    tr.position = pad_pos;
    tr.scale = {2.6f, 0.10f, 2.6f};
    tr.dirty = true;

    world.Add<RenderVisual>(out.visual, RenderVisual{
                                            .mesh = MeshKind::Box,
                                            .surface = SurfaceMaterialKind::BrushedMetal,
                                            .color = {0.12f, 0.94f, 0.56f, 0.18f},
                                            .uv_scale = 2.0f,
                                            .normal_scale = 0.50f,
                                            .metallic = 0.55f,
                                            .emissive_strength = 2.6f,
                                            .emissive_color = {0.15f, 1.0f, 0.58f},
                                            .casts_shadow = false,
                                            .is_boost_pad = true,
                                        });
  }

  out.trigger = world.Create();
  {
    auto &tr = mosaic::ecs::AddTransform(world, out.trigger);
    tr.position = sensor_pos;
    tr.scale = {2.6f, 1.20f, 2.6f};
    tr.dirty = true;

    auto &col = world.Add<mosaic::ecs::ColliderComponent>(out.trigger);
    col.shape = mosaic::ecs::ColliderShape::Box;
    col.half_extents = {0.5f, 0.5f, 0.5f};
    col.is_trigger = true;

    auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(out.trigger);
    rb.motion_type = mosaic::ecs::MotionType::Static;
    rb.is_sensor = true;
  }

  return out;
}

void SpawnTargetPedestal(mosaic::ecs::World &world, const glm::vec3 &base_pos) {
  (void)SpawnStaticCylinder(world, {base_pos.x, base_pos.y + 0.50f, base_pos.z}, {1.0f, 1.0f, 1.0f},
                            {0.72f, 0.78f, 0.86f, 0.22f}, 2.0f, SurfaceMaterialKind::BrushedMetal,
                            0.88f);

  const auto target = world.Create();
  {
    auto &tr = mosaic::ecs::AddTransform(world, target);
    tr.position = {base_pos.x, base_pos.y + 1.38f, base_pos.z};
    tr.scale = {0.62f, 0.62f, 0.62f};
    tr.dirty = true;

    auto &col = world.Add<mosaic::ecs::ColliderComponent>(target);
    col.shape = mosaic::ecs::ColliderShape::Sphere;
    col.radius = 0.5f;
    col.friction = 0.5f;
    col.restitution = 0.25f;

    auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(target);
    rb.motion_type = mosaic::ecs::MotionType::Static;

    world.Add<RenderVisual>(target, RenderVisual{
                                        .mesh = MeshKind::Sphere,
                                        .surface = SurfaceMaterialKind::Panel,
                                        .color = {0.98f, 0.34f, 0.20f, 0.30f},
                                        .uv_scale = 1.5f,
                                        .normal_scale = 0.80f,
                                        .metallic = 0.25f,
                                        .emissive_strength = 1.8f,
                                        .emissive_color = {1.0f, 0.38f, 0.20f},
                                        .is_target = true,
                                    });
  }
}

mosaic::ecs::Entity SpawnLightingBall(mosaic::ecs::World &world,
                                      std::vector<mosaic::ecs::Entity> &projectiles,
                                      const glm::vec3 &pos, const glm::vec3 &vel,
                                      const glm::vec3 &glow_color) {
  while (projectiles.size() >= kMaxProjectiles) {
    const auto oldest = projectiles.front();
    projectiles.erase(projectiles.begin());
    if (world.IsValid(oldest)) {
      world.Destroy(oldest);
    }
  }
  const auto proj_e = world.Create();
  auto &tr = mosaic::ecs::AddTransform(world, proj_e);
  tr.position = pos;
  tr.scale = {0.42f, 0.42f, 0.42f};
  tr.dirty = true;

  auto &col = world.Add<mosaic::ecs::ColliderComponent>(proj_e);
  col.shape = mosaic::ecs::ColliderShape::Sphere;
  col.layer = kSeeThroughLayer;
  col.radius = 0.5f;
  col.restitution = 0.55f;
  col.friction = 0.30f;

  auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(proj_e);
  rb.motion_type = mosaic::ecs::MotionType::Dynamic;
  rb.mass = 2.4f;
  rb.ccd = true;

  world.Add<ProjectileComponent>(proj_e, ProjectileComponent{
                                             .pending_velocity = vel,
                                             .glow_color = glow_color,
                                             .launched = false,
                                             .age = 0.0f,
                                         });
  world.Add<RenderVisual>(proj_e, RenderVisual{
                                      .mesh = MeshKind::Sphere,
                                      .surface = SurfaceMaterialKind::BrushedMetal,
                                      .color = {glow_color.r, glow_color.g, glow_color.b, 0.14f},
                                      .uv_scale = 2.0f,
                                      .normal_scale = 0.65f,
                                      .metallic = 0.45f,
                                      .emissive_strength = 3.8f,
                                      .emissive_color = glow_color,
                                      .casts_shadow = false,
                                      .blocks_camera = false,
                                      .allow_parallax = false,
                                      .is_projectile = true,
                                  });
  projectiles.push_back(proj_e);
  return proj_e;
}

mosaic::ecs::Entity SpawnSentinelBot(mosaic::ecs::World &world,
                                     const std::array<glm::vec3, 3> &waypoints, f32 hover_offset) {
  const auto e = world.Create();
  auto &tr = mosaic::ecs::AddTransform(world, e);
  tr.position = waypoints[0];
  tr.scale = {0.72f, 0.72f, 0.72f};
  tr.dirty = true;

  auto &col = world.Add<mosaic::ecs::ColliderComponent>(e);
  col.shape = mosaic::ecs::ColliderShape::Sphere;
  col.radius = 0.5f;
  col.friction = 0.3f;
  col.restitution = 0.2f;

  auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(e);
  rb.motion_type = mosaic::ecs::MotionType::Kinematic;

  auto &agent = world.Add<mosaic::ai::CrowdAgentComponent>(e);
  agent.radius = 0.55f;
  agent.max_speed = kSentinelChaseSpeed;
  agent.neighbor_radius = 4.5f;
  agent.avoidance_weight = 1.35f;
  agent.group_mask = 1u;
  agent.active = true;

  auto &perc = world.Add<mosaic::ai::PerceptionComponent>(e);
  perc.sight_range = 18.0f;
  perc.sight_half_angle_rad = glm::radians(55.0f);
  perc.hearing_range = 8.0f;
  perc.team_id = 1u;
  perc.target_team_mask = 1u << 0u;
  perc.memory_duration = 5.0f;

  world.Add<SentinelBotComponent>(e, SentinelBotComponent{
                                         .waypoints = waypoints,
                                         .current_waypoint = 1u,
                                         .spawn_pos = waypoints[0],
                                         .scatter_timer = 0.0f,
                                         .scatter_dir = {0.0f, 0.0f, 0.0f},
                                         .hover_phase = hover_offset,
                                         .alerted = false,
                                     });

  world.Add<RenderVisual>(e, RenderVisual{
                                 .mesh = MeshKind::Sphere,
                                 .surface = SurfaceMaterialKind::BrushedMetal,
                                 .color = {0.14f, 0.88f, 0.96f, 0.16f},
                                 .uv_scale = 2.0f,
                                 .normal_scale = 0.55f,
                                 .metallic = 0.72f,
                                 .emissive_strength = 2.4f,
                                 .emissive_color = {0.10f, 0.92f, 1.0f},
                                 .allow_parallax = false,
                                 .is_sentinel = true,
                             });
  return e;
}

ArenaHandles SpawnArenaAndPlayer(mosaic::ecs::World &world, mosaic::gfx_3d::MeshHandle sphere_mesh,
                                 mosaic::gfx_3d::MaterialHandle pendulum_material) {
  ArenaHandles out{};
  const glm::quat ident{1.0f, 0.0f, 0.0f, 0.0f};

  /* Material Palette */
  const glm::vec4 floor_col{0.24f, 0.27f, 0.32f, 0.40f};
  const glm::vec4 wall_col{0.34f, 0.36f, 0.40f, 0.84f};
  const glm::vec4 limestone_col{0.58f, 0.56f, 0.52f, 0.72f};
  const glm::vec4 stair_col{0.38f, 0.43f, 0.50f, 0.70f};
  const glm::vec4 deck_col{0.28f, 0.34f, 0.42f, 0.48f};
  const glm::vec4 steel_col{0.20f, 0.24f, 0.30f, 0.24f};
  const glm::vec4 bunker_col{0.24f, 0.30f, 0.38f, 0.62f};
  const glm::vec3 cyan_glass{0.18f, 0.84f, 0.98f};
  const glm::vec3 amber_glass{1.00f, 0.68f, 0.20f};

  /* Player with Jolt CharacterControllerComponent spawning on South Arrival Terrace */
  out.player = world.Create();
  {
    auto &tr = mosaic::ecs::AddTransform(world, out.player);
    tr.position = kPlayerSpawnPos;
    tr.scale = {1.0f, 1.0f, 1.0f};
    tr.dirty = true;

    auto &cc = world.Add<mosaic::ecs::CharacterControllerComponent>(out.player);
    cc.radius = 0.35f;
    cc.half_height = 0.55f;
    cc.max_slope = glm::radians(50.0f);
    cc.step_height = 0.45f;
    cc.gravity_factor = 1.0f;
    cc.layer = 1;

    auto &pt = world.Add<mosaic::ai::PerceptionTargetComponent>(out.player);
    pt.team_id = 0u;
    pt.noise_radius = 0.0f;
    pt.detectable = true;
  }

  /* Physics floor collider (static box y = -1.0..0.0) + visual subdivided
     96m x 96m Hardware-Tessellated architectural stone-paver plaza at y = 0.0. */
  {
    const auto phys_floor = world.Create();
    auto &ftr = mosaic::ecs::AddTransform(world, phys_floor);
    ftr.position = {0.0f, -0.50f, 0.0f};
    ftr.scale = {96.0f, 1.0f, 96.0f};
    ftr.dirty = true;
    auto &fcol = world.Add<mosaic::ecs::ColliderComponent>(phys_floor);
    fcol.shape = mosaic::ecs::ColliderShape::Box;
    fcol.half_extents = {0.5f, 0.5f, 0.5f};
    fcol.friction = 0.72f;
    fcol.restitution = 0.08f;
    auto &frb = world.Add<mosaic::ecs::RigidbodyComponent>(phys_floor);
    frb.motion_type = mosaic::ecs::MotionType::Static;

    const auto tess_floor = world.Create();
    auto &ttr = mosaic::ecs::AddTransform(world, tess_floor);
    ttr.position = {0.0f, 0.0f, 0.0f};
    ttr.scale = {1.0f, 1.0f, 1.0f};
    ttr.dirty = true;
    world.Add<RenderVisual>(tess_floor, RenderVisual{
                                            .mesh = MeshKind::TessFloor,
                                            .surface = SurfaceMaterialKind::Grid,
                                            .color = floor_col,
                                            .uv_scale = 32.0f,
                                            .normal_scale = 0.95f,
                                            .metallic = 0.18f,
                                            .casts_shadow = false,
                                            .allow_tessellation = true,
                                            .allow_parallax = true,
                                        });
  }

  /* Architectural LED promenade guide strips leading from South Arch to Reactor Spire */
  for (int i = 0; i < 6; ++i) {
    const f32 rz = 22.0f - static_cast<f32>(i) * 7.2f;
    const glm::vec3 strip_col = (i % 2 == 0) ? cyan_glass : amber_glass;
    (void)SpawnStaticBox(world, {-4.8f, 0.08f, rz}, {0.16f, 0.04f, 4.2f}, ident,
                         {strip_col.r, strip_col.g, strip_col.b, 0.15f}, 1.0f,
                         SurfaceMaterialKind::None, 0.20f, 2.8f, strip_col, false);
    (void)SpawnStaticBox(world, {4.8f, 0.08f, rz}, {0.16f, 0.04f, 4.2f}, ident,
                         {strip_col.r, strip_col.g, strip_col.b, 0.15f}, 1.0f,
                         SurfaceMaterialKind::None, 0.20f, 2.8f, strip_col, false);
  }

  /* ZONE 1: SOUTH ARRIVAL TERRACE & HERO VISTA (z = +26.4..+44.0, y = 1.60m) */
  (void)SpawnStaticBox(world, {0.0f, 0.80f, 38.0f}, {28.0f, 1.60f, 12.0f}, ident, deck_col, 14.0f);
  (void)SpawnStaticBox(world, {-7.5f, 5.80f, 32.5f}, {2.6f, 8.40f, 2.2f}, ident, limestone_col,
                       3.0f, SurfaceMaterialKind::Panel, 0.04f);
  (void)SpawnStaticBox(world, {7.5f, 5.80f, 32.5f}, {2.6f, 8.40f, 2.2f}, ident, limestone_col, 3.0f,
                       SurfaceMaterialKind::Panel, 0.04f);
  (void)SpawnStaticBox(world, {0.0f, 9.40f, 32.5f}, {18.4f, 1.20f, 2.6f}, ident, limestone_col,
                       6.0f, SurfaceMaterialKind::Panel, 0.04f);
  (void)SpawnEnergyBarrier(world, {0.0f, 8.20f, 32.5f}, {12.4f, 1.20f, 0.10f}, ident, cyan_glass,
                           0.26f, 0.65f, false);
  (void)SpawnStaticBox(world, {-5.8f, 1.10f, 29.2f}, {0.80f, 2.20f, 5.6f}, ident, limestone_col,
                       2.0f, SurfaceMaterialKind::Panel, 0.04f);
  (void)SpawnStaticBox(world, {5.8f, 1.10f, 29.2f}, {0.80f, 2.20f, 5.6f}, ident, limestone_col,
                       2.0f, SurfaceMaterialKind::Panel, 0.04f);
  (void)SpawnEnergyBarrier(world, {-10.5f, 2.15f, 32.2f}, {6.2f, 1.10f, 0.08f}, ident, cyan_glass);
  (void)SpawnEnergyBarrier(world, {10.5f, 2.15f, 32.2f}, {6.2f, 1.10f, 0.08f}, ident, cyan_glass);

  /* Grand Central Staircase (8 steps, y = 0.0 -> 1.60m) */
  for (int i = 0; i < 8; ++i) {
    const f32 h = 0.20f * static_cast<f32>(i + 1);
    const f32 z = 26.75f + static_cast<f32>(i) * 0.70f;
    (void)SpawnStaticBox(world, {0.0f, h * 0.5f, z}, {10.0f, h, 0.70f}, ident, stair_col, 4.0f);
  }

  /* Twin Flanking Arrival Ramps (15.95 deg slope, y = 0.0 -> 1.60m) */
  {
    const f32 dy = 1.60f;
    const f32 dz = 5.60f;
    const f32 slope_rad = std::atan2(dy, dz);
    const f32 ramp_len = std::sqrt(dz * dz + dy * dy);
    const glm::quat ramp_rot = glm::angleAxis(-slope_rad, glm::vec3(1.0f, 0.0f, 0.0f));
    (void)SpawnStaticBox(world, {-10.5f, 0.685f, 29.233f}, {3.4f, 0.24f, ramp_len}, ramp_rot,
                         stair_col, 4.0f);
    (void)SpawnStaticBox(world, {10.5f, 0.685f, 29.233f}, {3.4f, 0.24f, ramp_len}, ramp_rot,
                         stair_col, 4.0f);
  }

  /* ZONE 1B: VOLUMETRIC SUNBEAM SANCTUARY (x = -33..-19, z = +25..+37)
     Ultra-dark matte obsidian chamber with 1.1m tall narrow slit windows on
     the sunlit East & South walls plus overhead skylight slots aligned
     perpendicular to the 22-deg Golden Hour sun ({0.7306, 0.3746, 0.5708})
     so 5-6 razor-sharp diagonal volumetric shafts slice from upper apertures
     down onto the dark reflective floor.
     Press P to warp straight onto the interior observation platform.
   */
  {
    const glm::vec4 sanctuary_obsidian{0.042f, 0.046f, 0.056f, 0.88f};
    const glm::vec4 sanctuary_floor{0.048f, 0.054f, 0.066f, 0.18f};
    const glm::vec4 sanctuary_trim{0.055f, 0.060f, 0.074f, 0.32f};

    /* Ultra-dark polished obsidian floor dais for crisp light-shaft reflections */
    (void)SpawnStaticBox(world, {-26.0f, 0.08f, 31.0f}, {14.4f, 0.16f, 12.4f}, ident,
                         sanctuary_floor, 6.0f, SurfaceMaterialKind::BrushedMetal, 0.42f);

    /* Solid matte obsidian West back wall (deep shadow backdrop) */
    (void)SpawnStaticBox(world, {-33.0f, 4.80f, 31.0f}, {0.90f, 9.60f, 12.4f}, ident,
                         sanctuary_obsidian, 4.0f, SurfaceMaterialKind::Panel, 0.04f);

    /* Solid matte obsidian North wall with NE walk-in portal (x = -23.8..-19.4) */
    (void)SpawnStaticBox(world, {-28.5f, 4.80f, 25.0f}, {9.40f, 9.60f, 0.90f}, ident,
                         sanctuary_obsidian, 4.0f, SurfaceMaterialKind::Panel, 0.04f);
    (void)SpawnStaticBox(world, {-21.4f, 7.20f, 25.0f}, {5.00f, 4.80f, 0.90f}, ident,
                         sanctuary_obsidian, 2.0f, SurfaceMaterialKind::Panel, 0.04f);

    /* East sunlit wall (x = -19.0): doorway (z = 25.4..27.8) + 3 tall 1.10m slit windows */
    (void)SpawnStaticBox(world, {-19.0f, 7.10f, 26.40f}, {0.70f, 5.00f, 2.80f}, ident,
                         sanctuary_obsidian, 2.0f, SurfaceMaterialKind::Panel, 0.04f);
    const std::array<f32, 3> east_pier_zs = {{28.48f, 30.93f, 33.38f}};
    for (f32 pz : east_pier_zs) {
      (void)SpawnStaticBox(world, {-19.0f, 4.80f, pz}, {0.55f, 9.60f, 1.35f}, ident,
                           sanctuary_obsidian, 3.0f, SurfaceMaterialKind::Panel, 0.04f);
    }
    /* SE corner pier joining East and South walls */
    (void)SpawnStaticBox(world, {-19.0f, 4.80f, 36.10f}, {0.75f, 9.60f, 1.90f}, ident,
                         sanctuary_obsidian, 3.0f, SurfaceMaterialKind::Panel, 0.04f);
    /* East upper transom & low sill bounding the 1.10m x 7.0m slit apertures */
    (void)SpawnStaticBox(world, {-19.0f, 9.00f, 32.40f}, {0.65f, 1.20f, 9.20f}, ident,
                         sanctuary_trim, 3.0f, SurfaceMaterialKind::BrushedMetal, 0.35f);
    (void)SpawnStaticBox(world, {-19.0f, 0.70f, 32.40f}, {0.65f, 1.40f, 9.20f}, ident,
                         sanctuary_obsidian, 3.0f, SurfaceMaterialKind::Panel, 0.04f);

    /* South sunlit wall (z = 37.0): 4 tall 1.10m slit windows between dark obsidian piers */
    const std::array<f32, 4> south_pier_xs = {{-32.20f, -29.50f, -26.80f, -24.10f}};
    for (f32 px : south_pier_xs) {
      (void)SpawnStaticBox(world, {px, 4.80f, 37.0f}, {1.60f, 9.60f, 0.42f}, ident,
                           sanctuary_obsidian, 3.0f, SurfaceMaterialKind::Panel, 0.04f);
    }
    (void)SpawnStaticBox(world, {-20.85f, 4.80f, 37.0f}, {2.70f, 9.60f, 0.55f}, ident,
                         sanctuary_obsidian, 3.0f, SurfaceMaterialKind::Panel, 0.04f);
    /* South upper transom & low sill bounding the 1.10m x 7.0m slit apertures */
    (void)SpawnStaticBox(world, {-26.0f, 9.00f, 37.0f}, {14.4f, 1.20f, 0.65f}, ident,
                         sanctuary_trim, 4.0f, SurfaceMaterialKind::BrushedMetal, 0.35f);
    (void)SpawnStaticBox(world, {-26.0f, 0.70f, 37.0f}, {14.4f, 1.40f, 0.65f}, ident,
                         sanctuary_obsidian, 4.0f, SurfaceMaterialKind::Panel, 0.04f);

    /* Overhead skylight roof baffle slats aligned strictly perpendicular to
       Golden Hour horizontal sun vector (0.7880, 0.6157), clipped to roof bounds */
    {
      const glm::vec2 sun_h = glm::normalize(glm::vec2(0.7306f, 0.5708f));
      const glm::vec2 perp_h{-sun_h.y, sun_h.x};
      const f32 louver_yaw = -std::atan2(sun_h.y, sun_h.x);
      const glm::quat louver_rot = glm::angleAxis(louver_yaw, glm::vec3(0.0f, 1.0f, 0.0f));
      const f32 cx = -26.0f;
      const f32 cz = 31.0f;
      const f32 hx = 7.20f;
      const f32 hz = 6.20f;

      /* Solid shadow canopy directly over the NW observation platform */
      (void)SpawnStaticBox(world, {-30.3f, 9.55f, 27.3f}, {5.8f, 0.45f, 4.8f}, ident,
                           sanctuary_obsidian, 4.0f, SurfaceMaterialKind::Panel, 0.04f);

      /* 6 perpendicular baffle beams (1.35m wide, 2.70m pitch -> 5 crisp skylight slots) */
      const std::array<f32, 6> slat_offsets = {{-5.40f, -2.70f, 0.00f, 2.70f, 5.40f, 8.10f}};
      for (f32 s : slat_offsets) {
        const f32 tx0 = (-hx - s * sun_h.x) / perp_h.x;
        const f32 tx1 = (hx - s * sun_h.x) / perp_h.x;
        const f32 tz0 = (-hz - s * sun_h.y) / perp_h.y;
        const f32 tz1 = (hz - s * sun_h.y) / perp_h.y;
        const f32 t_min = std::max(std::min(tx0, tx1), std::min(tz0, tz1));
        const f32 t_max = std::min(std::max(tx0, tx1), std::max(tz0, tz1));
        if (t_max > t_min + 0.5f) {
          const f32 t_mid = 0.5f * (t_min + t_max);
          const f32 len = t_max - t_min;
          const f32 bx = cx + s * sun_h.x + t_mid * perp_h.x;
          const f32 bz = cz + s * sun_h.y + t_mid * perp_h.y;
          (void)SpawnStaticBox(world, {bx, 9.55f, bz}, {1.35f, 0.22f, len}, louver_rot,
                               sanctuary_obsidian, 4.0f, SurfaceMaterialKind::Panel, 0.04f);
        }
      }
    }

    /* Interior dark viewing colonnade / observation platform (x = -30.5, z = 27.5) */
    (void)SpawnStaticBox(world, {-30.5f, 0.28f, 27.5f}, {3.60f, 0.24f, 3.60f}, ident,
                         sanctuary_trim, 3.0f, SurfaceMaterialKind::BrushedMetal, 0.50f);
    (void)SpawnStaticBox(world, {-32.1f, 2.20f, 25.9f}, {0.38f, 3.80f, 0.38f}, ident,
                         sanctuary_obsidian, 2.0f, SurfaceMaterialKind::Panel, 0.06f);
    (void)SpawnStaticBox(world, {-28.9f, 2.20f, 25.9f}, {0.38f, 3.80f, 0.38f}, ident,
                         sanctuary_obsidian, 2.0f, SurfaceMaterialKind::Panel, 0.06f);
    (void)SpawnStaticBox(world, {-32.1f, 2.20f, 29.1f}, {0.38f, 3.80f, 0.38f}, ident,
                         sanctuary_obsidian, 2.0f, SurfaceMaterialKind::Panel, 0.06f);
    (void)SpawnStaticBox(world, {-30.5f, 4.18f, 25.9f}, {3.60f, 0.30f, 0.42f}, ident,
                         sanctuary_trim, 2.0f, SurfaceMaterialKind::BrushedMetal, 0.45f);
    (void)SpawnStaticBox(world, {-32.1f, 4.18f, 27.5f}, {0.42f, 0.30f, 3.60f}, ident,
                         sanctuary_trim, 2.0f, SurfaceMaterialKind::BrushedMetal, 0.45f);
    /* Subtle floor edge accent along the SE observation lip */
    (void)SpawnStaticBox(world, {-28.72f, 0.38f, 27.5f}, {0.06f, 0.05f, 3.50f}, ident,
                         {amber_glass.r, amber_glass.g, amber_glass.b, 0.20f}, 1.0f,
                         SurfaceMaterialKind::None, 0.20f, 0.90f, amber_glass, false);
    (void)SpawnStaticBox(world, {-30.5f, 0.38f, 29.28f}, {3.50f, 0.05f, 0.06f}, ident,
                         {amber_glass.r, amber_glass.g, amber_glass.b, 0.20f}, 1.0f,
                         SurfaceMaterialKind::None, 0.20f, 0.90f, amber_glass, false);

    /* Clear golden/cyan architectural portal frame beside the South Arrival Terrace left ramp */
    (void)SpawnStaticBox(world, {-18.35f, 2.38f, 25.35f}, {0.22f, 4.50f, 0.22f}, ident,
                         {amber_glass.r, amber_glass.g, amber_glass.b, 0.16f}, 1.0f,
                         SurfaceMaterialKind::None, 0.25f, 2.80f, amber_glass, false);
    (void)SpawnStaticBox(world, {-18.35f, 2.38f, 27.85f}, {0.22f, 4.50f, 0.22f}, ident,
                         {amber_glass.r, amber_glass.g, amber_glass.b, 0.16f}, 1.0f,
                         SurfaceMaterialKind::None, 0.25f, 2.80f, amber_glass, false);
    (void)SpawnStaticBox(world, {-18.35f, 4.66f, 26.60f}, {0.26f, 0.22f, 2.74f}, ident,
                         {cyan_glass.r, cyan_glass.g, cyan_glass.b, 0.16f}, 1.0f,
                         SurfaceMaterialKind::None, 0.25f, 2.60f, cyan_glass, false);
    /* Tall exterior golden beacon fin visible immediately from South Terrace spawn */
    (void)SpawnStaticBox(world, {-18.35f, 7.10f, 24.75f}, {0.24f, 5.20f, 0.24f}, ident,
                         {amber_glass.r, amber_glass.g, amber_glass.b, 0.16f}, 1.0f,
                         SurfaceMaterialKind::None, 0.25f, 2.40f, amber_glass, false);
    /* Glowing amber threshold guide strip from the foot of the left ramp into the Sanctuary */
    (void)SpawnEnergyBarrier(world, {-15.4f, 0.14f, 26.6f}, {6.4f, 0.08f, 0.45f}, ident,
                             amber_glass, 0.62f, 1.80f, false);
  }

  /* ZONE 2: CENTRAL KINETIC ATRIUM (Spire, Twin Pendulums, Crate Citadel) */
  (void)SpawnStaticBox(world, {0.0f, 0.40f, -24.0f}, {6.8f, 0.80f, 6.8f}, ident, deck_col, 4.0f);
  (void)SpawnStaticBox(world, {0.0f, 1.20f, -24.0f}, {4.6f, 0.80f, 4.6f}, ident, deck_col, 3.0f);
  (void)SpawnStaticBox(world, {0.0f, 2.00f, -24.0f}, {2.8f, 0.80f, 2.8f}, ident, steel_col, 2.0f,
                       SurfaceMaterialKind::BrushedMetal, 0.85f);
  (void)SpawnStaticCylinder(world, {0.0f, 8.20f, -24.0f}, {1.6f, 11.6f, 1.6f}, steel_col, 3.0f,
                            SurfaceMaterialKind::BrushedMetal, 0.88f);
  (void)SpawnStaticBox(world, {-1.35f, 6.20f, -24.0f}, {0.50f, 7.6f, 1.10f}, ident, steel_col, 2.0f,
                       SurfaceMaterialKind::BrushedMetal, 0.85f);
  (void)SpawnStaticBox(world, {1.35f, 6.20f, -24.0f}, {0.50f, 7.6f, 1.10f}, ident, steel_col, 2.0f,
                       SurfaceMaterialKind::BrushedMetal, 0.85f);
  (void)SpawnStaticBox(world, {0.0f, 6.20f, -25.35f}, {1.10f, 7.6f, 0.50f}, ident, steel_col, 2.0f,
                       SurfaceMaterialKind::BrushedMetal, 0.85f);
  (void)SpawnStaticBox(world, {0.0f, 6.20f, -22.65f}, {1.10f, 7.6f, 0.50f}, ident, steel_col, 2.0f,
                       SurfaceMaterialKind::BrushedMetal, 0.85f);

  out.reactor_core = world.Create();
  {
    auto &tr = mosaic::ecs::AddTransform(world, out.reactor_core);
    tr.position = {0.0f, 7.50f, -24.0f};
    tr.scale = {1.55f, 1.55f, 1.55f};
    tr.dirty = true;
    world.Add<RenderVisual>(out.reactor_core, RenderVisual{
                                                  .mesh = MeshKind::Sphere,
                                                  .surface = SurfaceMaterialKind::BrushedMetal,
                                                  .color = {0.30f, 0.94f, 1.00f, 0.10f},
                                                  .uv_scale = 2.0f,
                                                  .normal_scale = 0.40f,
                                                  .metallic = 0.35f,
                                                  .emissive_strength = 4.2f,
                                                  .emissive_color = {0.30f, 0.94f, 1.00f},
                                                  .casts_shadow = false,
                                                  .allow_parallax = false,
                                                  .is_beacon = true,
                                              });
  }

  out.spire_beacon = world.Create();
  {
    auto &tr = mosaic::ecs::AddTransform(world, out.spire_beacon);
    tr.position = {0.0f, 15.20f, -24.0f};
    tr.scale = {1.10f, 1.10f, 1.10f};
    tr.dirty = true;
    world.Add<RenderVisual>(out.spire_beacon, RenderVisual{
                                                  .mesh = MeshKind::Sphere,
                                                  .surface = SurfaceMaterialKind::BrushedMetal,
                                                  .color = {1.00f, 0.82f, 0.38f, 0.10f},
                                                  .uv_scale = 2.0f,
                                                  .normal_scale = 0.40f,
                                                  .metallic = 0.45f,
                                                  .emissive_strength = 3.8f,
                                                  .emissive_color = {1.00f, 0.82f, 0.38f},
                                                  .casts_shadow = false,
                                                  .allow_parallax = false,
                                                  .is_beacon = true,
                                              });
  }

  /* Parent-Child Rotating ECS Hierarchy Rings around (0, 7.5, -24) */
  {
    const auto spire_root = world.Create();
    auto &rtr = mosaic::ecs::AddTransform(world, spire_root);
    rtr.position = {0.0f, 7.50f, -24.0f};
    rtr.dirty = true;

    out.spire_ring_outer = world.Create();
    (void)mosaic::ecs::AddTransform(world, out.spire_ring_outer);
    mosaic::world::SetParent(world, out.spire_ring_outer, spire_root);

    out.spire_ring_mid = world.Create();
    (void)mosaic::ecs::AddTransform(world, out.spire_ring_mid);
    mosaic::world::SetParent(world, out.spire_ring_mid, spire_root);

    out.spire_ring_inner = world.Create();
    (void)mosaic::ecs::AddTransform(world, out.spire_ring_inner);
    mosaic::world::SetParent(world, out.spire_ring_inner, out.spire_ring_mid);

    constexpr f32 kTwoPi = 6.28318530718f;
    for (u32 i = 0u; i < 8u; ++i) {
      const f32 ang = (static_cast<f32>(i) / 8.0f) * kTwoPi;
      const auto seg = world.Create();
      auto &str = mosaic::ecs::AddTransform(world, seg);
      str.position = {std::cos(ang) * 3.80f, 0.0f, std::sin(ang) * 3.80f};
      str.rotation = glm::angleAxis(-ang, glm::vec3(0.0f, 1.0f, 0.0f));
      str.scale = {0.32f, 0.32f, 1.35f};
      str.dirty = true;
      mosaic::world::SetParent(world, seg, out.spire_ring_outer);
      world.Add<RenderVisual>(seg, RenderVisual{
                                       .mesh = MeshKind::Box,
                                       .surface = SurfaceMaterialKind::BrushedMetal,
                                       .color = {0.72f, 0.78f, 0.86f, 0.22f},
                                       .uv_scale = 2.0f,
                                       .normal_scale = 0.65f,
                                       .metallic = 0.92f,
                                       .blocks_camera = false,
                                   });
    }
    for (u32 i = 0u; i < 6u; ++i) {
      const f32 ang = (static_cast<f32>(i) / 6.0f) * kTwoPi;
      const auto seg = world.Create();
      auto &str = mosaic::ecs::AddTransform(world, seg);
      str.position = {std::cos(ang) * 2.60f, 0.0f, std::sin(ang) * 2.60f};
      str.rotation = glm::angleAxis(-ang, glm::vec3(0.0f, 1.0f, 0.0f));
      str.scale = {0.24f, 0.24f, 1.10f};
      str.dirty = true;
      mosaic::world::SetParent(world, seg, out.spire_ring_mid);
      world.Add<RenderVisual>(seg, RenderVisual{
                                       .mesh = MeshKind::Box,
                                       .surface = SurfaceMaterialKind::BrushedMetal,
                                       .color = {0.22f, 0.92f, 1.00f, 0.16f},
                                       .metallic = 0.55f,
                                       .emissive_strength = 2.6f,
                                       .emissive_color = {0.22f, 0.92f, 1.00f},
                                       .casts_shadow = false,
                                       .blocks_camera = false,
                                   });
    }
    for (u32 i = 0u; i < 4u; ++i) {
      const f32 ang = (static_cast<f32>(i) / 4.0f) * kTwoPi;
      const auto seg = world.Create();
      auto &str = mosaic::ecs::AddTransform(world, seg);
      str.position = {0.0f, std::cos(ang) * 1.65f, std::sin(ang) * 1.65f};
      str.rotation = glm::angleAxis(ang, glm::vec3(1.0f, 0.0f, 0.0f));
      str.scale = {0.22f, 0.22f, 0.90f};
      str.dirty = true;
      mosaic::world::SetParent(world, seg, out.spire_ring_inner);
      world.Add<RenderVisual>(seg, RenderVisual{
                                       .mesh = MeshKind::Box,
                                       .surface = SurfaceMaterialKind::BrushedMetal,
                                       .color = {1.00f, 0.72f, 0.24f, 0.18f},
                                       .metallic = 0.65f,
                                       .emissive_strength = 2.8f,
                                       .emissive_color = {1.00f, 0.72f, 0.24f},
                                       .casts_shadow = false,
                                       .blocks_camera = false,
                                   });
    }
  }

  /* 2B. Twin Counter-Swinging Heavy Wrecking Pendulums (z = +2.0, y = 7.5m gantry) */
  (void)SpawnStaticBox(world, {-10.5f, 3.75f, 2.0f}, {1.2f, 7.50f, 1.6f}, ident, steel_col, 3.0f,
                       SurfaceMaterialKind::BrushedMetal, 0.85f);
  (void)SpawnStaticBox(world, {10.5f, 3.75f, 2.0f}, {1.2f, 7.50f, 1.6f}, ident, steel_col, 3.0f,
                       SurfaceMaterialKind::BrushedMetal, 0.85f);
  (void)SpawnStaticBox(world, {0.0f, 7.85f, 2.0f}, {22.4f, 0.70f, 0.90f}, ident, steel_col, 6.0f,
                       SurfaceMaterialKind::BrushedMetal, 0.85f);

  const std::array<glm::vec3, kPendulumCount> pendulum_init_pos = {{
      {-7.5f, 3.65f, 2.0f},
      {1.5f, 3.65f, 2.0f},
  }};
  for (u32 p = 0u; p < kPendulumCount; ++p) {
    const auto pe = world.Create();
    out.pendulums[p] = pe;
    auto &tr = mosaic::ecs::AddTransform(world, pe);
    tr.position = pendulum_init_pos[p];
    tr.scale = {1.10f, 1.10f, 1.10f};
    tr.dirty = true;

    auto &col = world.Add<mosaic::ecs::ColliderComponent>(pe);
    col.shape = mosaic::ecs::ColliderShape::Sphere;
    col.radius = 0.5f;
    col.restitution = 0.55f;
    col.friction = 0.25f;

    auto &rb = world.Add<mosaic::ecs::RigidbodyComponent>(pe);
    rb.motion_type = mosaic::ecs::MotionType::Dynamic;
    rb.mass = 20.0f;
    rb.ccd = true;

    auto &jc = world.Add<mosaic::ecs::JointComponent>(pe);
    jc.type = mosaic::ecs::JointType::Distance;
    jc.connected_entity = mosaic::ecs::InvalidEntity;
    jc.anchor_a = {0.0f, 0.0f, 0.0f};
    jc.anchor_b = kPendulumAnchors[p];
    jc.enable_limits = true;
    jc.min_limit = 4.55f;
    jc.max_limit = 4.65f;
    jc.enabled = true;

    auto &mref = world.Add<mosaic::ecs::RenderMeshRefComponent>(pe);
    mref.mesh = sphere_mesh;
    mref.material = pendulum_material;
    mref.visible = true;
    mref.casts_shadow = true;
  }

  /* 2C. Giant Destructible Crate Citadel (43 dynamic rigidbodies) */
  {
    constexpr f32 kCrateSize = 0.90f;
    constexpr f32 kGap = 0.96f;
    const glm::vec4 crate_a{0.86f, 0.44f, 0.16f, 0.48f};
    const glm::vec4 crate_b{0.20f, 0.62f, 0.84f, 0.48f};
    const glm::vec4 crate_c{0.84f, 0.70f, 0.22f, 0.48f};

    for (int row = 0; row < 5; ++row) {
      const int count = 5 - row;
      const f32 y = 0.45f + static_cast<f32>(row) * 0.92f;
      for (int col = 0; col < count; ++col) {
        const f32 x = (static_cast<f32>(col) - static_cast<f32>(count - 1) * 0.5f) * kGap;
        const glm::vec4 c = ((row + col) % 2 == 0) ? crate_a : crate_b;
        (void)SpawnDynamicCrate(world, {x, y, -6.0f}, kCrateSize, c);
      }
    }
    for (int row = 0; row < 4; ++row) {
      const int count = 4 - row;
      const f32 y = 0.45f + static_cast<f32>(row) * 0.92f;
      for (int col = 0; col < count; ++col) {
        const f32 x = (static_cast<f32>(col) - static_cast<f32>(count - 1) * 0.5f) * kGap;
        const glm::vec4 c = ((row + col) % 2 == 0) ? crate_c : crate_b;
        (void)SpawnDynamicCrate(world, {x, y, -7.2f}, kCrateSize, c);
      }
    }
    const std::array<f32, 2> tower_xs = {{-4.6f, 4.6f}};
    for (f32 tx : tower_xs) {
      for (int tier = 0; tier < 2; ++tier) {
        const f32 y = 0.45f + static_cast<f32>(tier) * 0.92f;
        for (int dx = 0; dx < 2; ++dx) {
          for (int dz = 0; dz < 2; ++dz) {
            const f32 ox = (dx == 0) ? -0.48f : 0.48f;
            const f32 oz = (dz == 0) ? -0.48f : 0.48f;
            const glm::vec4 c = ((tier + dx + dz) % 2 == 0) ? crate_a : crate_c;
            (void)SpawnDynamicCrate(world, {tx + ox, y, -6.4f + oz}, kCrateSize, c);
          }
        }
      }
      (void)SpawnDynamicCrate(world, {tx, 2.29f, -6.4f}, kCrateSize, crate_b);
    }
  }

  /* 2D. 3 Chained Boost Pads (Atrium -> Mid Deck -> High Skybridge) */
  out.boost_pads[0] = SpawnBoostPad(world, {13.0f, 0.08f, 15.0f}, {13.0f, 0.65f, 15.0f}, 11.5f);
  out.boost_pads[1] = SpawnBoostPad(world, {22.0f, 3.65f, 3.0f}, {22.0f, 4.25f, 3.0f}, 11.5f);
  out.boost_pads[2] = SpawnBoostPad(world, {-14.0f, 0.08f, 15.0f}, {-14.0f, 0.65f, 15.0f}, 13.8f);

  /* ZONE 3: WEST CATHEDRAL OF LIGHT & PBR CALIBRATION GALLERY (x = -44..-18) */
  const std::array<f32, 2> colonnade_xs = {{-21.0f, -41.0f}};
  for (f32 px : colonnade_xs) {
    for (int k = 0; k < 7; ++k) {
      const f32 pz = -22.5f + static_cast<f32>(k) * 7.5f;
      (void)SpawnStaticCylinder(world, {px, 4.50f, pz}, {1.4f, 9.00f, 1.4f}, limestone_col, 3.0f,
                                SurfaceMaterialKind::Panel, 0.04f);
      (void)SpawnStaticBox(world, {px, 0.30f, pz}, {2.0f, 0.60f, 2.0f}, ident, limestone_col, 2.0f,
                           SurfaceMaterialKind::Panel, 0.04f);
      (void)SpawnStaticBox(world, {px, 8.75f, pz}, {2.0f, 0.50f, 2.0f}, ident, limestone_col, 2.0f,
                           SurfaceMaterialKind::Panel, 0.04f);
    }
    (void)SpawnStaticBox(world, {px, 9.45f, 0.0f}, {1.8f, 0.90f, 47.0f}, ident, limestone_col,
                         12.0f, SurfaceMaterialKind::Panel, 0.04f);
  }
  /* 13 Overhead Clerestory Louver Beams carving dramatic Volumetric God Rays */
  for (int k = 0; k < 13; ++k) {
    const f32 bz = -22.5f + static_cast<f32>(k) * 3.75f;
    (void)SpawnStaticBox(world, {-31.0f, 9.40f, bz}, {21.8f, 0.80f, 0.65f}, ident, limestone_col,
                         6.0f, SurfaceMaterialKind::Panel, 0.04f);
  }
  /* 6 Alternating Cyan / Amber Translucent Energy Glass Arches */
  for (int k = 0; k < 6; ++k) {
    const f32 az = -18.75f + static_cast<f32>(k) * 7.50f;
    const glm::vec3 tint = (k % 2 == 0) ? cyan_glass : amber_glass;
    (void)SpawnEnergyBarrier(world, {-21.0f, 6.80f, az}, {0.10f, 3.20f, 5.40f}, ident, tint, 0.30f,
                             0.60f, false);
  }
  (void)SpawnStaticBox(world, {-22.75f, 6.95f, 11.25f}, {5.5f, 0.50f, 5.5f}, ident, deck_col, 3.0f);

  /* 8-Station PBR Material Calibration Row (metallic 0.0->1.0, roughness 0.08->0.90) */
  struct PbrSpecimen {
    f32 z;
    f32 metallic;
    f32 roughness;
    glm::vec3 rgb;
  };
  const std::array<PbrSpecimen, 8> pbr_row = {{
      {-17.5f, 0.00f, 0.08f, {0.86f, 0.88f, 0.90f}},
      {-12.5f, 0.00f, 0.30f, {0.22f, 0.52f, 0.78f}},
      {-7.5f, 0.00f, 0.60f, {0.76f, 0.72f, 0.66f}},
      {-2.5f, 0.00f, 0.90f, {0.28f, 0.30f, 0.33f}},
      {2.5f, 1.00f, 0.08f, {0.92f, 0.94f, 0.96f}},
      {7.5f, 1.00f, 0.25f, {0.74f, 0.77f, 0.82f}},
      {12.5f, 1.00f, 0.55f, {0.82f, 0.60f, 0.34f}},
      {17.5f, 1.00f, 0.85f, {0.36f, 0.38f, 0.42f}},
  }};
  for (const auto &spec : pbr_row) {
    (void)SpawnStaticCylinder(world, {-31.0f, 0.55f, spec.z}, {1.35f, 1.10f, 1.35f},
                              {0.24f, 0.27f, 0.32f, 0.30f}, 2.0f, SurfaceMaterialKind::BrushedMetal,
                              0.84f);
    const auto sphere_e = world.Create();
    auto &str = mosaic::ecs::AddTransform(world, sphere_e);
    str.position = {-31.0f, 1.90f, spec.z};
    str.scale = {1.10f, 1.10f, 1.10f};
    str.dirty = true;
    auto &scol = world.Add<mosaic::ecs::ColliderComponent>(sphere_e);
    scol.shape = mosaic::ecs::ColliderShape::Sphere;
    scol.radius = 0.5f;
    auto &srb = world.Add<mosaic::ecs::RigidbodyComponent>(sphere_e);
    srb.motion_type = mosaic::ecs::MotionType::Static;
    world.Add<RenderVisual>(sphere_e,
                            RenderVisual{
                                .mesh = MeshKind::Sphere,
                                .surface = SurfaceMaterialKind::None,
                                .color = {spec.rgb.r, spec.rgb.g, spec.rgb.b, spec.roughness},
                                .metallic = spec.metallic,
                                .allow_parallax = false,
                            });
    (void)SpawnStaticBox(world, {-35.0f, 1.20f, spec.z}, {0.60f, 2.40f, 1.40f}, ident,
                         {spec.rgb.r, spec.rgb.g, spec.rgb.b, spec.roughness}, 1.0f,
                         SurfaceMaterialKind::None, spec.metallic);
  }

  /* ZONE 4: EAST VERTICAL PARKOUR, CROUCH LASER TUNNEL & 40M HIGH SKYBRIDGE */
  (void)SpawnStaticBox(world, {28.0f, 3.30f, 2.0f}, {16.0f, 0.60f, 24.0f}, ident, deck_col, 8.0f);
  const std::array<f32, 2> pier_xs = {{21.0f, 35.0f}};
  const std::array<f32, 3> pier_zs = {{-9.0f, 2.0f, 13.0f}};
  for (f32 px : pier_xs) {
    for (f32 pz : pier_zs) {
      (void)SpawnStaticBox(world, {px, 1.50f, pz}, {1.2f, 3.00f, 1.2f}, ident, steel_col, 2.0f,
                           SurfaceMaterialKind::BrushedMetal, 0.78f);
    }
  }
  for (int i = 0; i < 12; ++i) {
    const f32 h = 0.30f * static_cast<f32>(i + 1);
    const f32 z = 22.625f - static_cast<f32>(i) * 0.75f;
    (void)SpawnStaticBox(world, {24.5f, h * 0.5f, z}, {5.0f, h, 0.75f}, ident, stair_col, 3.0f);
  }
  {
    const f32 dy = 3.60f;
    const f32 dz = 8.50f;
    const f32 slope_rad = std::atan2(dy, dz);
    const f32 ramp_len = std::sqrt(dz * dz + dy * dy);
    const glm::quat ramp_rot = glm::angleAxis(-slope_rad, glm::vec3(1.0f, 0.0f, 0.0f));
    (void)SpawnStaticBox(world, {24.50f, 1.662f, -14.192f}, {5.0f, 0.30f, ramp_len}, ramp_rot,
                         stair_col, 4.0f);
  }
  for (int i = 0; i < 12; ++i) {
    const f32 h = 0.30f * static_cast<f32>(i + 1);
    const f32 z = -7.625f + static_cast<f32>(i) * 0.75f;
    (void)SpawnStaticBox(world, {33.5f, 3.60f + h * 0.5f, z}, {4.0f, h, 0.75f}, ident, stair_col,
                         3.0f);
  }
  (void)SpawnStaticBox(world, {28.0f, 6.95f, 6.60f}, {16.0f, 0.50f, 11.2f}, ident, deck_col, 6.0f);

  (void)SpawnStaticBox(world, {37.0f, 1.80f, 0.0f}, {0.60f, 3.60f, 16.0f}, ident, wall_col, 4.0f,
                       SurfaceMaterialKind::Panel, 0.08f);
  (void)SpawnStaticBox(world, {42.0f, 1.80f, 0.0f}, {0.60f, 3.60f, 16.0f}, ident, wall_col, 4.0f,
                       SurfaceMaterialKind::Panel, 0.08f);
  (void)SpawnStaticBox(world, {39.5f, 2.425f, 0.0f}, {4.40f, 2.35f, 12.0f}, ident, steel_col, 4.0f,
                       SurfaceMaterialKind::BrushedMetal, 0.75f);
  const std::array<f32, 3> laser_zs = {{-5.8f, 0.0f, 5.8f}};
  for (f32 lz : laser_zs) {
    const auto le = world.Create();
    auto &ltr = mosaic::ecs::AddTransform(world, le);
    ltr.position = {39.5f, 1.28f, lz};
    ltr.scale = {4.30f, 0.08f, 0.08f};
    ltr.dirty = true;
    world.Add<RenderVisual>(le, RenderVisual{
                                    .mesh = MeshKind::Box,
                                    .surface = SurfaceMaterialKind::None,
                                    .color = {1.00f, 0.18f, 0.14f, 0.15f},
                                    .metallic = 0.20f,
                                    .emissive_strength = 4.0f,
                                    .emissive_color = {1.00f, 0.16f, 0.12f},
                                    .casts_shadow = false,
                                    .blocks_camera = false,
                                    .allow_parallax = false,
                                });
  }

  (void)SpawnStaticBox(world, {0.0f, 6.95f, 10.0f}, {40.0f, 0.50f, 4.40f}, ident, deck_col, 14.0f);
  (void)SpawnStaticBox(world, {0.0f, 6.66f, 7.86f}, {39.6f, 0.08f, 0.12f}, ident,
                       {cyan_glass.r, cyan_glass.g, cyan_glass.b, 0.12f}, 1.0f,
                       SurfaceMaterialKind::None, 0.25f, 3.0f, cyan_glass, false);
  (void)SpawnStaticBox(world, {0.0f, 6.66f, 12.14f}, {39.6f, 0.08f, 0.12f}, ident,
                       {cyan_glass.r, cyan_glass.g, cyan_glass.b, 0.12f}, 1.0f,
                       SurfaceMaterialKind::None, 0.25f, 3.0f, cyan_glass, false);
  (void)SpawnEnergyBarrier(world, {0.0f, 7.80f, 7.86f}, {39.2f, 1.20f, 0.10f}, ident, cyan_glass);
  (void)SpawnEnergyBarrier(world, {0.0f, 7.80f, 12.14f}, {39.2f, 1.20f, 0.10f}, ident, cyan_glass);
  for (int sx = -15; sx <= 15; sx += 5) {
    const f32 fx = static_cast<f32>(sx);
    (void)SpawnStaticBox(world, {fx, 7.80f, 7.86f}, {0.18f, 1.20f, 0.18f}, ident, steel_col, 1.0f,
                         SurfaceMaterialKind::BrushedMetal, 0.85f);
    (void)SpawnStaticBox(world, {fx, 7.80f, 12.14f}, {0.18f, 1.20f, 0.18f}, ident, steel_col, 1.0f,
                         SurfaceMaterialKind::BrushedMetal, 0.85f);
  }

  /* ZONE 5: NORTH TACTICAL PROVING GROUNDS (Cover Bunkers + 7 Elevated Targets) */
  const std::array<glm::vec2, 6> bunker_coords = {{
      {-11.0f, -31.0f},
      {0.0f, -31.0f},
      {11.0f, -31.0f},
      {-16.0f, -37.0f},
      {16.0f, -37.0f},
      {0.0f, -38.5f},
  }};
  for (const glm::vec2 &bc : bunker_coords) {
    (void)SpawnStaticBox(world, {bc.x, 0.575f, bc.y}, {3.20f, 1.15f, 1.00f}, ident, bunker_col,
                         2.0f, SurfaceMaterialKind::Panel, 0.18f);
    (void)SpawnEnergyBarrier(world, {bc.x, 1.60f, bc.y}, {3.10f, 0.90f, 0.08f}, ident, cyan_glass);
  }

  (void)SpawnStaticBox(world, {-18.0f, 1.60f, -42.5f}, {6.0f, 3.20f, 3.0f}, ident, deck_col, 3.0f);
  (void)SpawnStaticBox(world, {0.0f, 2.00f, -43.0f}, {8.0f, 4.00f, 3.0f}, ident, deck_col, 4.0f);
  (void)SpawnStaticBox(world, {18.0f, 1.60f, -42.5f}, {6.0f, 3.20f, 3.0f}, ident, deck_col, 3.0f);
  const std::array<glm::vec3, 7> target_positions = {{
      {-19.5f, 3.20f, -42.5f},
      {-16.5f, 3.20f, -42.5f},
      {-2.5f, 4.00f, -43.0f},
      {0.0f, 4.00f, -43.0f},
      {2.5f, 4.00f, -43.0f},
      {16.5f, 3.20f, -42.5f},
      {19.5f, 3.20f, -42.5f},
  }};
  for (const glm::vec3 &tp : target_positions) {
    SpawnTargetPedestal(world, tp);
  }

  /* ZONE 6: PERIMETER BRUTALIST SKYLINE (7m Coffered Walls, 14m Towers, Pylons) */
  (void)SpawnStaticBox(world, {0.0f, 2.25f, -48.0f}, {97.4f, 4.50f, 1.40f}, ident, wall_col, 24.0f,
                       SurfaceMaterialKind::Panel, 0.08f);
  (void)SpawnStaticBox(world, {0.0f, 2.25f, 48.0f}, {97.4f, 4.50f, 1.40f}, ident, wall_col, 24.0f,
                       SurfaceMaterialKind::Panel, 0.08f);
  (void)SpawnStaticBox(world, {-48.0f, 2.25f, 0.0f}, {1.40f, 4.50f, 97.4f}, ident, wall_col, 24.0f,
                       SurfaceMaterialKind::Panel, 0.08f);
  (void)SpawnStaticBox(world, {48.0f, 2.25f, 0.0f}, {1.40f, 4.50f, 97.4f}, ident, wall_col, 24.0f,
                       SurfaceMaterialKind::Panel, 0.08f);

  (void)SpawnStaticBox(world, {0.0f, 5.75f, -48.3f}, {97.4f, 2.50f, 0.80f}, ident, wall_col, 24.0f,
                       SurfaceMaterialKind::Panel, 0.08f);
  (void)SpawnStaticBox(world, {0.0f, 5.75f, 48.3f}, {97.4f, 2.50f, 0.80f}, ident, wall_col, 24.0f,
                       SurfaceMaterialKind::Panel, 0.08f);
  (void)SpawnStaticBox(world, {-48.3f, 5.75f, 0.0f}, {0.80f, 2.50f, 97.4f}, ident, wall_col, 24.0f,
                       SurfaceMaterialKind::Panel, 0.08f);
  (void)SpawnStaticBox(world, {48.3f, 5.75f, 0.0f}, {0.80f, 2.50f, 97.4f}, ident, wall_col, 24.0f,
                       SurfaceMaterialKind::Panel, 0.08f);

  for (int p = -36; p <= 36; p += 12) {
    const f32 fp = static_cast<f32>(p);
    (void)SpawnStaticBox(world, {fp, 3.60f, -47.0f}, {1.20f, 7.20f, 0.80f}, ident, steel_col, 2.0f,
                         SurfaceMaterialKind::Panel, 0.14f);
    (void)SpawnStaticBox(world, {fp, 3.60f, 47.0f}, {1.20f, 7.20f, 0.80f}, ident, steel_col, 2.0f,
                         SurfaceMaterialKind::Panel, 0.14f);
    (void)SpawnStaticBox(world, {-47.0f, 3.60f, fp}, {0.80f, 7.20f, 1.20f}, ident, steel_col, 2.0f,
                         SurfaceMaterialKind::Panel, 0.14f);
    (void)SpawnStaticBox(world, {47.0f, 3.60f, fp}, {0.80f, 7.20f, 1.20f}, ident, steel_col, 2.0f,
                         SurfaceMaterialKind::Panel, 0.14f);
  }

  const std::array<glm::vec2, 4> corners = {{
      {-46.0f, -46.0f},
      {46.0f, -46.0f},
      {-46.0f, 46.0f},
      {46.0f, 46.0f},
  }};
  for (const glm::vec2 &c : corners) {
    (void)SpawnStaticBox(world, {c.x, 3.75f, c.y}, {4.0f, 7.50f, 4.0f}, ident, wall_col, 3.0f,
                         SurfaceMaterialKind::Panel, 0.08f);
    (void)SpawnStaticBox(world, {c.x, 10.25f, c.y}, {2.8f, 5.50f, 2.8f}, ident, steel_col, 3.0f,
                         SurfaceMaterialKind::BrushedMetal, 0.72f);
    (void)SpawnStaticBox(world, {c.x, 13.50f, c.y}, {2.0f, 1.00f, 2.0f}, ident,
                         {1.00f, 0.72f, 0.30f, 0.16f}, 1.0f, SurfaceMaterialKind::None, 0.25f, 3.2f,
                         {1.00f, 0.72f, 0.30f}, false);
  }

  struct PylonSpec {
    glm::vec3 pos;
    glm::vec3 strip_offset;
    glm::vec3 strip_size;
    bool cyan;
  };
  const std::array<PylonSpec, 8> pylons = {{
      {{-24.0f, 5.75f, -47.2f}, {0.0f, 0.0f, 0.85f}, {0.35f, 8.0f, 0.20f}, true},
      {{24.0f, 5.75f, -47.2f}, {0.0f, 0.0f, 0.85f}, {0.35f, 8.0f, 0.20f}, false},
      {{-24.0f, 5.75f, 47.2f}, {0.0f, 0.0f, -0.85f}, {0.35f, 8.0f, 0.20f}, false},
      {{24.0f, 5.75f, 47.2f}, {0.0f, 0.0f, -0.85f}, {0.35f, 8.0f, 0.20f}, true},
      {{-47.2f, 5.75f, -24.0f}, {0.85f, 0.0f, 0.0f}, {0.20f, 8.0f, 0.35f}, true},
      {{-47.2f, 5.75f, 24.0f}, {0.85f, 0.0f, 0.0f}, {0.20f, 8.0f, 0.35f}, false},
      {{47.2f, 5.75f, -24.0f}, {-0.85f, 0.0f, 0.0f}, {0.20f, 8.0f, 0.35f}, false},
      {{47.2f, 5.75f, 24.0f}, {-0.85f, 0.0f, 0.0f}, {0.20f, 8.0f, 0.35f}, true},
  }};
  for (const auto &py : pylons) {
    (void)SpawnStaticBox(world, py.pos, {1.6f, 11.5f, 1.6f}, ident, steel_col, 3.0f,
                         SurfaceMaterialKind::BrushedMetal, 0.78f);
    const glm::vec3 scol =
        py.cyan ? glm::vec3{0.18f, 0.90f, 1.00f} : glm::vec3{1.00f, 0.64f, 0.22f};
    (void)SpawnStaticBox(world, py.pos + py.strip_offset, py.strip_size, ident,
                         {scol.r, scol.g, scol.b, 0.15f}, 1.0f, SurfaceMaterialKind::None, 0.20f,
                         3.4f, scol, false);
  }

  /* 12 Autonomous AI Sentinel Patrol Routes across all 6 zones */
  const std::array<std::array<glm::vec3, 3>, kSentinelCount> sentinel_routes = {{
      {{{-22.0f, kSentinelHeight, -33.8f},
        {-6.0f, kSentinelHeight, -33.8f},
        {-11.0f, kSentinelHeight, -35.2f}}},
      {{{22.0f, kSentinelHeight, -33.8f},
        {6.0f, kSentinelHeight, -33.8f},
        {11.0f, kSentinelHeight, -35.2f}}},
      {{{-8.5f, kSentinelHeight, -34.5f},
        {8.5f, kSentinelHeight, -34.5f},
        {0.0f, kSentinelHeight, -36.0f}}},
      {{{-7.5f, kSentinelHeight, -19.0f},
        {-7.5f, kSentinelHeight, -28.5f},
        {-15.0f, kSentinelHeight, -24.0f}}},
      {{{7.5f, kSentinelHeight, -19.0f},
        {7.5f, kSentinelHeight, -28.5f},
        {15.0f, kSentinelHeight, -24.0f}}},
      {{{-15.5f, kSentinelHeight, -12.0f},
        {-15.5f, kSentinelHeight, 10.0f},
        {-13.0f, kSentinelHeight, -1.0f}}},
      {{{15.5f, kSentinelHeight, -12.0f},
        {15.5f, kSentinelHeight, 10.0f},
        {13.0f, kSentinelHeight, -1.0f}}},
      {{{-8.5f, kSentinelHeight, 21.5f},
        {8.5f, kSentinelHeight, 21.5f},
        {0.0f, kSentinelHeight, 14.5f}}},
      {{{-26.0f, kSentinelHeight, -20.0f},
        {-26.0f, kSentinelHeight, 20.0f},
        {-24.0f, kSentinelHeight, 0.0f}}},
      {{{-44.5f, kSentinelHeight, -22.0f},
        {-44.5f, kSentinelHeight, 22.0f},
        {-43.5f, kSentinelHeight, 0.0f}}},
      {{{27.5f, kSentinelHeight, -6.0f},
        {27.5f, kSentinelHeight, 10.0f},
        {31.5f, kSentinelHeight, 2.0f}}},
      {{{44.5f, kSentinelHeight, -20.0f},
        {44.5f, kSentinelHeight, 20.0f},
        {44.0f, kSentinelHeight, 0.0f}}},
  }};
  for (u32 i = 0u; i < kSentinelCount; ++i) {
    (void)SpawnSentinelBot(world, sentinel_routes[i], static_cast<f32>(i) * 0.78f);
  }

  /* What the camera may look through gets a collision layer that the camera arm skips. */
  for (auto [e, vis, col] : world.View<const RenderVisual, mosaic::ecs::ColliderComponent>()) {
    (void)e;
    if (!vis.blocks_camera || vis.blend_mode != mosaic::gfx::MaterialBlendMode::Opaque) {
      col.layer = kSeeThroughLayer;
    }
  }
  return out;
}

void BuildArenaLights(TpsSampleState &state, const mosaic::ecs::World &world,
                      const LightingPreset &preset,
                      std::vector<mosaic::gfx_3d::GpuLight> &out_lights) {
  const f32 ks = preset.arch_key_scale;
  const f32 as = preset.arch_accent_scale;
  const glm::vec3 &warm = preset.warm_accent;
  const glm::vec3 &cool = preset.cool_accent;
  const glm::vec3 &hero = preset.hero_rim_accent;

  const std::array<glm::vec2, 4> tower_xy = {{
      {-42.0f, -42.0f},
      {42.0f, -42.0f},
      {-42.0f, 42.0f},
      {42.0f, 42.0f},
  }};

  const u32 preset_idx = state.active_lighting_preset % kLightingPresetCount;
  if (state.cached_light_preset != preset_idx) {
    state.static_lights.clear();
    auto push_static = [&state](const mosaic::gfx_3d::GpuLight &l) {
      if (state.static_lights.size() < mosaic::gfx_3d::kMaxClusteredLights) {
        state.static_lights.push_back(l);
      }
    };

    /* 1. Central Courtyard & Pendulum Gantry (8 lights) */
    const std::array<glm::vec3, 4> gantry_spots = {{
        {-8.0f, 12.0f, 5.5f},
        {8.0f, 12.0f, 5.5f},
        {-8.0f, 12.0f, -6.5f},
        {8.0f, 12.0f, -6.5f},
    }};
    const std::array<glm::vec3, 4> gantry_targets = {{
        {-3.0f, 1.5f, 1.5f},
        {3.0f, 1.5f, 1.5f},
        {-2.5f, 1.5f, -6.0f},
        {2.5f, 1.5f, -6.0f},
    }};
    for (u32 i = 0u; i < 4u; ++i) {
      const glm::vec3 dir = glm::normalize(gantry_targets[i] - gantry_spots[i]);
      push_static(mosaic::gfx_3d::GpuLight::Spot(gantry_spots[i], dir, 24.0f,
                                                 (i < 2u) ? cool : warm, 38.0f * ks,
                                                 glm::radians(22.0f), glm::radians(38.0f)));
    }
    const std::array<glm::vec3, 4> atrium_uplights = {{
        {-10.5f, 1.6f, 4.2f},
        {10.5f, 1.6f, 4.2f},
        {-10.5f, 1.6f, -0.2f},
        {10.5f, 1.6f, -0.2f},
    }};
    for (const glm::vec3 &p : atrium_uplights) {
      push_static(mosaic::gfx_3d::GpuLight::Point(p, 14.0f, warm, 16.0f * as));
    }

    /* 2. West Cathedral & 8-Station PBR Calibration Gallery (10 lights) */
    for (int k = 0; k < 8; ++k) {
      const f32 pz = -17.5f + static_cast<f32>(k) * 5.0f;
      const glm::vec3 spos{-28.5f, 6.5f, pz};
      const glm::vec3 sdir = glm::normalize(glm::vec3(-31.0f, 1.8f, pz) - spos);
      push_static(mosaic::gfx_3d::GpuLight::Spot(spos, sdir, 16.0f, (k < 4) ? warm : cool,
                                                 26.0f * as, glm::radians(18.0f),
                                                 glm::radians(32.0f)));
    }
    push_static(mosaic::gfx_3d::GpuLight::Point({-31.0f, 5.0f, -10.0f}, 18.0f, cool, 14.0f * as));
    push_static(mosaic::gfx_3d::GpuLight::Point({-31.0f, 5.0f, 10.0f}, 18.0f, warm, 14.0f * as));

    /* 3. East Foundry, Vertical Parkour & Skywalk (10 lights) */
    const std::array<glm::vec3, 6> east_spots = {{
        {24.5f, 8.5f, 19.0f},
        {24.5f, 8.5f, -14.0f},
        {28.0f, 10.5f, 6.5f},
        {33.5f, 10.5f, -3.0f},
        {12.0f, 11.0f, 10.0f},
        {-12.0f, 11.0f, 10.0f},
    }};
    for (u32 i = 0u; i < 6u; ++i) {
      const glm::vec3 dir = glm::normalize(glm::vec3(0.0f, -1.0f, (i % 2u == 0u) ? -0.18f : 0.18f));
      push_static(mosaic::gfx_3d::GpuLight::Spot(east_spots[i], dir, 20.0f, (i < 4u) ? warm : cool,
                                                 32.0f * ks, glm::radians(24.0f),
                                                 glm::radians(42.0f)));
    }
    const std::array<glm::vec3, 4> forge_uplights = {{
        {27.5f, 1.5f, -4.0f},
        {27.5f, 1.5f, 8.0f},
        {39.5f, 0.8f, -4.0f},
        {39.5f, 0.8f, 4.0f},
    }};
    for (u32 i = 0u; i < 4u; ++i) {
      push_static(mosaic::gfx_3d::GpuLight::Point(forge_uplights[i], 15.0f, (i >= 2u) ? hero : warm,
                                                  22.0f * as));
    }

    /* 4. North Tactical Proving Grounds & Kinetic Spire Plaza (6 static lights) */
    const std::array<glm::vec3, 4> north_spots = {{
        {-18.0f, 12.0f, -38.0f},
        {0.0f, 13.0f, -39.0f},
        {18.0f, 12.0f, -38.0f},
        {0.0f, 14.0f, -20.0f},
    }};
    const std::array<glm::vec3, 4> north_targets = {{
        {-18.0f, 3.2f, -42.5f},
        {0.0f, 4.0f, -43.0f},
        {18.0f, 3.2f, -42.5f},
        {0.0f, 6.5f, -24.0f},
    }};
    for (u32 i = 0u; i < 4u; ++i) {
      const glm::vec3 dir = glm::normalize(north_targets[i] - north_spots[i]);
      push_static(mosaic::gfx_3d::GpuLight::Spot(north_spots[i], dir, 24.0f,
                                                 (i == 3u) ? cool : warm, 42.0f * ks,
                                                 glm::radians(16.0f), glm::radians(30.0f)));
    }
    push_static(mosaic::gfx_3d::GpuLight::Point({-11.0f, 2.2f, -32.5f}, 16.0f, cool, 18.0f * as));
    push_static(mosaic::gfx_3d::GpuLight::Point({11.0f, 2.2f, -32.5f}, 16.0f, cool, 18.0f * as));

    /* 5. South Arrival Terrace & Hero Arch Framing (6 lights) */
    const std::array<glm::vec3, 4> south_spots = {{
        {-6.5f, 8.2f, 35.0f},
        {6.5f, 8.2f, 35.0f},
        {-5.0f, 7.8f, 29.0f},
        {5.0f, 7.8f, 29.0f},
    }};
    for (u32 i = 0u; i < 4u; ++i) {
      const glm::vec3 target =
          (i < 2u) ? glm::vec3(0.0f, 2.4f, 40.5f) : glm::vec3(0.0f, 1.0f, 28.0f);
      const glm::vec3 dir = glm::normalize(target - south_spots[i]);
      push_static(mosaic::gfx_3d::GpuLight::Spot(south_spots[i], dir, 20.0f,
                                                 (i % 2u == 0u) ? warm : cool, 28.0f * ks,
                                                 glm::radians(22.0f), glm::radians(38.0f)));
    }
    push_static(mosaic::gfx_3d::GpuLight::Point({-11.5f, 3.2f, 35.5f}, 14.0f, warm, 15.0f * as));
    push_static(mosaic::gfx_3d::GpuLight::Point({11.5f, 3.2f, 35.5f}, 14.0f, cool, 15.0f * as));

    /* 6a. 4 Corner Watchtower Crowns */
    for (u32 i = 0u; i < 4u; ++i) {
      const glm::vec3 crown{tower_xy[i].x, 14.2f, tower_xy[i].y};
      push_static(mosaic::gfx_3d::GpuLight::Point(crown, 26.0f, warm, 28.0f * ks));
    }

    /* 7. Cyber Twilight Neon Ring (24 extra Clustered Forward+ showcase lights) */
    if (preset.enable_cyber_ring) {
      for (int i = 0; i < 4; ++i) {
        const f32 p = -36.0f + static_cast<f32>(i) * 24.0f;
        const glm::vec3 c_a = (i % 2 == 0) ? cool : hero;
        const glm::vec3 c_b = (i % 2 == 0) ? hero : cool;
        push_static(mosaic::gfx_3d::GpuLight::Point({p, 4.5f, -44.5f}, 15.0f, c_a, 20.0f));
        push_static(mosaic::gfx_3d::GpuLight::Point({p, 4.5f, 44.5f}, 15.0f, c_b, 20.0f));
        push_static(mosaic::gfx_3d::GpuLight::Point({-44.5f, 4.5f, p}, 15.0f, c_b, 20.0f));
        push_static(mosaic::gfx_3d::GpuLight::Point({44.5f, 4.5f, p}, 15.0f, c_a, 20.0f));
      }
      for (int i = 0; i < 4; ++i) {
        const f32 bx = -15.0f + static_cast<f32>(i) * 10.0f;
        push_static(mosaic::gfx_3d::GpuLight::Spot({bx, 9.6f, 10.0f}, {0.0f, -1.0f, 0.0f}, 18.0f,
                                                   (i % 2 == 0) ? cool : hero, 30.0f,
                                                   glm::radians(20.0f), glm::radians(36.0f)));
        push_static(mosaic::gfx_3d::GpuLight::Spot({bx, 6.2f, 10.0f}, {0.0f, -1.0f, 0.0f}, 16.0f,
                                                   (i % 2 == 0) ? hero : cool, 26.0f,
                                                   glm::radians(22.0f), glm::radians(38.0f)));
      }
    }
    state.cached_light_preset = preset_idx;
  }

  out_lights = state.static_lights;
  auto push_light = [&out_lights](const mosaic::gfx_3d::GpuLight &l) {
    if (out_lights.size() < mosaic::gfx_3d::kMaxClusteredLights) {
      out_lights.push_back(l);
    }
  };

  /* Dynamic architectural beacons & rotating watchtower searchlights */
  if (world.IsValid(state.reactor_core_entity) &&
      world.Has<mosaic::ecs::WorldTransformComponent>(state.reactor_core_entity)) {
    const glm::vec3 cpos = glm::vec3(
        world.Get<mosaic::ecs::WorldTransformComponent>(state.reactor_core_entity).world[3]);
    const f32 pulse = 1.0f + 0.18f * std::sin(state.elapsed_time * 3.1f);
    push_light(mosaic::gfx_3d::GpuLight::Point(cpos, 22.0f, cool, 28.0f * pulse * as));
  }
  if (world.IsValid(state.spire_beacon_entity) &&
      world.Has<mosaic::ecs::WorldTransformComponent>(state.spire_beacon_entity)) {
    const glm::vec3 bpos = glm::vec3(
        world.Get<mosaic::ecs::WorldTransformComponent>(state.spire_beacon_entity).world[3]);
    push_light(mosaic::gfx_3d::GpuLight::Point(bpos, 20.0f, hero, 22.0f * ks));
  }
  for (u32 i = 0u; i < 4u; ++i) {
    const glm::vec3 crown{tower_xy[i].x, 14.2f, tower_xy[i].y};
    const f32 phase = state.elapsed_time * 0.42f + static_cast<f32>(i) * 1.57f;
    const glm::vec3 sweep_target{std::cos(phase) * 14.0f, 2.0f, std::sin(phase) * 14.0f};
    const glm::vec3 search_dir = glm::normalize(sweep_target - crown);
    push_light(mosaic::gfx_3d::GpuLight::Spot(crown, search_dir, 42.0f,
                                              (i % 2u == 0u) ? hero : cool, 62.0f * ks,
                                              glm::radians(14.0f), glm::radians(26.0f)));
  }

  /* 8. Dynamic Gameplay Lights (Boost Pads, 12 Sentinels, Projectiles, Tracers) */
  const f32 pad_intensity =
      (state.player_in_boost_zone || state.boost_zone_timer > 0.0f) ? 14.0f : 8.5f;
  for (const auto &pad : state.boost_pads) {
    push_light(mosaic::gfx_3d::GpuLight::Point(pad.pos + glm::vec3(0.0f, 0.75f, 0.0f), 9.5f,
                                               glm::vec3(0.15f, 1.00f, 0.58f), pad_intensity));
  }

  for (auto [e, wt, bot] :
       world.View<const mosaic::ecs::WorldTransformComponent, const SentinelBotComponent>()) {
    (void)e;
    const glm::vec3 scol =
        bot.alerted ? glm::vec3(1.0f, 0.28f, 0.14f) : glm::vec3(0.10f, 0.92f, 1.0f);
    push_light(mosaic::gfx_3d::GpuLight::Point(glm::vec3(wt.world[3]), 8.0f, scol,
                                               bot.alerted ? 12.0f : 7.5f));
  }

  for (auto [e, wt, proj_comp] :
       world.View<const mosaic::ecs::WorldTransformComponent, const ProjectileComponent>()) {
    (void)e;
    push_light(mosaic::gfx_3d::GpuLight::Point(glm::vec3(wt.world[3]), 11.5f, proj_comp.glow_color,
                                               16.0f));
  }

  for (const auto &t : state.tracers) {
    const f32 frac = std::clamp(1.0f - (t.remaining / 0.55f), 0.0f, 1.0f);
    const glm::vec3 tracer_pos = glm::mix(t.start, t.end, frac);
    const f32 tracer_intensity = 10.0f * std::clamp(t.remaining * 2.0f, 0.0f, 1.0f);
    push_light(mosaic::gfx_3d::GpuLight::Point(tracer_pos, 7.0f, glm::vec3(1.0f, 0.82f, 0.28f),
                                               tracer_intensity));
  }
}

} /* namespace tps_sample */
