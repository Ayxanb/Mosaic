#include "tps_state.hpp"
#include "../../common/procedural_surface_maps.hpp"

namespace tps_sample {

namespace {

#if defined(MOSAIC_HAS_ANIM_GFX) && MOSAIC_HAS_ANIM_GFX
/* Draws the character from the buffer this frame is skinned into. */
void BindSkinnedOutput(TpsSampleState &state) {
  const mosaic::rhi::BufferHandle skinned = state.gpu_skinned_mesh.SkinnedVertexBuffer();
  const u32 skinned_slot = state.gpu_skinned_mesh.SkinnedVertexBufferSlot();
  (void)state.gpu_scene.SetExternalMeshVertexBuffer(state.mixamo_mesh, skinned, skinned_slot);
  for (const auto &sub : state.mixamo_submeshes) {
    (void)state.gpu_scene.SetExternalMeshVertexBuffer(sub.mesh, skinned, skinned_slot);
  }
}
#endif

void SubmitCharacter(TpsSampleState &state) {
  glm::mat4 char_model = glm::translate(
      glm::mat4(1.0f), glm::vec3(state.player_pos.x, state.feet_y + state.mixamo.ground_offset_y,
                                 state.player_pos.z));
  char_model = glm::rotate(char_model, state.char_yaw + kCharacterModelYawOffset,
                           glm::vec3(0.0f, 1.0f, 0.0f));
  char_model = glm::scale(char_model, glm::vec3(state.mixamo.auto_scale));

  auto make_char_mat = [&](u32 mat_idx) -> mosaic::gfx_3d::GpuMaterial {
    mosaic::gfx_3d::GpuMaterial m{};
    bool is_joints = false;
    if (mat_idx < state.mixamo.bind_mesh.materials.size()) {
      const auto &im = state.mixamo.bind_mesh.materials[mat_idx];
      is_joints = (im.name.find("Joint") != std::string::npos ||
                   im.name.find("joint") != std::string::npos);
    }

    if (is_joints) {
      m.base_color = {0.10f, 0.12f, 0.16f, 1.0f};
      m.metallic = 0.85f;
      m.roughness = 0.34f;
    } else {
      m.base_color = {0.88f, 0.91f, 0.96f, 1.0f};
      m.metallic = 0.95f;
      m.roughness = 0.16f;
    }

    if (state.mixamo.embedded_pbr.ready && state.has_pbr_repeat_sampler) {
      m.albedo_bindless = state.mixamo.embedded_pbr.albedo.bindless_slot;
      m.normal_bindless = state.mixamo.embedded_pbr.normal.bindless_slot;
      m.orm_bindless = state.mixamo.embedded_pbr.orm.bindless_slot;
      m.sampler_bindless = state.pbr_repeat_sampler_slot;
      m.uv_scale = 1.0f;
      m.normal_scale = 1.0f;
    } else if (state.metal_pbr.ready && state.has_pbr_repeat_sampler) {
      m.normal_bindless = state.metal_pbr.normal.bindless_slot;
      m.sampler_bindless = state.pbr_repeat_sampler_slot;
      m.uv_scale = 3.0f;
      m.normal_scale = 0.30f;
    }
    return m;
  };

  auto submit = [&](mosaic::gfx_3d::MeshHandle mesh, u32 material_index) {
    mosaic::gfx_3d::RenderObject object{
        .model = char_model,
        .mesh = mesh,
        .material = state.AllocDynamicMaterial(make_char_mat(material_index)),
        .casts_shadow = true,
    };
    if (state.has_prev_char_model) {
      object.prev_model = state.prev_char_model;
      object.has_prev_model = true;
    }
#if defined(MOSAIC_HAS_ANIM_GFX) && MOSAIC_HAS_ANIM_GFX
    if (state.using_gpu_skinning) {
      object.prev_skinned_vb_slot = state.gpu_skinned_mesh.PreviousSkinnedVertexSlot();
    }
#endif
    state.gpu_scene.Submit(object);
  };
  if (!state.mixamo_submeshes.empty()) {
    for (const auto &sub : state.mixamo_submeshes) {
      submit(sub.mesh, sub.material_index);
    }
  } else {
    submit(state.mixamo_mesh, 0u);
  }
  state.prev_char_model = char_model;
  state.has_prev_char_model = true;
}

} /* namespace */

mosaic::VoidResult RunOnInit(TpsSampleState &state, mosaic::RuntimeHost &host) {
  auto &app = host.GetApp();
  state.renderdoc = mosaic::rhi::RenderDocHook::TryAttach();

  MOSAIC_TRY(app.Provide(&state.assets));
  MOSAIC_TRY(app.Provide(&state.ecs_runtime));
  MOSAIC_TRY(state.ecs_runtime.AttachTo(app));
  MOSAIC_TRY(app.EmplaceResource<mosaic::physics::PhysicsConfig>(
      mosaic::physics::PhysicsConfig{.max_bodies = 4096u}));
  const std::array<mosaic::ModuleDesc, 5> modules = {
      mosaic::input::MakeInputModuleDesc(), mosaic::physics::MakePhysicsModuleDesc(),
      mosaic::audio::MakeAudioModuleDesc(), mosaic::animation::MakeAnimationModuleDesc(),
      mosaic::ai::MakeAiModuleDesc(),
  };
  MOSAIC_TRY(state.module_manager.ActivateModules(app, modules));
  MOSAIC_TRY(RegisterSentinelSystems(state.ecs_runtime));
  state.actions = app.Query<mosaic::input::ActionMap>();
  state.physics_scene = app.Query<mosaic::physics::Scene>();
  state.audio_runtime = app.Query<mosaic::audio::Runtime>();

  state.jump_action_id = state.actions->RegisterAction("tps_jump");
  state.actions->BindKey(state.jump_action_id, mosaic::input::Keys::Space);

  auto dev_res = mosaic::rhi::RhiDevice::Create({.presentation_window = host.GetWindow(),
                                                 .validation = true,
                                                 .app_name = host.Config().title});
  if (!dev_res) {
    return std::unexpected(dev_res.error());
  }
  state.rhi = std::move(*dev_res);
  auto &rhi = *state.rhi;

  const std::string engine_dir = ResolveContentDir(state.argv0, "engine");
  if (auto r = state.assets.MountPack(engine_dir); !r) {
    return std::unexpected(r.error());
  }
  const std::string sample_dir = ResolveContentDir(state.argv0, "tps_sample");
  if (auto r = state.assets.MountPack(sample_dir); !r) {
    return std::unexpected(r.error());
  }

  const u32 init_w = host.FrameState().window_width;
  const u32 init_h = host.FrameState().window_height;
  if (auto r =
          state.render_ctx.Initialize(rhi, {.width = init_w,
                                            .height = init_h,
                                            .vsync = true,
                                            .enable_gpu_profiler = !state.screenshot.Requested()});
      !r) {
    return std::unexpected(r.error());
  }
  if (auto up_res = mosaic::gfx::StagingUploader::Create(rhi); up_res) {
    state.uploader = std::move(*up_res);
  } else {
    return std::unexpected(up_res.error());
  }
  state.csm_resolution = rhi.GetCaps().integrated_gpu ? 1024u : kCsmCascadeResolution;
  MOSAIC_TRY_ASSIGN(state.pipeline,
                    mosaic::gfx_3d::Forward3DPipeline::Create(
                        rhi, state.assets, {.csm_resolution = state.csm_resolution}));
  (void)state.gpu_scene.EnableMegaBuffer(rhi, {.memory = mosaic::rhi::MemoryAccess::Device});

  (void)TryLoadMixamoCharacter(state.assets, state.mixamo, state.mixamo_clips);

  if (auto samp_res = mosaic::gfx::CreateLinearRepeatSampler(rhi, 8.0f); samp_res) {
    state.pbr_repeat_sampler = *samp_res;
    if (auto slot_res =
            rhi.GetBindlessIndex(state.pbr_repeat_sampler, mosaic::rhi::DescriptorTable::Sampler);
        slot_res) {
      state.pbr_repeat_sampler_slot = *slot_res;
      state.has_pbr_repeat_sampler = true;
    }
  }

  /* Single startup command buffer: PBR + dedicated heightmaps + Mixamo + 4 Sky IBL presets */
  if (auto init_enc_res = rhi.BeginCommands(mosaic::rhi::QueueType::Graphics); init_enc_res) {
    auto init_enc = std::move(*init_enc_res);
    auto &uploader = state.uploader;

    if (state.has_pbr_repeat_sampler) {
      auto upload_pbr_set = [&](const mosaic::sample_assets::ProceduralPbrMaps &maps,
                                SurfaceMaterialKind kind, PbrTextureSet &dst) {
        const std::vector<u8> h_rgba = GenerateSurfaceHeightMap(kind, maps.width);
        auto alb = mosaic::gfx::UploadTexture2D(rhi, uploader, init_enc, maps.width, maps.height,
                                                maps.albedo_rgba8,
                                                mosaic::rhi::Format::R8G8B8A8_UNORM_SRGB, true);
        auto nrm = mosaic::gfx::UploadTexture2D(rhi, uploader, init_enc, maps.width, maps.height,
                                                maps.normal_rgba8,
                                                mosaic::rhi::Format::R8G8B8A8_UNORM, true);
        auto orm =
            mosaic::gfx::UploadTexture2D(rhi, uploader, init_enc, maps.width, maps.height,
                                         maps.orm_rgba8, mosaic::rhi::Format::R8G8B8A8_UNORM, true);
        auto hgt = mosaic::gfx::UploadTexture2D(rhi, uploader, init_enc, maps.width, maps.height,
                                                h_rgba, mosaic::rhi::Format::R8G8B8A8_UNORM, true);
        if (alb && nrm && orm && hgt) {
          dst.albedo = *alb;
          dst.normal = *nrm;
          dst.orm = *orm;
          dst.height = *hgt;
          dst.ready = true;
        } else {
          if (alb) {
            mosaic::gfx::DestroyTexture2D(rhi, *alb);
          }
          if (nrm) {
            mosaic::gfx::DestroyTexture2D(rhi, *nrm);
          }
          if (orm) {
            mosaic::gfx::DestroyTexture2D(rhi, *orm);
          }
          if (hgt) {
            mosaic::gfx::DestroyTexture2D(rhi, *hgt);
          }
        }
      };

      upload_pbr_set(mosaic::sample_assets::GenerateGridSurfacePbrMaps(256u),
                     SurfaceMaterialKind::Grid, state.grid_pbr);
      upload_pbr_set(mosaic::sample_assets::GeneratePanelSurfacePbrMaps(256u),
                     SurfaceMaterialKind::Panel, state.panel_pbr);
      upload_pbr_set(mosaic::sample_assets::GenerateBrushedMetalPbrMaps(256u),
                     SurfaceMaterialKind::BrushedMetal, state.metal_pbr);

      if (state.mixamo.loaded && !state.mixamo.bind_mesh.materials.empty()) {
        const auto &mat0 = state.mixamo.bind_mesh.materials[0];
        bool any_tex = false;
        if (mat0.albedo_image && mat0.albedo_image->width > 0u && mat0.albedo_image->height > 0u &&
            !mat0.albedo_image->pixels.empty()) {
          if (auto t = mosaic::gfx::UploadTexture2D(
                  rhi, uploader, init_enc, mat0.albedo_image->width, mat0.albedo_image->height,
                  mat0.albedo_image->pixels, mosaic::rhi::Format::R8G8B8A8_UNORM_SRGB, true);
              t) {
            state.mixamo.embedded_pbr.albedo = *t;
            any_tex = true;
          }
        }
        if (mat0.normal_image && mat0.normal_image->width > 0u && mat0.normal_image->height > 0u &&
            !mat0.normal_image->pixels.empty()) {
          if (auto t = mosaic::gfx::UploadTexture2D(
                  rhi, uploader, init_enc, mat0.normal_image->width, mat0.normal_image->height,
                  mat0.normal_image->pixels, mosaic::rhi::Format::R8G8B8A8_UNORM, true);
              t) {
            state.mixamo.embedded_pbr.normal = *t;
            any_tex = true;
          }
        }
        if (mat0.orm_image && mat0.orm_image->width > 0u && mat0.orm_image->height > 0u &&
            !mat0.orm_image->pixels.empty()) {
          if (auto t = mosaic::gfx::UploadTexture2D(rhi, uploader, init_enc, mat0.orm_image->width,
                                                    mat0.orm_image->height, mat0.orm_image->pixels,
                                                    mosaic::rhi::Format::R8G8B8A8_UNORM, true);
              t) {
            state.mixamo.embedded_pbr.orm = *t;
            any_tex = true;
          }
        }
        state.mixamo.embedded_pbr.ready = any_tex;
      }
    }

    /* Pre-bake all 4 lighting presets' procedural Sky IBL cubemaps */
    for (u32 i = 0u; i < kLightingPresetCount; ++i) {
      if (auto ibl_res = mosaic::gfx::GenerateProceduralSkyIbl(rhi, uploader, init_enc,
                                                               MakeIblDesc(kLightingPresets[i]));
          ibl_res) {
        state.preset_ibls[i] = std::move(*ibl_res);
        state.preset_ibl_ready[i] = true;
      }
    }

    /* Upload procedural box, sphere, cylinder, and 64x64 subdivided tessellated floor into the
       device-local mega-buffer inside the startup command buffer. */
    const auto upload_mesh = [&](const mosaic::assets::LoadedMesh &m) {
      auto r = state.gpu_scene.UploadMeshDeviceLocal(rhi, uploader, init_enc, m);
      return r ? r : state.gpu_scene.UploadMesh(rhi, m);
    };
    auto box_id_res = upload_mesh(mosaic::assets::MakeBoxMesh());
    auto sphere_id_res = upload_mesh(mosaic::assets::MakeSphereMesh(0.5f, 24u, 16u));
    auto cyl_id_res = upload_mesh(mosaic::assets::MakeCylinderMesh(0.5f, 1.0f, 24u));
    auto floor_id_res = upload_mesh(mosaic::assets::MakePlaneMesh(96.0f, 96.0f, 64u, 64u));
    if (!box_id_res || !sphere_id_res || !cyl_id_res || !floor_id_res) {
      return std::unexpected(mosaic::Error{mosaic::ErrorCategory::DeviceFailure,
                                           "Failed to upload procedural arena meshes"});
    }
    state.box_mesh = *box_id_res;
    state.sphere_mesh = *sphere_id_res;
    state.cylinder_mesh = *cyl_id_res;
    state.tess_floor_mesh = *floor_id_res;

    if (auto pt = uploader.Submit(rhi, std::move(init_enc)); pt) {
      (void)rhi.Wait(*pt);
      uploader.Reclaim(rhi);
    }
  }
  state.BindActivePresetIbl();

  /* Create persistent metallic material for the EcsRenderSync twin wrecking pendulums */
  {
    mosaic::gfx_3d::GpuMaterial pmat{};
    pmat.base_color = {0.82f, 0.86f, 0.92f, 1.0f};
    pmat.roughness = 0.20f;
    pmat.metallic = 0.94f;
    pmat.emissive_strength = 0.55f;
    pmat.emissive_color = {0.20f, 0.82f, 1.0f};
    pmat.receive_shadows = true;
    pmat.apply_fog = true;
    if (state.metal_pbr.ready && state.has_pbr_repeat_sampler) {
      pmat.albedo_bindless = state.metal_pbr.albedo.bindless_slot;
      pmat.normal_bindless = state.metal_pbr.normal.bindless_slot;
      pmat.orm_bindless = state.metal_pbr.orm.bindless_slot;
      pmat.height_bindless = state.metal_pbr.height.bindless_slot;
      pmat.sampler_bindless = state.pbr_repeat_sampler_slot;
      pmat.uv_scale = 2.0f;
      pmat.normal_scale = 0.75f;
    }
    if (auto pid = state.gpu_scene.CreateMaterial(pmat); pid) {
      state.pendulum_material = *pid;
    }
  }

#if defined(MOSAIC_HAS_ANIM_GFX) && MOSAIC_HAS_ANIM_GFX
  if (state.mixamo.loaded) {
    if (auto pass = mosaic::anim_gfx::GpuSkinningPass::Create(rhi, state.assets); pass) {
      state.skinning_pass = std::move(*pass);
      const u32 max_bones = state.mixamo.bind_mesh.skeleton->JointCount();
      if (auto gm_res = state.gpu_skinned_mesh.Create(rhi, state.mixamo.bind_mesh.vertices,
                                                      state.mixamo.bind_mesh.skin_weights,
                                                      state.mixamo.bind_mesh.indices, max_bones);
          gm_res && state.gpu_skinned_mesh.IsValid()) {
        mosaic::gfx_3d::GpuMesh ext_mesh{};
        ext_mesh.vertex_buffer = state.gpu_skinned_mesh.SkinnedVertexBuffer();
        ext_mesh.index_buffer = state.gpu_skinned_mesh.IndexBuffer();
        ext_mesh.vertex_count = state.gpu_skinned_mesh.VertexCount();
        ext_mesh.index_count = state.gpu_skinned_mesh.IndexCount();
        ext_mesh.aabb_min = state.mixamo.aabb_min;
        ext_mesh.aabb_max = state.mixamo.aabb_max;
        ext_mesh.owns_buffers = false;
        if (auto ext_id = state.gpu_scene.RegisterExternalMesh(ext_mesh); ext_id) {
          state.mixamo_mesh = *ext_id;
          state.using_gpu_skinning = true;

          for (const auto &sub : state.mixamo.bind_mesh.submeshes) {
            if (sub.index_count == 0u ||
                sub.first_index + sub.index_count > state.mixamo.bind_mesh.indices.size()) {
              continue;
            }
            const u64 ib_bytes = static_cast<u64>(sub.index_count) * sizeof(u32);
            mosaic::rhi::BufferDesc ib_desc{};
            ib_desc.size = ib_bytes;
            ib_desc.usage =
                mosaic::rhi::BufferUsage::Index | mosaic::rhi::BufferUsage::TransferDestination;
            ib_desc.memory = mosaic::rhi::MemoryAccess::Upload;
            auto ib_res = rhi.CreateBuffer(ib_desc);
            if (!ib_res) {
              continue;
            }
            auto map_res = rhi.MapBuffer(*ib_res);
            if (!map_res || map_res->size() < ib_bytes) {
              (void)rhi.Destroy(*ib_res);
              continue;
            }
            std::memcpy(map_res->data(), state.mixamo.bind_mesh.indices.data() + sub.first_index,
                        static_cast<size_t>(ib_bytes));
            (void)rhi.FlushMappedBuffer(*ib_res, 0u, ib_bytes);

            mosaic::gfx_3d::GpuMesh sub_mesh = ext_mesh;
            sub_mesh.index_buffer = *ib_res;
            sub_mesh.index_count = sub.index_count;
            if (auto sub_id = state.gpu_scene.RegisterExternalMesh(sub_mesh); sub_id) {
              state.mixamo_submeshes.push_back(TpsSampleState::MixamoSubmeshDraw{
                  .mesh = *sub_id,
                  .material_index = sub.material_index,
                  .index_buffer = *ib_res,
              });
            } else {
              (void)rhi.Destroy(*ib_res);
            }
          }
        } else {
          state.gpu_skinned_mesh.Destroy(rhi);
        }
      }
    }
  }
#endif
  if (state.mixamo.loaded && !state.using_gpu_skinning) {
    if (auto cpu_id = state.gpu_scene.UploadMesh(rhi, state.mixamo.bind_mesh); cpu_id) {
      state.mixamo_mesh = *cpu_id;
    } else {
      state.mixamo.loaded = false;
    }
  }
  if (state.mixamo.loaded) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), "MIXAMO %uB %uC  %s",
                  state.mixamo.bind_mesh.skeleton->JointCount(), state.mixamo.clip_count,
                  state.using_gpu_skinning ? "GPU SKIN" : "CPU SKIN");
    state.mixamo.status_label = buf;
  }

  mosaic::animation::AnimGraphAsset loco_graph_asset =
      BuildTpsLocomotionGraph(kWalkSpeed, kSprintSpeed);
  loco_graph_asset.variables.push_back(
      {"play_rate", mosaic::animation::VarType::Float, glm::vec4(1.0f)});
  for (auto &node : loco_graph_asset.nodes) {
    if (node.kind == mosaic::animation::NodeKind::BlendSpace1D && node.name == "Locomotion") {
      node.rate_var = "play_rate";
      node.samples_1d = {
          {"Idle", 0.0f},
          {"Walk", kWalkSpeed},
          {"Run", kSprintSpeed},
      };
    }
  }
  if (auto compiled = mosaic::animation::Compile(loco_graph_asset); compiled) {
    state.loco_graph_def = std::make_shared<mosaic::animation::AnimGraphDef>(std::move(*compiled));
  }

  auto &world = state.ecs_runtime.GetWorld();
  state.ApplyArenaHandles(SpawnArenaAndPlayer(world, state.sphere_mesh, state.pendulum_material));
  state.AttachPlayerAnim(world, state.player_entity);
  mosaic::world::UpdateTransforms(world, 0u, true);
  /* The first frame may render before any fixed step, so pose the skin now. */
  mosaic::animation::UpdateAnimation(world, 0.0f, &state.assets);
  ApplyPlayerAnimation(state);

  return {};
}

void RunOnResize(TpsSampleState &state, mosaic::RuntimeHost &, u32 w, u32 h) {
  if (state.rhi && state.render_ctx.IsReady() && w > 0u && h > 0u) {
    (void)state.render_ctx.Resize(*state.rhi, w, h);
  }
}

void RunOnRender(TpsSampleState &state, mosaic::RuntimeHost &host,
                 const mosaic::RuntimeFrameState &frame) {
  if (!state.rhi || !state.render_ctx.IsReady() || frame.window_minimized ||
      frame.window_width == 0u || frame.window_height == 0u) {
    return;
  }
  {
    PROFILE_SCOPE("TpsSample::Render");
    auto &rhi = *state.rhi;
    auto &world = state.ecs_runtime.GetWorld();
    const u32 sw_w = state.render_ctx.Width();
    const u32 sw_h = state.render_ctx.Height();
    const bool cursor_locked = mosaic::input::IsCursorLocked();
    const auto &preset = kLightingPresets[state.active_lighting_preset % kLightingPresetCount];

    auto &dbg = state.pipeline.Debug();
    dbg.Clear();
    for (const auto &t : state.tracers) {
      const f32 alpha = std::clamp(t.remaining * 2.0f, 0.15f, 1.0f);
      dbg.AddLine(t.start, t.end, {1.0f, 0.85f, 0.20f, alpha});
      if (t.has_hit) {
        dbg.AddLine(t.end, t.end + t.hit_normal * 0.65f, {0.20f, 1.0f, 0.45f, alpha});
      }
    }
    for (u32 p = 0u; p < kPendulumCount; ++p) {
      const auto pe = state.pendulums[p];
      if (world.IsValid(pe) && world.Has<mosaic::ecs::WorldTransformComponent>(pe)) {
        const glm::vec3 ball_pos =
            glm::vec3(world.Get<mosaic::ecs::WorldTransformComponent>(pe).world[3]);
        dbg.AddLine(kPendulumAnchors[p], ball_pos, {0.82f, 0.90f, 1.0f, 0.95f});
      }
    }
    if (state.debug_draw_enabled) {
      dbg.AddAxes(glm::translate(glm::mat4(1.0f), {0.0f, 0.05f, 0.0f}), 2.5f);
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
          const glm::vec4 col = bot.alerted ? glm::vec4{1.0f, 0.28f, 0.14f, 0.95f}
                                            : glm::vec4{0.10f, 0.92f, 1.0f, 0.85f};
          dbg.AddAabb(center - half, center + half, col);
          const glm::vec3 fwd = tr.rotation * glm::vec3(0.0f, 0.0f, -1.0f);
          dbg.AddLine(center, center + fwd * 2.2f, col);
        }
      }
      if (state.mixamo.loaded && world.IsValid(state.player_entity) &&
          world.Has<mosaic::ecs::SkeletonComponent>(state.player_entity) &&
          world.Has<mosaic::ecs::AnimationGraphComponent>(state.player_entity)) {
        const auto &skel = world.Get<mosaic::ecs::SkeletonComponent>(state.player_entity).skeleton;
        const auto &pose =
            world.Get<mosaic::ecs::AnimationGraphComponent>(state.player_entity).context.output;
        const u32 n = skel.JointCount();
        if (pose.joints.size() == n && n > 0u) {
          const f32 skel_y = state.feet_y + state.mixamo.ground_offset_y;
          glm::mat4 char_world = glm::translate(
              glm::mat4(1.0f), glm::vec3(state.player_pos.x, skel_y, state.player_pos.z));
          char_world = glm::rotate(char_world, state.char_yaw + kCharacterModelYawOffset,
                                   glm::vec3(0.0f, 1.0f, 0.0f));
          char_world = glm::scale(char_world, glm::vec3(state.mixamo.auto_scale));
          const glm::mat4 skel_world = char_world * skel.global_inverse;
          const bool has_prefix = skel.node_prefix.size() == n;

          std::vector<glm::mat4> jm(n, glm::mat4(1.0f));
          for (u32 j = 0; j < n; ++j) {
            const glm::mat4 local = mosaic::animation::Compose(pose[j]);
            const glm::mat4 local_eff = has_prefix ? (skel.node_prefix[j] * local) : local;
            const i32 p = skel.parent_indices[j];
            jm[j] = (p >= 0 && static_cast<u32>(p) < n) ? (jm[static_cast<u32>(p)] * local_eff)
                                                        : local_eff;
            if (p >= 0 && static_cast<u32>(p) < n) {
              const glm::vec3 a = glm::vec3(skel_world * jm[static_cast<u32>(p)][3]);
              const glm::vec3 b = glm::vec3(skel_world * jm[j][3]);
              dbg.AddLine(a, b, {0.20f, 1.0f, 0.55f, 1.0f});
            }
          }
        }
      }
    }

    state.frame_lights.clear();
    state.frame_lights.reserve(128u);
    BuildArenaLights(state, world, preset, state.frame_lights);
    auto &frame_lights = state.frame_lights;

    /* Full Showcase HUD (press H to toggle clean screenshot/demo view) */
    auto &hud = state.pipeline.Hud();
    hud.Clear();
    if (state.show_hud) {
      const f32 cx = static_cast<f32>(sw_w) * 0.5f;
      const f32 cy = static_cast<f32>(sw_h) * 0.5f;
      const f32 spread = 5.0f + state.recoil * 10.0f;
      const glm::vec4 cross_col = cursor_locked ? glm::vec4{0.92f, 0.98f, 1.0f, 0.90f}
                                                : glm::vec4{1.0f, 0.75f, 0.25f, 0.75f};
      hud.DrawCrosshair(cx, cy, 9.0f, spread, 2.0f, cross_col);
      if (state.hitmarker_timer > 0.0f) {
        DrawHitmarker(hud, cx, cy, 12.0f, {1.0f, 0.35f, 0.15f, state.hitmarker_timer});
      }

      const char *anim_state = "IDLE";
      bool got_graph_state = false;
      if (state.mixamo.loaded && world.IsValid(state.player_entity) &&
          world.Has<mosaic::ecs::AnimationGraphComponent>(state.player_entity)) {
        const auto &ag_c = world.Get<mosaic::ecs::AnimationGraphComponent>(state.player_entity);
        if (ag_c.def != nullptr) {
          for (u32 sm_idx = 0u; sm_idx < ag_c.def->nodes.size(); ++sm_idx) {
            const auto &node = ag_c.def->nodes[sm_idx];
            if (node.kind == mosaic::animation::NodeKind::StateMachine &&
                sm_idx < ag_c.context.sm.size()) {
              const u32 cur = ag_c.context.sm[sm_idx].current;
              if (cur < node.states.size() && !node.states[cur].name.empty()) {
                anim_state = node.states[cur].name.c_str();
                got_graph_state = true;
              }
              break;
            }
          }
        }
      }
      if (!got_graph_state) {
        if (!state.char_grounded) {
          anim_state = (state.char_vel.y > 0.2f) ? "JUMP" : "FALL";
        } else if (state.char_crouching) {
          anim_state = state.is_moving ? "CROUCH WALK" : "CROUCH";
        } else if (state.is_moving) {
          anim_state = state.sprinting ? "RUN" : "WALK";
        }
      }

      /* Sleek dark translucent HUD panel with cyan top accent rule */
      hud.DrawRect(14.0f, 14.0f, 756.0f, 244.0f, {0.03f, 0.05f, 0.09f, 0.80f});
      hud.DrawRect(14.0f, 14.0f, 756.0f, 3.0f, {0.18f, 0.88f, 1.00f, 0.92f});

      const bool boost_active = state.player_in_boost_zone || state.boost_zone_timer > 0.0f;
      char stat_line[180];
      std::snprintf(stat_line, sizeof(stat_line),
                    "MOSAIC SHOWCASE  |  FPS %.0f (P95 %.1f / P99 %.1f MS)  |  SCORE %u  |  %s",
                    state.smoothed_fps, static_cast<double>(state.frame_percentiles.p95_ms),
                    static_cast<double>(state.frame_percentiles.p99_ms), state.score, anim_state);
      hud.DrawText(24.0f, 24.0f, 1.25f, stat_line, {0.94f, 0.98f, 1.0f, 1.0f});

      char mode_line[180];
      std::snprintf(mode_line, sizeof(mode_line), "%s  |  LIGHT: %s [F8/L]  |  SUN ORBIT:%s [F7/O]",
                    state.mixamo.status_label.c_str(), preset.name,
                    state.sun_orbit_enabled ? "ON" : "OFF");
      hud.DrawText(24.0f, 44.0f, 1.12f, mode_line,
                   state.mixamo.loaded ? glm::vec4{0.35f, 1.0f, 0.58f, 1.0f}
                                       : glm::vec4{1.0f, 0.80f, 0.30f, 1.0f});

      char gfx_line_a[180];
      std::snprintf(
          gfx_line_a, sizeof(gfx_line_a), "AA:%s[F9/T]  CAS:%.2f[[/]]  TESS:%s[V]  POM:%s[M]",
          AntiAliasingLabel(state.aa_mode), static_cast<double>(state.cas_sharpness),
          state.tessellation_enabled ? "ON" : "OFF", state.parallax_enabled ? "ON" : "OFF");
      hud.DrawText(24.0f, 64.0f, 1.15f, gfx_line_a, {0.36f, 0.96f, 1.0f, 1.0f});

      char gfx_line_b[180];
      std::snprintf(gfx_line_b, sizeof(gfx_line_b),
                    "BLOOM:%s[F2]  LIGHTS:%u[F3]  SSAO:%s[F4]  CULL:%s[F5]  IBL:%s[F6]  DBG:%s[F1]",
                    state.bloom_enabled ? "ON" : "OFF",
                    state.clustered_lights_enabled ? static_cast<u32>(frame_lights.size()) : 0u,
                    state.ssao_enabled ? "ON" : "OFF", state.gpu_culling_enabled ? "ON" : "OFF",
                    (state.ibl_enabled && !state.sun_orbit_enabled) ? "ON" : "SKY",
                    state.debug_draw_enabled ? "ON" : "OFF");
      hud.DrawText(24.0f, 84.0f, 1.12f, gfx_line_b,
                   state.clustered_lights_enabled ? glm::vec4{0.48f, 0.96f, 0.78f, 1.0f}
                                                  : glm::vec4{0.96f, 0.68f, 0.36f, 1.0f});

      char gpu_line_a[180];
      std::snprintf(gpu_line_a, sizeof(gpu_line_a),
                    "GPU MS  SKIN:%.2f  CULL:%.2f  %s:%.2f  CLUST:%.2f  PBR:%.2f",
                    state.gpu_skin_ms, state.gpu_cull_ms,
                    (state.csm_resolution <= 1024u) ? "CSM1K" : "CSM2K", state.gpu_shadow_ms,
                    state.gpu_cluster_ms, state.gpu_pbr_ms);
      hud.DrawText(24.0f, 104.0f, 1.12f, gpu_line_a, {0.62f, 0.90f, 1.0f, 0.98f});

      char gpu_line_b[180];
      std::snprintf(gpu_line_b, sizeof(gpu_line_b),
                    "GPU MS  SSAO:%.2f  BLOOM:%.2f  TAA:%.2f  POST:%.2f", state.gpu_ssao_ms,
                    state.gpu_bloom_ms, state.gpu_taa_ms, state.gpu_postfx_ms);
      hud.DrawText(24.0f, 124.0f, 1.12f, gpu_line_b, {0.62f, 0.90f, 1.0f, 0.98f});

      const f64 vram_mb =
          static_cast<f64>(state.render_ctx.Targets().EstimatedBytes()) / (1024.0 * 1024.0);
      const u32 fg_passes = static_cast<u32>(
          state.render_ctx.LastFrameGraph().Compiled().executed_pass_indices.size());
      char telem_line[180];
      std::snprintf(
          telem_line, sizeof(telem_line), "DRAWS:%u  TRIS:%u  PASSES:%u  VRAM:%.1fMB  IK:%s",
          state.last_draw_calls, state.last_triangles, fg_passes, vram_mb,
          (state.mixamo.loaded && state.mixamo.head_joint_index != U32_MAX) ? "LOOKAT" : "OFF");
      hud.DrawText(24.0f, 144.0f, 1.12f, telem_line, {0.82f, 0.94f, 0.58f, 0.98f});

      char world_line[192];
      std::snprintf(world_line, sizeof(world_line),
                    "96M COURTYARD  |  BOOST:%u(%s)  |  AI:%u (%u ALERT)  |  NOTIFY:%s",
                    state.boost_hits, boost_active ? "ACTIVE" : "READY", kSentinelCount,
                    state.alerted_sentinel_count,
                    (state.notify_banner_timer > 0.0f && !state.last_notify_name.empty())
                        ? state.last_notify_name.c_str()
                        : "NONE");
      hud.DrawText(24.0f, 164.0f, 1.12f, world_line,
                   (state.alerted_sentinel_count > 0u)
                       ? glm::vec4{1.0f, 0.34f, 0.20f, 1.0f}
                       : ((boost_active || state.notify_banner_timer > 0.0f)
                              ? glm::vec4{0.30f, 1.0f, 0.58f, 1.0f}
                              : glm::vec4{0.42f, 0.88f, 1.0f, 0.95f}));

      char view_line[180];
      const auto &active_vp = kShowcaseViewpoints[state.active_viewpoint %
                                                  static_cast<u32>(kShowcaseViewpoints.size())];
      std::snprintf(view_line, sizeof(view_line),
                    "VIEW[P]: %s  |  PRESS P TO WARP SHOWCASE VIEWPOINTS", active_vp.name);
      hud.DrawText(24.0f, 184.0f, 1.12f, view_line, {1.0f, 0.84f, 0.36f, 1.0f});

      hud.DrawText(
          24.0f, 206.0f, 1.08f,
          "RENDER: F1 DBG  F2 BLM  F3 LGT  F4 SSAO  F5 CULL  F6 IBL  F7/O ORBIT  F8/L PRESET",
          {0.74f, 0.85f, 0.96f, 0.95f});
      hud.DrawText(24.0f, 224.0f, 1.08f,
                   "FX: F9/T AA  [/] SHARP  P VIEW  V/F11 TESS  M/F12 POM  H HUD",
                   {0.74f, 0.85f, 0.96f, 0.95f});

      const std::string_view controls = "WASD MOVE  SHIFT RUN  SPACE JUMP  C CROUCH  E MONTAGE  "
                                        "LMB SHOOT  RMB ORB  SCROLL ZOOM  R RESET";
      const f32 bar_scale = 1.15f;
      const f32 bar_w = static_cast<f32>(controls.size()) * 6.0f * bar_scale + 24.0f;
      const f32 bar_x = std::max(14.0f, (static_cast<f32>(sw_w) - bar_w) * 0.5f);
      const f32 bar_y = static_cast<f32>(sw_h) - 36.0f;
      hud.DrawRect(bar_x, bar_y, bar_w, 24.0f, {0.03f, 0.05f, 0.09f, 0.78f});
      hud.DrawRect(bar_x, bar_y, bar_w, 2.0f, {0.18f, 0.88f, 1.00f, 0.70f});
      hud.DrawText(bar_x + 12.0f, bar_y + 7.0f, bar_scale, controls, {0.88f, 0.92f, 0.98f, 0.95f});
    }

    state.gpu_scene.ClearQueue();
    state.dynamic_mat_cursor = 0u;
    const bool rebuild_all_mats = state.materials_dirty;
    if (rebuild_all_mats) {
      state.material_cursor = 0u;
    }

    auto mesh_for = [&state](MeshKind kind) -> mosaic::gfx_3d::MeshHandle {
      if (kind == MeshKind::Sphere) {
        return state.sphere_mesh;
      }
      if (kind == MeshKind::Cylinder) {
        return state.cylinder_mesh;
      }
      if (kind == MeshKind::TessFloor) {
        return state.tess_floor_mesh;
      }
      return state.box_mesh;
    };

    for (auto [e, wt, vis] :
         world.View<const mosaic::ecs::WorldTransformComponent, RenderVisual>()) {
      (void)e;
      const bool flashing = vis.hit_flash > 0.0f;
      const bool is_dynamic = flashing || vis.was_flashing || vis.is_sentinel;
      mosaic::gfx_3d::MaterialHandle mat_handle{};

      if (!rebuild_all_mats && !is_dynamic && vis.cached_mat.IsValid()) {
        mat_handle = vis.cached_mat;
      } else {
        glm::vec4 col = vis.color;
        f32 emissive = vis.emissive_strength;
        glm::vec3 emissive_col = vis.emissive_color;
        if (flashing) {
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

        const PbrTextureSet *pbr_set = nullptr;
        f32 pom_depth = 0.0f;
        if (vis.surface == SurfaceMaterialKind::Grid && state.grid_pbr.ready) {
          pbr_set = &state.grid_pbr;
          pom_depth = kGridParallaxScale;
        } else if (vis.surface == SurfaceMaterialKind::Panel && state.panel_pbr.ready) {
          pbr_set = &state.panel_pbr;
          pom_depth = kPanelParallaxScale;
        } else if (vis.surface == SurfaceMaterialKind::BrushedMetal && state.metal_pbr.ready) {
          pbr_set = &state.metal_pbr;
          pom_depth = kMetalParallaxScale;
        }
        if (pbr_set != nullptr && state.has_pbr_repeat_sampler) {
          mat.albedo_bindless = pbr_set->albedo.bindless_slot;
          mat.normal_bindless = pbr_set->normal.bindless_slot;
          mat.orm_bindless = pbr_set->orm.bindless_slot;
          mat.height_bindless = pbr_set->height.bindless_slot;
          mat.sampler_bindless = state.pbr_repeat_sampler_slot;
          mat.uv_scale = vis.uv_scale;
          mat.normal_scale = vis.normal_scale;

          if (vis.allow_tessellation && state.tessellation_enabled &&
              mat.blend_mode == mosaic::gfx::MaterialBlendMode::Opaque && !mat.double_sided) {
            mat.tessellation_factor = kFloorTessellationFactor;
            mat.displacement_scale = kFloorDisplacementScale;
          } else if (vis.allow_parallax && state.parallax_enabled && pom_depth > 0.0f) {
            mat.parallax_scale = pom_depth;
          }
        }

        if (is_dynamic) {
          mat_handle = state.AllocDynamicMaterial(mat);
          if (!flashing && vis.cached_mat.IsValid() && !vis.is_sentinel) {
            (void)state.gpu_scene.UpdateMaterial(vis.cached_mat, mat);
            mat_handle = vis.cached_mat;
          }
        } else if (rebuild_all_mats || !vis.cached_mat.IsValid()) {
          vis.cached_mat = state.AllocMaterial(mat);
          mat_handle = vis.cached_mat;
        }
        vis.was_flashing = flashing;
      }

      state.gpu_scene.Submit(mosaic::gfx_3d::RenderObject{
          .model = wt.world,
          .mesh = mesh_for(vis.mesh),
          .material = mat_handle,
          .casts_shadow = vis.casts_shadow,
      });
    }
    state.materials_dirty = false;

    (void)mosaic::gfx_3d::EcsRenderSync::SubmitRenderables(world, state.gpu_scene,
                                                           /*clear_queue=*/false);

    if (!state.mixamo.loaded || !state.mixamo_mesh.IsValid()) {
      const f32 swing =
          state.is_moving ? std::sin(state.bob_phase) * (state.sprinting ? 0.72f : 0.45f) : 0.0f;
      const f32 squat = state.char_crouching ? 0.28f : 0.0f;
      const f32 air_tuck = state.char_grounded ? 0.0f : 0.35f;
      const f32 bounce = state.is_moving ? std::abs(std::cos(state.bob_phase)) * 0.04f : 0.0f;

      glm::mat4 root =
          glm::translate(glm::mat4(1.0f),
                         glm::vec3(state.player_pos.x, state.feet_y + bounce, state.player_pos.z));
      root =
          glm::rotate(root, state.char_yaw + kCharacterModelYawOffset, glm::vec3(0.0f, 1.0f, 0.0f));

      const glm::vec4 body_col{0.24f, 0.56f, 0.86f, 0.48f};
      const glm::vec4 limb_col{0.78f, 0.82f, 0.88f, 0.52f};
      const glm::vec4 visor_col{0.15f, 0.92f, 1.0f, 0.16f};

      auto submit_part = [&](MeshKind kind, const glm::mat4 &model, const glm::vec4 &albedo_rough,
                             f32 metallic, f32 emissive) {
        mosaic::gfx_3d::GpuMaterial mat{};
        mat.base_color = glm::vec4(albedo_rough.r, albedo_rough.g, albedo_rough.b, 1.0f);
        mat.roughness = albedo_rough.a;
        mat.metallic = metallic;
        mat.emissive_strength = emissive;
        state.gpu_scene.Submit(mosaic::gfx_3d::RenderObject{
            .model = model,
            .mesh = mesh_for(kind),
            .material = state.AllocDynamicMaterial(mat),
            .casts_shadow = true,
        });
      };

      const glm::mat4 pelvis = glm::translate(root, glm::vec3(0.0f, 0.92f - squat, 0.0f));
      submit_part(MeshKind::Box, glm::scale(pelvis, glm::vec3(0.34f, 0.18f, 0.22f)), limb_col,
                  0.08f, 0.0f);
      const glm::mat4 chest = glm::translate(pelvis, glm::vec3(0.0f, 0.32f, 0.0f));
      submit_part(MeshKind::Box, glm::scale(chest, glm::vec3(0.42f, 0.44f, 0.26f)), body_col, 0.15f,
                  0.0f);

      const glm::mat4 head = glm::translate(chest, glm::vec3(0.0f, 0.38f, 0.0f));
      submit_part(MeshKind::Sphere, glm::scale(head, glm::vec3(0.28f)), limb_col, 0.10f, 0.0f);
      submit_part(MeshKind::Box,
                  glm::scale(glm::translate(head, glm::vec3(0.0f, 0.02f, 0.12f)),
                             glm::vec3(0.18f, 0.07f, 0.06f)),
                  visor_col, 0.65f, 0.65f);

      auto submit_limb = [&](const glm::mat4 &pivot_m, f32 rot_x, const glm::vec3 &sz,
                             const glm::vec4 &c) {
        glm::mat4 m = glm::rotate(pivot_m, rot_x, glm::vec3(1.0f, 0.0f, 0.0f));
        m = glm::translate(m, glm::vec3(0.0f, -sz.y * 0.5f, 0.0f));
        submit_part(MeshKind::Box, glm::scale(m, sz), c, 0.08f, 0.0f);
      };
      const f32 leg_len = 0.84f - squat;
      submit_limb(glm::translate(pelvis, glm::vec3(-0.11f, -0.05f, 0.0f)), swing - air_tuck,
                  {0.14f, leg_len, 0.15f}, limb_col);
      submit_limb(glm::translate(pelvis, glm::vec3(0.11f, -0.05f, 0.0f)), -swing + air_tuck * 0.5f,
                  {0.14f, leg_len, 0.15f}, limb_col);
      submit_limb(glm::translate(chest, glm::vec3(-0.28f, 0.16f, 0.0f)), -swing * 0.85f,
                  {0.12f, 0.62f, 0.12f}, limb_col);
      submit_limb(glm::translate(chest, glm::vec3(0.28f, 0.16f, 0.0f)),
                  swing * 0.85f - state.recoil * 1.1f, {0.12f, 0.62f, 0.12f}, limb_col);
    }

    const f32 fovy_rad = glm::radians(68.0f);
    const f32 aspect = static_cast<f32>(sw_w) / static_cast<f32>(std::max(sw_h, 1u));
    const glm::mat4 view = glm::lookAt(state.cam_pos, state.cam_pos + state.cam_fwd, state.cam_up);
    const glm::mat4 proj =
        mosaic::gfx_3d::ReverseZPerspective(fovy_rad, aspect, kCameraNearZ, kCameraFarZ);

    AtmospherePreset atm = preset.atmosphere;
    if (state.sun_orbit_enabled) {
      state.sun_orbit_angle += static_cast<f32>(frame.frame_dt) * 0.22f;
      const f32 elev = glm::radians(32.0f + 22.0f * std::sin(state.sun_orbit_angle * 0.5f));
      const f32 azim = state.sun_orbit_angle;
      atm.sun_dir = {
          std::cos(elev) * std::sin(azim),
          std::sin(elev),
          std::cos(elev) * std::cos(azim),
      };
    }

    const bool do_cap =
        state.renderdoc.IsAttached() && host.GetApp().CaptureFrame() == frame.frame_index;

    auto frame_res = state.render_ctx.BeginFrame(rhi);
    if (!frame_res) {
      std::fprintf(stderr, "[TPS] RenderContext::BeginFrame failed: %s\n",
                   frame_res.error().message.c_str());
      host.RequestExit(1);
      return;
    }
    auto &fg_frame = *frame_res;
    if (!fg_frame.IsSkipped()) {
      std::span<const mosaic::gfx::GraphHandle> skin_read_span{};
#if defined(MOSAIC_HAS_ANIM_GFX) && MOSAIC_HAS_ANIM_GFX
      if (state.using_gpu_skinning && !state.skin_palette_copy.empty()) {
        const std::array<mosaic::anim_gfx::GpuSkinningEntry, 1> entries = {
            {{&state.gpu_skinned_mesh, state.skin_palette_copy}}};
        skin_read_span = state.skinning_pass.AddToGraph(fg_frame, {.entries = entries});
        BindSkinnedOutput(state);
      }
#endif
      /* After skinning, which decides the buffers the character is drawn from. */
      if (state.mixamo.loaded && state.mixamo_mesh.IsValid()) {
        SubmitCharacter(state);
      }

      const u32 ibl_idx = state.active_lighting_preset % kLightingPresetCount;
      const mosaic::gfx_3d::Forward3DFrameInput input{
          .scene = &state.gpu_scene,
          .camera = {.view = view,
                     .proj = proj,
                     .position = state.cam_pos,
                     .fovy_rad = fovy_rad,
                     .near_z = kCameraNearZ,
                     .far_z = kCameraFarZ},
          .sun = {.direction = atm.sun_dir, .color = atm.sun_color, .intensity = atm.sun_intensity},
          .lights = frame_lights,
          .clustered_lights = state.clustered_lights_enabled,
          .gpu_culling = state.gpu_culling_enabled,
          .ssao = state.ssao_enabled,
          .hud = state.show_hud,
          .aa_mode = state.aa_mode,
          .shadow_distance = kDefaultShadowDistance,
          .cascade_lambda = 0.55f,
          .fog_density = atm.fog_density,
          .exposure = atm.exposure,
          .ssao_settings = {.half_res = true},
          .ssao_strength = preset.ssao_strength,
          .post = {.bloom_intensity = state.bloom_enabled ? preset.bloom_intensity : 0.0f,
                   .bloom_enabled = state.bloom_enabled,
                   .taa_feedback_min = 0.05f,
                   .taa_feedback_max = 0.25f,
                   .sharpen_strength = state.cas_sharpness},
          .ibl = state.preset_ibl_ready[ibl_idx]
                     ? mosaic::gfx_3d::IblInput::From(state.preset_ibls[ibl_idx])
                     : mosaic::gfx_3d::IblInput{},
          .edit_uniforms =
              [&state, &atm](mosaic::gfx_3d::FrameUniforms &ubo) {
                ubo.sky_zenith = glm::vec4(atm.sky_zenith, atm.ambient_intensity);
                ubo.sky_horizon = glm::vec4(atm.sky_horizon, atm.fog_height_falloff);
                ubo.ground_col = glm::vec4(atm.ground_color, atm.fog_start);
                /* An orbiting sun no longer matches the baked sky, so image lighting is off. */
                ubo.ibl_slots = (state.ibl_enabled && !state.sun_orbit_enabled)
                                    ? state.active_ibl_slots
                                    : glm::uvec4(0u);
              },
          .geometry_reads = skin_read_span,
      };
      if (auto r = state.pipeline.AddToGraph(fg_frame, input); !r) {
        std::fprintf(stderr, "[TPS] Forward3DPipeline::AddToGraph failed: %s\n",
                     r.error().message.c_str());
        host.RequestExit(1);
      }

      state.uploader.Track(fg_frame);
      state.screenshot.AddToGraph(rhi, fg_frame, fg_frame.ImportSwapchain(), frame.frame_index);
      auto render_res =
          state.render_ctx.EndFrame(rhi, fg_frame, do_cap ? &state.renderdoc : nullptr);
      if (!render_res) {
        std::fprintf(stderr, "[TPS] RenderContext::EndFrame failed: %s\n",
                     render_res.error().message.c_str());
        host.RequestExit(1);
        return;
      }
      state.uploader.Reclaim(rhi);
      const mosaic::gfx_3d::Forward3DStats &stats = state.pipeline.Stats();
      state.last_draw_calls = stats.shadow.draw_calls + stats.forward.draw_calls;
      state.last_triangles = stats.shadow.triangles + stats.forward.triangles;
    }

    if (!state.bloom_enabled) {
      state.gpu_bloom_ms = 0.0;
    }
    if (!state.clustered_lights_enabled) {
      state.gpu_cluster_ms = 0.0;
    }
    if (!state.ssao_enabled) {
      state.gpu_ssao_ms = 0.0;
    }
    if (state.aa_mode != mosaic::gfx_3d::AntiAliasingMode::Taa) {
      state.gpu_taa_ms = 0.0;
    }
    if (!state.gpu_culling_enabled) {
      state.gpu_cull_ms = 0.0;
    }
    if (!state.using_gpu_skinning) {
      state.gpu_skin_ms = 0.0;
    }
    for (const auto &timing : state.render_ctx.LastGpuTimings()) {
      const std::string_view label{timing.name};
      if (label == "Skin") {
        state.gpu_skin_ms = timing.gpu_ms;
      } else if (label == "GpuCull" || label == "GpuCullPass") {
        state.gpu_cull_ms = timing.gpu_ms;
      } else if (label == "ShadowCSM") {
        state.gpu_shadow_ms = timing.gpu_ms;
      } else if (label == "ClusterCull") {
        state.gpu_cluster_ms = timing.gpu_ms;
      } else if (label == "Main3D" || label == "PBR") {
        state.gpu_pbr_ms = timing.gpu_ms;
      } else if (label == "SSAO") {
        state.gpu_ssao_ms = timing.gpu_ms;
      } else if (label == "Bloom") {
        state.gpu_bloom_ms = timing.gpu_ms;
      } else if (label == "TAA" || label == "TaaResolve") {
        state.gpu_taa_ms = timing.gpu_ms;
      } else if (label == "PostFX") {
        state.gpu_postfx_ms = timing.gpu_ms;
      }
    }
  }
}

void RunOnShutdown(TpsSampleState &state, mosaic::RuntimeHost &host) {
  mosaic::input::SetCursorLocked(false);
  /* Destroys the physics scene and audio runtime. */
  (void)state.module_manager.DeactivateAll(host.GetApp());
  state.ecs_runtime.Detach();

  if (state.rhi) {
    auto &rhi = *state.rhi;
    state.render_ctx.WaitIdle(rhi);
    (void)rhi.CollectGarbage();
    if (auto shot = state.screenshot.Finish(); !shot) {
      std::fprintf(stderr, "Screenshot failed: %s\n", shot.error().message.c_str());
      host.RequestExit(1);
    }

    for (u32 i = 0u; i < kLightingPresetCount; ++i) {
      if (state.preset_ibl_ready[i]) {
        mosaic::gfx::DestroyProceduralIbl(rhi, state.preset_ibls[i]);
        state.preset_ibl_ready[i] = false;
      }
    }

    state.grid_pbr.Destroy(rhi);
    state.panel_pbr.Destroy(rhi);
    state.metal_pbr.Destroy(rhi);
    state.mixamo.embedded_pbr.Destroy(rhi);
    if (state.pbr_repeat_sampler) {
      (void)rhi.Destroy(state.pbr_repeat_sampler);
    }
    for (auto &sub : state.mixamo_submeshes) {
      if (sub.index_buffer) {
        (void)rhi.Destroy(sub.index_buffer);
      }
    }
    state.mixamo_submeshes.clear();
    state.pipeline.Destroy();
    state.uploader = mosaic::gfx::StagingUploader{};
    state.gpu_scene.DestroyAll(rhi);
#if defined(MOSAIC_HAS_ANIM_GFX) && MOSAIC_HAS_ANIM_GFX
    state.gpu_skinned_mesh.Destroy(rhi);
    state.skinning_pass.Destroy();
#endif
    state.render_ctx.Destroy(rhi);
    state.rhi.reset();
  }
}

} /* namespace tps_sample */
