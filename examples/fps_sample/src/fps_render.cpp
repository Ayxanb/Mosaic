#include "fps_state.hpp"

#include <bit>

namespace fps_sample {

void FpsSampleState::OnResize(mosaic::RuntimeHost &, u32 width, u32 height) {
  if (rhi && render_ctx.IsReady()) {
    (void)render_ctx.Resize(*rhi, width, height);
  }
}

void FpsSampleState::OnRender(mosaic::RuntimeHost &host, const mosaic::RuntimeFrameState &frame) {
  EnsureProfilerFrameStarted();
  if (!rhi || !render_ctx.IsReady() || frame.window_minimized || frame.window_width == 0u ||
      frame.window_height == 0u) {
    FinishProfilerFrame();
    return;
  }

  auto &world = ecs_runtime.GetWorld();
  const u32 fb_w = render_ctx.Width();
  const u32 fb_h = render_ctx.Height();
  if (fb_w == 0u || fb_h == 0u) {
    FinishProfilerFrame();
    return;
  }

  {
    PROFILE_SCOPE("FpsSample::OnRender");

    /* Count live crates and projectiles for HUD & window title */
    u32 crate_count = 0u;
    u32 projectile_count = 0u;
    for (auto [e, vis] : world.View<const RenderVisual>()) {
      (void)e;
      if (vis.is_crate) {
        ++crate_count;
      }
      if (vis.is_projectile) {
        ++projectile_count;
      }
    }

    /* Populate DebugDraw with laser tracers and F1 overlays */
    auto &dbg = pipeline.Debug();
    dbg.Clear();
    for (const auto &t : tracers) {
      const f32 alpha = std::clamp(t.remaining * 2.0f, 0.15f, 1.0f);
      dbg.AddLine(t.start, t.end, {1.0f, 0.85f, 0.20f, alpha});
      if (t.has_hit) {
        dbg.AddLine(t.end, t.end + t.hit_normal * 0.65f, {0.20f, 1.0f, 0.45f, alpha});
      }
    }
    if (debug_draw_enabled) {
      dbg.AddAxes(glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.05f, 0.0f)), 2.0f);
      for (auto [e, wt, vis] :
           world.View<const mosaic::ecs::WorldTransformComponent, const RenderVisual>()) {
        if (vis.is_crate) {
          const glm::vec3 center = glm::vec3(wt.world[3]);
          const glm::vec3 half{0.48f, 0.48f, 0.48f};
          dbg.AddAabb(center - half, center + half, {0.25f, 0.90f, 1.0f, 0.85f});
        } else if (vis.is_sentinel && world.Has<SentinelBotComponent>(e) &&
                   world.Has<mosaic::ecs::TransformComponent>(e)) {
          const auto &bot = world.Get<SentinelBotComponent>(e);
          const auto &tr = world.Get<mosaic::ecs::TransformComponent>(e);
          const glm::vec3 center = tr.position;
          const glm::vec3 half{0.45f, 0.45f, 0.45f};
          const glm::vec4 col{bot.alerted ? config.alert_color : config.patrol_color, 0.9f};
          dbg.AddAabb(center - half, center + half, col);
          const glm::vec3 fwd = tr.rotation * glm::vec3(0.0f, 0.0f, -1.0f);
          dbg.AddLine(center, center + fwd * 2.2f, col);
        }
      }
    }

    /* Build per-frame Clustered Forward+ dynamic lights */
    std::vector<mosaic::gfx_3d::GpuLight> frame_lights;
    frame_lights.reserve(32u);
    {
      const glm::vec3 warm_amber{1.0f, 0.72f, 0.36f};
      const std::array<glm::vec3, 4> corner_positions = {{
          {-13.5f, 3.8f, -13.5f},
          {13.5f, 3.8f, -13.5f},
          {-13.5f, 3.8f, 13.5f},
          {13.5f, 3.8f, 13.5f},
      }};
      for (const glm::vec3 &pos : corner_positions) {
        frame_lights.push_back(mosaic::gfx_3d::GpuLight::Point(pos, 16.0f, warm_amber, 4.5f));
      }

      const glm::vec3 cool_cyan{0.45f, 0.78f, 1.0f};
      const glm::vec3 spot0_pos{-4.5f, 7.5f, -2.0f};
      const glm::vec3 spot0_dir = glm::normalize(glm::vec3(0.0f, 1.2f, -5.5f) - spot0_pos);
      frame_lights.push_back(mosaic::gfx_3d::GpuLight::Spot(
          spot0_pos, spot0_dir, 18.0f, cool_cyan, 6.5f, glm::radians(18.0f), glm::radians(32.0f)));

      const glm::vec3 spot1_pos{4.5f, 7.5f, 2.5f};
      const glm::vec3 spot1_dir = glm::normalize(glm::vec3(0.0f, 0.5f, 5.5f) - spot1_pos);
      frame_lights.push_back(mosaic::gfx_3d::GpuLight::Spot(
          spot1_pos, spot1_dir, 18.0f, cool_cyan, 6.5f, glm::radians(18.0f), glm::radians(32.0f)));

      /* Beacon core glow light */
      if (world.IsValid(beacon_entity) &&
          world.Has<mosaic::ecs::WorldTransformComponent>(beacon_entity)) {
        const glm::vec3 bpos =
            glm::vec3(world.Get<mosaic::ecs::WorldTransformComponent>(beacon_entity).world[3]);
        frame_lights.push_back(
            mosaic::gfx_3d::GpuLight::Point(bpos, 11.0f, glm::vec3(0.25f, 0.90f, 1.0f), 5.5f));
      }

      /* Boost pad sensor glow light */
      if (world.IsValid(boost_pad_visual_entity) &&
          world.Has<mosaic::ecs::WorldTransformComponent>(boost_pad_visual_entity)) {
        const glm::vec3 ppos =
            glm::vec3(
                world.Get<mosaic::ecs::WorldTransformComponent>(boost_pad_visual_entity).world[3]) +
            glm::vec3(0.0f, 0.60f, 0.0f);
        const f32 pad_intensity = (player_in_boost_zone || boost_zone_timer > 0.0f) ? 6.5f : 3.2f;
        frame_lights.push_back(mosaic::gfx_3d::GpuLight::Point(
            ppos, 8.5f, glm::vec3(0.15f, 1.0f, 0.58f), pad_intensity));
      }

      /* Dynamic muzzle-flash point light */
      if (muzzle_flash > 0.001f) {
        const f32 flash_intensity = 10.0f * muzzle_flash * muzzle_flash;
        frame_lights.push_back(mosaic::gfx_3d::GpuLight::Point(
            muzzle_pos, 7.5f, glm::vec3(1.0f, 0.76f, 0.28f), flash_intensity));
      }

      /* Dynamic lights on autonomous sentinel drones */
      for (auto [e, wt, bot] :
           world.View<const mosaic::ecs::WorldTransformComponent, const SentinelBotComponent>()) {
        (void)e;
        if (frame_lights.size() >= mosaic::gfx_3d::kMaxClusteredLights) {
          break;
        }
        const glm::vec3 scol = bot.alerted ? config.alert_color : config.patrol_color;
        frame_lights.push_back(mosaic::gfx_3d::GpuLight::Point(glm::vec3(wt.world[3]), 6.5f, scol,
                                                               bot.alerted ? 5.0f : 3.2f));
      }

      /* Dynamic lights on in-flight projectiles */
      for (auto [e, wt, proj_comp] :
           world.View<const mosaic::ecs::WorldTransformComponent, const ProjectileComponent>()) {
        (void)e;
        (void)proj_comp;
        if (frame_lights.size() >= mosaic::gfx_3d::kMaxClusteredLights) {
          break;
        }
        frame_lights.push_back(mosaic::gfx_3d::GpuLight::Point(
            glm::vec3(wt.world[3]), 6.5f, glm::vec3(0.25f, 0.88f, 1.0f), 3.8f));
      }

      /* Dynamic lights along active hitscan tracers */
      for (const auto &t : tracers) {
        if (frame_lights.size() >= mosaic::gfx_3d::kMaxClusteredLights) {
          break;
        }
        const f32 frac = std::clamp(1.0f - (t.remaining / 0.55f), 0.0f, 1.0f);
        const glm::vec3 tracer_pos = glm::mix(t.start, t.end, frac);
        const f32 tracer_intensity = 4.5f * std::clamp(t.remaining * 2.0f, 0.0f, 1.0f);
        frame_lights.push_back(mosaic::gfx_3d::GpuLight::Point(
            tracer_pos, 6.0f, glm::vec3(1.0f, 0.82f, 0.28f), tracer_intensity));
      }
    }

    /* Populate HudRenderer */
    auto &hud = pipeline.Hud();
    hud.Clear();
    const bool cursor_locked = mosaic::input::IsCursorLocked();
    {
      const f32 cx = static_cast<f32>(fb_w) * 0.5f;
      const f32 cy = static_cast<f32>(fb_h) * 0.5f;
      const f32 spread = 5.0f + recoil * 10.0f;
      const glm::vec4 cross_col = cursor_locked ? glm::vec4{0.92f, 0.98f, 1.0f, 0.90f}
                                                : glm::vec4{1.0f, 0.75f, 0.25f, 0.75f};
      hud.DrawCrosshair(cx, cy, 9.0f, spread, 2.0f, cross_col);
      hud.DrawRect(cx - 1.0f, cy - 1.0f, 2.0f, 2.0f, cross_col);
      if (hitmarker_timer > 0.0f) {
        DrawHudHitmarker(hud, cx, cy, 12.0f, {1.0f, 0.35f, 0.15f, hitmarker_timer});
      }

      const auto &gpu_timings = render_ctx.LastGpuTimings();
      const bool has_gpu_timings = !gpu_timings.empty();
      const bool show_trace_msg = trace_export_timer > 0.0f;
      const f32 hud_x = 14.0f;
      const f32 hud_y = 14.0f;
      const f32 hud_pad = 10.0f;
      const f32 hud_box_w = std::min(744.0f, static_cast<f32>(fb_w) - 28.0f);
      const f32 hud_box_h =
          112.0f + (has_gpu_timings ? 36.0f : 0.0f) + (show_trace_msg ? 18.0f : 0.0f);
      hud.DrawRect(hud_x, hud_y, hud_box_w, hud_box_h, {0.05f, 0.07f, 0.11f, 0.78f});

      const f32 text_x = hud_x + hud_pad;
      f32 text_y = hud_y + hud_pad;

      hud.DrawText(text_x, text_y, 1.4f, config.title, {0.70f, 0.82f, 0.95f, 1.0f});
      text_y += 18.0f;

      char stat_line[160];
      std::snprintf(stat_line, sizeof(stat_line), "FPS %.0f  SCORE %u  CRATES %u  PROJ %u",
                    smoothed_fps, score, crate_count, projectile_count);
      hud.DrawText(text_x, text_y, 1.6f, stat_line, {0.92f, 0.96f, 1.0f, 1.0f});
      text_y += 20.0f;

      char status_line[256];
      std::snprintf(status_line, sizeof(status_line),
                    "%s  BLM:%s  LGT:%u  SSAO:%s  FX(F7):%s  TESS(F8):%s  AA(F9):%s  SHP(F10):%.2f "
                    " POM(M):%s",
                    cursor_locked ? "LOCKED" : "CLICK PLAY", bloom_enabled ? "ON" : "OFF",
                    last_active_lights, ssao_enabled ? "ON" : "OFF",
                    world_fx_enabled ? "ON" : "OFF",
                    !tessellation_supported ? "N/A" : (tessellation_enabled ? "ON" : "OFF"),
                    AaModeName(aa_mode), sharpen_strength, parallax_enabled ? "ON" : "OFF");
      hud.DrawText(text_x, text_y, 1.4f, status_line,
                   cursor_locked ? glm::vec4{0.35f, 0.95f, 1.0f, 1.0f}
                                 : glm::vec4{1.0f, 0.78f, 0.28f, 1.0f});
      text_y += 18.0f;

      const bool in_boost_zone = player_in_boost_zone || boost_zone_timer > 0.0f;
      char zone_line[192];
      std::snprintf(zone_line, sizeof(zone_line),
                    "ZONE: %s  TRIGGERS: %u  RAY HITS: %u  PREFABS: %u",
                    in_boost_zone ? "BOOST PAD" : "ARENA", trigger_count, last_ray_hits,
                    prefab_instance_count);
      hud.DrawText(text_x, text_y, 1.4f, zone_line,
                   in_boost_zone ? glm::vec4{0.25f, 1.0f, 0.58f, 1.0f}
                                 : glm::vec4{0.78f, 0.88f, 0.96f, 1.0f});
      text_y += 18.0f;

      const mosaic::stats::FrameTimePercentiles pct = frame_time_history.ComputePercentiles();
      const f64 vram_est_mb =
          static_cast<f64>(render_ctx.Targets().EstimatedBytes()) / (1024.0 * 1024.0);
      char telem_line[192];
      std::snprintf(telem_line, sizeof(telem_line),
                    "P99 MS: %.2f  VRAM EST (MB): %.1f  AI ALERT: %u/%u", pct.p99_ms, vram_est_mb,
                    alerted_sentinel_count, config.sentinel_count);
      hud.DrawText(text_x, text_y, 1.4f, telem_line,
                   (alerted_sentinel_count > 0u) ? glm::vec4{1.0f, 0.32f, 0.28f, 1.0f}
                                                 : glm::vec4{0.42f, 0.96f, 0.88f, 1.0f});
      text_y += 18.0f;

      if (has_gpu_timings) {
        f64 csm_ms = 0.0;
        f64 gpu_cull_ms = 0.0;
        f64 cluster_ms = 0.0;
        f64 main3d_ms = 0.0;
        f64 ssao_ms = 0.0;
        f64 bloom_ms = 0.0;
        f64 post_ms = 0.0;
        for (const auto &t : gpu_timings) {
          const std::string_view name(t.name);
          if (name == "ShadowCSM") {
            csm_ms = t.gpu_ms;
          } else if (name == "GpuCull") {
            gpu_cull_ms = t.gpu_ms;
          } else if (name == "ClusterCull") {
            cluster_ms = t.gpu_ms;
          } else if (name == "Main3D" || name == "PBR") {
            main3d_ms = t.gpu_ms;
          } else if (name == "SSAO") {
            ssao_ms = t.gpu_ms;
          } else if (name == "Bloom") {
            bloom_ms = t.gpu_ms;
          } else if (name == "PostFX") {
            post_ms = t.gpu_ms;
          }
        }
        char gpu_line_a[160];
        std::snprintf(gpu_line_a, sizeof(gpu_line_a),
                      "GPU CSM %.2f  GCULL %.2f  CLUST %.2f  MAIN3D %.2f MS", csm_ms, gpu_cull_ms,
                      cluster_ms, main3d_ms);
        hud.DrawText(text_x, text_y, 1.4f, gpu_line_a, {0.55f, 0.92f, 0.65f, 1.0f});
        text_y += 18.0f;
        char gpu_line_b[160];
        std::snprintf(gpu_line_b, sizeof(gpu_line_b), "SSAO %.2f  BLOOM %.2f  POSTFX %.2f MS",
                      ssao_ms, bloom_ms, post_ms);
        hud.DrawText(text_x, text_y, 1.4f, gpu_line_b, {0.62f, 0.86f, 1.0f, 1.0f});
        text_y += 18.0f;
      }

      if (show_trace_msg) {
        hud.DrawText(text_x, text_y, 1.4f,
                     trace_export_ok ? "TRACE EXPORTED: mosaic_fps_trace.json"
                                     : "TRACE EXPORT FAILED",
                     trace_export_ok ? glm::vec4{0.30f, 1.0f, 0.55f, 1.0f}
                                     : glm::vec4{1.0f, 0.30f, 0.25f, 1.0f});
      }

      const std::string_view controls =
          "WASD MOVE  SHIFT SPRINT  SPACE JUMP  C CROUCH  LMB/RMB FIRE  R RESET  M POM  "
          "F1-F10 TOGGLES  ESC UNLOCK";
      const f32 ctrl_scale = 1.25f;
      const f32 bar_w = std::min(static_cast<f32>(fb_w) - 28.0f,
                                 static_cast<f32>(controls.size()) * 6.0f * ctrl_scale + 20.0f);
      const f32 bar_x = std::max(14.0f, (static_cast<f32>(fb_w) - bar_w) * 0.5f);
      const f32 bar_y = static_cast<f32>(fb_h) - 34.0f;
      hud.DrawRect(bar_x, bar_y, bar_w, 22.0f, {0.05f, 0.07f, 0.11f, 0.74f});
      hud.DrawText(bar_x + 10.0f, bar_y + 6.0f, ctrl_scale, controls, {0.85f, 0.90f, 0.96f, 0.95f});
    }

    /* Camera (Reverse-Z) */
    const f32 fovy_rad = glm::radians(75.0f);
    const f32 aspect = static_cast<f32>(fb_w) / static_cast<f32>(fb_h);
    const f32 near_z = 0.08f;
    const f32 far_z = 200.0f;
    const glm::mat4 view = glm::lookAt(cam_pos, cam_pos + cam_fwd, cam_up);
    const glm::mat4 proj = mosaic::gfx_3d::ReverseZPerspective(fovy_rad, aspect, near_z, far_z);

    /* Populate GpuScene queue for world geometry and viewmodel */
    gpu_scene.ClearQueue();
    u32 world_mat_cursor = 0u;
    auto acquire_world_material =
        [&](const mosaic::gfx_3d::GpuMaterial &mat) -> mosaic::gfx_3d::MaterialHandle {
      if (world_mat_cursor < world_material_ids.size()) {
        const mosaic::gfx_3d::MaterialHandle mat_id = world_material_ids[world_mat_cursor++];
        (void)gpu_scene.UpdateMaterial(mat_id, mat);
        return mat_id;
      }
      auto id_res = gpu_scene.CreateMaterial(mat);
      if (!id_res) {
        return {};
      }
      world_material_ids.push_back(*id_res);
      ++world_mat_cursor;
      return *id_res;
    };

    for (auto [e, wt, vis] :
         world.View<const mosaic::ecs::WorldTransformComponent, const RenderVisual>()) {
      (void)e;
      glm::vec4 col = vis.color;
      f32 emissive = vis.emissive_strength;
      glm::vec3 emissive_col = vis.emissive_color;
      if (vis.hit_flash > 0.0f) {
        col = glm::mix(col, glm::vec4{1.0f, 0.85f, 0.30f, 0.35f}, vis.hit_flash);
        emissive += vis.hit_flash * 1.4f;
        emissive_col = glm::mix(emissive_col, glm::vec3{1.0f, 0.85f, 0.30f}, vis.hit_flash);
      }

      mosaic::gfx_3d::GpuMaterial mat{};
      mat.base_color = glm::vec4(col.r, col.g, col.b, vis.alpha);
      mat.roughness = col.a;
      mat.metallic = vis.metallic;
      mat.emissive_strength = emissive;
      mat.emissive_color = emissive_col;
      mat.receive_shadows = true;
      mat.apply_fog = true;
      mat.blend_mode = vis.blend_mode;
      mat.double_sided = vis.double_sided;

      const PbrTextureSet *tex_set = nullptr;
      switch (vis.surface) {
      case MaterialSurface::Grid:
        tex_set = &grid_tex_set;
        break;
      case MaterialSurface::Panel:
        tex_set = &panel_tex_set;
        break;
      case MaterialSurface::Metal:
        tex_set = &metal_tex_set;
        break;
      case MaterialSurface::None:
        break;
      }
      if (tex_set != nullptr && pbr_sampler_slot != 0u && tex_set->IsValid()) {
        BindPbrSet(mat, *tex_set, vis.uv_scale, vis.normal_scale);
        if (vis.is_crate) {
          mat.albedo_bindless = crate_albedo.bindless_slot;
        }
        if (vis.surface == MaterialSurface::Grid || vis.surface == MaterialSurface::Panel) {
          mat.height_bindless = tex_set->albedo.bindless_slot;
          mat.parallax_scale = parallax_enabled ? 0.025f : 0.0f;
        }
        if (vis.surface == MaterialSurface::Panel && tessellation_supported) {
          mat.displacement_scale = 0.018f;
          mat.tessellation_factor = tessellation_enabled ? 4.0f : 0.0f;
        }
      }

      const mosaic::gfx_3d::MaterialHandle mat_id = acquire_world_material(mat);
      const mosaic::gfx_3d::MeshHandle mesh = (vis.mesh == MeshKind::Box) ? box_mesh : sphere_mesh;
      gpu_scene.Submit({
          .model = wt.world,
          .mesh = mesh,
          .material = mat_id,
          .casts_shadow = vis.casts_shadow,
          .layer_mask = kLayerWorld,
      });
    }

    /* Submit first-person blaster viewmodel in camera space */
    {
      const f32 bob_x = is_moving ? std::cos(bob_phase) * 0.012f : 0.0f;
      const f32 bob_y = is_moving ? std::abs(std::sin(bob_phase)) * 0.014f : 0.0f;
      const f32 kick_z = recoil * 0.075f;
      const f32 kick_pitch = recoil * 0.14f;

      const glm::mat4 cam_world = glm::inverse(view);
      glm::mat4 gun_root =
          glm::translate(cam_world, glm::vec3(0.24f + bob_x, -0.20f - bob_y, -0.46f + kick_z));
      gun_root = glm::rotate(gun_root, kick_pitch, glm::vec3(1.0f, 0.0f, 0.0f));

      auto submit_viewmodel = [&](const glm::mat4 &model, mosaic::gfx_3d::MaterialHandle mat_id) {
        gpu_scene.Submit({
            .model = model,
            .mesh = box_mesh,
            .material = mat_id,
            .casts_shadow = false,
            .layer_mask = kLayerViewmodel,
        });
      };

      submit_viewmodel(glm::scale(gun_root, glm::vec3(0.11f, 0.13f, 0.42f)), vm_receiver_mat);
      submit_viewmodel(glm::scale(glm::translate(gun_root, {0.0f, 0.02f, -0.24f}),
                                  glm::vec3(0.065f, 0.065f, 0.24f)),
                       vm_shroud_mat);
      submit_viewmodel(glm::scale(glm::translate(gun_root, {0.0f, 0.075f, -0.02f}),
                                  glm::vec3(0.045f, 0.025f, 0.28f)),
                       vm_rail_mat);
      submit_viewmodel(glm::scale(glm::translate(gun_root, {0.0f, 0.03f, -0.10f}),
                                  glm::vec3(0.12f, 0.035f, 0.14f)),
                       vm_core_mat);
      if (muzzle_flash > 0.0f) {
        const f32 s = 0.06f + muzzle_flash * 0.09f;
        submit_viewmodel(
            glm::scale(glm::translate(gun_root, {0.0f, 0.02f, -0.39f}), glm::vec3(s, s, s * 1.4f)),
            vm_flash_mat);
      }
    }

    const bool do_cap = renderdoc.IsAttached() && host.GetApp().CaptureFrame() == frame.frame_index;

    auto frame_res = render_ctx.BeginFrame(*rhi);
    if (!frame_res) {
      std::fprintf(stderr, "RenderContext::BeginFrame failed: %s\n",
                   frame_res.error().message.c_str());
      host.RequestExit(1);
      FinishProfilerFrame();
      return;
    }
    auto &fg_frame = *frame_res;
    if (!fg_frame.IsSkipped()) {
      world_fx_time_sec += static_cast<f32>(frame.frame_dt);
      std::array<mosaic::gfx_3d::WaterSurfaceInstance, 1> water_pool{};
      std::array<mosaic::gfx_3d::GpuDecalData, 2> fx_decals{};
      std::array<mosaic::gfx_3d::OutlineObject, 1> fx_outlines{};
      std::array<mosaic::gfx_3d::GpuParticle3D, 12> fx_particles{};
      if (world_fx_enabled) {
        water_pool[0].plane_height = 0.06f;
        water_pool[0].center_xz = glm::vec2(0.0f, -6.0f);
        water_pool[0].half_extents = glm::vec2(7.0f, 5.0f);
        water_pool[0].reflection_enabled = true;

        const glm::mat4 d0 =
            glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(-4.0f, 0.05f, 3.0f)),
                       glm::vec3(2.4f, 0.6f, 2.4f));
        fx_decals[0].inv_model = glm::inverse(d0);
        fx_decals[0].albedo_tint = glm::vec4(0.95f, 0.35f, 0.12f, 0.85f);
        fx_decals[0].params = glm::vec4(0.6f, 0.0f, 0.18f, 0.85f);

        const glm::mat4 d1 =
            glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(4.0f, 0.05f, 3.0f)),
                       glm::vec3(2.4f, 0.6f, 2.4f));
        fx_decals[1].inv_model = glm::inverse(d1);
        fx_decals[1].albedo_tint = glm::vec4(0.15f, 0.78f, 0.95f, 0.85f);
        fx_decals[1].params = glm::vec4(0.4f, 0.0f, 0.18f, 0.85f);

        fx_outlines[0].mesh = box_mesh;
        fx_outlines[0].model = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        fx_outlines[0].color = glm::vec4(1.0f, 0.65f, 0.10f, 1.0f);
        fx_outlines[0].thickness = 0.045f;

        for (size_t i = 0u; i < fx_particles.size(); ++i) {
          const f32 angle = world_fx_time_sec * 0.75f + static_cast<f32>(i) * 0.5235988f;
          const f32 radius = 3.2f + 0.6f * std::sin(world_fx_time_sec + static_cast<f32>(i));
          const f32 py = 0.65f + 0.45f * std::sin(world_fx_time_sec * 1.4f + static_cast<f32>(i));
          fx_particles[i].pos_size =
              glm::vec4(std::cos(angle) * radius, py, -6.0f + std::sin(angle) * radius, 0.38f);
          fx_particles[i].color = glm::vec4(0.35f, 0.88f, 1.0f, 0.85f);
          fx_particles[i].meta =
              glm::uvec4(std::bit_cast<u32>(angle), std::bit_cast<u32>(0.5f), 0u, 0u);
        }
      }

      const mosaic::gfx_3d::Forward3DFrameInput input{
          .scene = &gpu_scene,
          .camera = {.view = view,
                     .proj = proj,
                     .position = cam_pos,
                     .fovy_rad = fovy_rad,
                     .near_z = near_z,
                     .far_z = far_z},
          .sun = {.direction = {0.55f, 0.85f, 0.42f},
                  .color = {1.0f, 0.93f, 0.80f},
                  .intensity = 3.6f},
          .lights = frame_lights,
          .shadows = shadows_enabled,
          .clustered_lights = clustered_lights_enabled,
          .gpu_culling = gpu_culling_enabled,
          .ssao = ssao_enabled,
          .aa_mode = aa_mode,
          .layer_mask = kLayerWorld | kLayerViewmodel,
          .shadow_layer_mask = kLayerWorld,
          .shadow_distance = 90.0f,
          .cascade_lambda = 0.55f,
          .fog_density = 0.011f,
          .exposure = 1.05f,
          .ssao_settings = {.half_res = true},
          .ssao_strength = 0.85f,
          .post = {.bloom_intensity = bloom_enabled ? 0.16f : 0.0f,
                   .bloom_enabled = bloom_enabled,
                   .taa_feedback_min = 0.05f,
                   .taa_feedback_max = 0.25f,
                   .sharpen_strength = sharpen_strength},
          .ibl = has_procedural_ibl ? mosaic::gfx_3d::IblInput::From(procedural_ibl)
                                    : mosaic::gfx_3d::IblInput{},
          .edit_uniforms =
              [](mosaic::gfx_3d::FrameUniforms &ubo) {
                ubo.sky_zenith = glm::vec4(0.14f, 0.34f, 0.72f, 0.62f);
                ubo.sky_horizon = glm::vec4(0.58f, 0.73f, 0.88f, 0.16f);
                ubo.ground_col = glm::vec4(0.16f, 0.14f, 0.13f, 10.0f);
              },
          .water_surfaces = world_fx_enabled
                                ? std::span<const mosaic::gfx_3d::WaterSurfaceInstance>(water_pool)
                                : std::span<const mosaic::gfx_3d::WaterSurfaceInstance>{},
          .decals = world_fx_enabled ? std::span<const mosaic::gfx_3d::GpuDecalData>(fx_decals)
                                     : std::span<const mosaic::gfx_3d::GpuDecalData>{},
          .outline_targets = world_fx_enabled
                                 ? std::span<const mosaic::gfx_3d::OutlineObject>(fx_outlines)
                                 : std::span<const mosaic::gfx_3d::OutlineObject>{},
          .particles_3d = world_fx_enabled
                              ? std::span<const mosaic::gfx_3d::GpuParticle3D>(fx_particles)
                              : std::span<const mosaic::gfx_3d::GpuParticle3D>{},
          .particles_3d_blend = mosaic::gfx_3d::Particle3DBlendMode::Additive,
          .time_sec = world_fx_time_sec,
          .reset_history = std::exchange(reset_taa_next_frame, false),
      };
      if (auto r = pipeline.AddToGraph(fg_frame, input); !r) {
        std::fprintf(stderr, "Forward3DPipeline::AddToGraph failed: %s\n",
                     r.error().message.c_str());
        host.RequestExit(1);
      }
      uploader.Track(fg_frame);
      screenshot.AddToGraph(*rhi, fg_frame, fg_frame.ImportSwapchain(), frame.frame_index);

      if (auto er = render_ctx.EndFrame(*rhi, fg_frame, do_cap ? &renderdoc : nullptr); !er) {
        std::fprintf(stderr, "RenderContext::EndFrame failed: %s\n", er.error().message.c_str());
        host.RequestExit(1);
      } else {
        uploader.Reclaim(*rhi);
        const mosaic::gfx_3d::Forward3DStats &stats = pipeline.Stats();
        last_active_lights = stats.lights;
        if (frame_stats != nullptr) {
          frame_stats->draw_calls = stats.shadow.draw_calls + stats.forward.draw_calls;
          frame_stats->triangles = stats.shadow.triangles + stats.forward.triangles;
          frame_stats->objects_considered = stats.objects_considered;
          frame_stats->objects_submitted = stats.ObjectsSubmitted();
          frame_stats->lights_total = stats.lights;
          frame_stats->shadow_count = stats.shadow_cascades;
        }
      }
    }

    /* Update smoothed FPS and window title every 0.5 seconds */
    fps_accum_time += frame.frame_dt;
    ++fps_accum_frames;
    if (fps_accum_time >= 0.5) {
      smoothed_fps = static_cast<f32>(static_cast<f64>(fps_accum_frames) / fps_accum_time);
      char title[256];
      std::snprintf(title, sizeof(title),
                    "Mosaic FPS Arena | %.0f FPS | Crates: %u | Proj: %u | "
                    "Blm(F2):%s | Lgt(F3):%u | SSAO(F4):%s | Shd(F6):%s | FX(F7):%s | "
                    "Tess(F8):%s | AA(F9):%s | Shp(F10):%.2f | %s",
                    smoothed_fps, crate_count, projectile_count, bloom_enabled ? "ON" : "OFF",
                    last_active_lights, ssao_enabled ? "ON" : "OFF", shadows_enabled ? "ON" : "OFF",
                    world_fx_enabled ? "ON" : "OFF",
                    !tessellation_supported ? "N/A" : (tessellation_enabled ? "ON" : "OFF"),
                    AaModeName(aa_mode), sharpen_strength,
                    cursor_locked ? "ESC Unlock" : "Click to Lock");
      mosaic::window::SetTitle(host.GetWindow(), title);
      fps_accum_time = 0.0;
      fps_accum_frames = 0u;
    }
  }
  FinishProfilerFrame();
}

void FpsSampleState::OnShutdown(mosaic::RuntimeHost &host) {
  FinishProfilerFrame();
  mosaic::input::SetCursorLocked(false);
  /* Destroys the physics scene and audio runtime. */
  (void)module_manager.DeactivateAll(host.GetApp());
  ecs_runtime.Detach();

  if (rhi) {
    auto &dev = *rhi;
    render_ctx.WaitIdle(dev);
    (void)dev.CollectGarbage();
    if (auto shot = screenshot.Finish(); !shot) {
      std::fprintf(stderr, "Screenshot failed: %s\n", shot.error().message.c_str());
      host.RequestExit(1);
    }
    mosaic::gfx::DestroyTexture2D(dev, crate_albedo);
    metal_tex_set.Destroy(dev);
    panel_tex_set.Destroy(dev);
    grid_tex_set.Destroy(dev);
    if (pbr_sampler) {
      (void)dev.Destroy(pbr_sampler);
      pbr_sampler = mosaic::rhi::SamplerHandle{};
    }
    if (has_procedural_ibl) {
      mosaic::gfx::DestroyProceduralIbl(dev, procedural_ibl);
      has_procedural_ibl = false;
    }
    pipeline.Destroy();
    uploader = mosaic::gfx::StagingUploader{};
    gpu_scene.DestroyAll(dev);
    render_ctx.Destroy(dev);
    rhi.reset();
  }
}

} /* namespace fps_sample */
