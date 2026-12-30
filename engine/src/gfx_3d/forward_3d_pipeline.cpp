#include <mosaic/gfx_3d/forward_3d_pipeline.hpp>

#include <algorithm>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>

#include <glm/gtc/matrix_inverse.hpp>

#include <mosaic/assets/assets.hpp>

namespace mosaic::gfx_3d {

namespace {

/* Replaces out with the created pass, or returns its error. */
template <typename T> [[nodiscard]] VoidResult Adopt(T &out, Result<T> created) {
  if (!created) {
    return std::unexpected(created.error());
  }
  out = std::move(*created);
  return {};
}

} /* namespace */

Forward3DPipeline::Forward3DPipeline(Forward3DPipeline &&other) noexcept {
  *this = std::move(other);
}

Forward3DPipeline &Forward3DPipeline::operator=(Forward3DPipeline &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    config_ = other.config_;
    shader_subscriptions_ = std::move(other.shader_subscriptions_);
    shaders_changed_ = std::move(other.shaders_changed_);
    uniforms_ = std::move(other.uniforms_);
    reflection_uniforms_ = std::move(other.reflection_uniforms_);
    pbr_ = std::move(other.pbr_);
    sky_ = std::move(other.sky_);
    shadows_ = std::move(other.shadows_);
    clustered_ = std::move(other.clustered_);
    cull_ = std::move(other.cull_);
    shadow_cull_ = std::move(other.shadow_cull_);
    depth_velocity_ = std::move(other.depth_velocity_);
    hzb_ = std::move(other.hzb_);
    ssao_ = std::move(other.ssao_);
    water_ = std::move(other.water_);
    decals_ = std::move(other.decals_);
    outlines_ = std::move(other.outlines_);
    particles_3d_ = std::move(other.particles_3d_);
    post_ = std::move(other.post_);
    debug_ = std::move(other.debug_);
    hud_ = std::move(other.hud_);
    stats_ = other.stats_;
    prev_view_proj_ = other.prev_view_proj_;
    prev_origin_ = other.prev_origin_;
    has_history_ = std::exchange(other.has_history_, false);
    hzb_built_ = std::exchange(other.hzb_built_, false);
    jitter_index_ = other.jitter_index_;
    width_ = other.width_;
    height_ = other.height_;
  }
  return *this;
}

Forward3DPipeline::~Forward3DPipeline() noexcept { Destroy(); }

Result<Forward3DPipeline> Forward3DPipeline::Create(rhi::RhiDevice &device, const Assets &assets,
                                                    const Forward3DConfig &cfg) {
  if (cfg.ssao && !cfg.gpu_culling) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "Forward3DPipeline::Create: ssao needs gpu_culling"});
  }
  Forward3DPipeline pipeline;
  if (auto r = pipeline.Init(device, assets, cfg); !r) {
    return std::unexpected(r.error());
  }
  return pipeline;
}

void Forward3DPipeline::AttachHotReload(gfx::ShaderHotReloader &reloader) {
  using enum rhi::ShaderStage;
  shader_subscriptions_.clear();
  shaders_changed_ = std::make_shared<bool>(false);
  const auto use = [&](bool enabled, const char *program,
                       std::initializer_list<rhi::ShaderStage> stages) {
    for (const rhi::ShaderStage stage : stages) {
      if (enabled) {
        shader_subscriptions_.push_back(reloader.Subscribe(
            std::string(program) + "." + gfx::ShaderStageName(stage), stage,
            [device = device_, changed = shaders_changed_](const gfx::ShaderReloadEvent &event) {
              (void)device->Destroy(event.new_shader); /* the passes load their own */
              *changed = true;
              return true;
            }));
      }
    }
  };
  const Forward3DConfig &cfg = config_;
  use(true, "forward_pbr", {Vertex, Fragment});
  use(true, "forward_pbr_opaque", {Fragment});
  use(device_ != nullptr && device_->GetCaps().tessellation_shader, "forward_pbr_tess",
      {Vertex, Hull, Domain});
  use(cfg.sky, "sky_dome", {Vertex, Fragment});
  use(cfg.shadows, "shadow_depth", {Vertex, Fragment});
  use(cfg.clustered_lights, "cluster_cull", {Compute});
  use(cfg.gpu_culling, "cull", {Compute});
  use(cfg.gpu_culling, "depth_velocity", {Vertex, Fragment});
  use(cfg.gpu_culling, "depth_velocity_depth_only", {Fragment});
  use(cfg.gpu_culling, "hzb_build", {Compute});
  use(cfg.ssao, "ssao", {Vertex, Fragment});
  use(cfg.ssao, "ssao_blur", {Vertex, Fragment});
  use(cfg.hdr_post, "bloom_downsample", {Vertex, Fragment});
  use(cfg.hdr_post, "bloom_upsample", {Vertex, Fragment});
  use(cfg.hdr_post, "tonemap_post", {Vertex, Fragment});
  use(cfg.hdr_post, "taa_resolve", {Vertex, Fragment});
  use(cfg.hdr_post, "fxaa_cas_post", {Vertex, Fragment});
  use(cfg.water, "water_surface", {Vertex, Fragment});
  use(cfg.decals, "decal", {Vertex, Fragment});
  use(cfg.outlines, "outline", {Vertex, Fragment});
  use(cfg.particles_3d, "particle_3d", {Vertex, Fragment});
  use(cfg.debug_draw, "debug_line", {Vertex, Fragment});
  use(cfg.hud, "ui_quad", {Vertex, Fragment});
}

Result<bool> Forward3DPipeline::ReloadChangedShaders(const Assets &assets) {
  if (!IsValid() || !shaders_changed_ || !std::exchange(*shaders_changed_, false)) {
    return false;
  }
  MOSAIC_TRY_ASSIGN(Forward3DPipeline rebuilt, Create(*device_, assets, config_));
  rebuilt.shader_subscriptions_ = std::move(shader_subscriptions_);
  rebuilt.shaders_changed_ = std::move(shaders_changed_);
  *this = std::move(rebuilt);
  return true;
}

VoidResult Forward3DPipeline::Init(rhi::RhiDevice &device, const Assets &assets,
                                   const Forward3DConfig &cfg) {
  device_ = &device;
  config_ = cfg;
  const rhi::Format scene_format =
      cfg.hdr_post ? HdrPostProcessPass::kHdrFormat : HdrPostProcessDesc{}.output_format;

  MOSAIC_TRY(Adopt(uniforms_, FrameUniformBuffer::Create(device)));
  MOSAIC_TRY(Adopt(pbr_, ForwardPbrPass::Create(device, assets, {.color_format = scene_format})));
  if (cfg.sky) {
    MOSAIC_TRY(Adopt(sky_, SkyDomePass::Create(device, assets, {.color_format = scene_format})));
  }
  if (cfg.shadows) {
    MOSAIC_TRY(Adopt(shadows_, CascadeShadowPass::Create(
                                   device, assets, {.cascade_resolution = cfg.csm_resolution})));
  }
  if (cfg.clustered_lights) {
    MOSAIC_TRY(Adopt(clustered_, ClusteredLightingPass::Create(device, assets)));
  }
  if (cfg.gpu_culling) {
    MOSAIC_TRY(Adopt(cull_, GpuCullPass::Create(device, assets)));
    if (cfg.shadows) {
      MOSAIC_TRY(Adopt(shadow_cull_, GpuCullPass::Create(device, assets)));
    }
    MOSAIC_TRY(Adopt(depth_velocity_, DepthVelocityPass::Create(device, assets)));
    MOSAIC_TRY(Adopt(hzb_, HzbPyramidPass::Create(device, assets)));
  }
  if (cfg.ssao) {
    MOSAIC_TRY(Adopt(ssao_, SsaoPass::Create(device, assets)));
  }
  if (cfg.water) {
    MOSAIC_TRY(Adopt(reflection_uniforms_, FrameUniformBuffer::Create(device)));
    MOSAIC_TRY(
        Adopt(water_, WaterSurfacePass::Create(device, assets, {.color_format = scene_format})));
  }
  if (cfg.decals) {
    MOSAIC_TRY(Adopt(decals_, DecalPass::Create(device, assets, {.color_format = scene_format})));
  }
  if (cfg.outlines) {
    MOSAIC_TRY(
        Adopt(outlines_, OutlinePass::Create(device, assets, {.color_format = scene_format})));
  }
  if (cfg.particles_3d) {
    MOSAIC_TRY(Adopt(particles_3d_,
                     Particle3DPass::Create(device, assets, {.color_format = scene_format})));
  }
  if (cfg.hdr_post) {
    MOSAIC_TRY(Adopt(post_, HdrPostProcessPass::Create(device, assets)));
  }
  if (cfg.debug_draw) {
    MOSAIC_TRY(Adopt(debug_, DebugDraw::Create(device, assets, {.color_format = scene_format})));
  }
  if (cfg.hud) {
    MOSAIC_TRY(Adopt(hud_, gfx::HudRenderer::Create(device, assets)));
  }
  return {};
}

void Forward3DPipeline::Destroy() noexcept {
  shader_subscriptions_.clear();
  shaders_changed_.reset();
  hud_.Destroy();
  debug_.Destroy();
  post_.Destroy();
  particles_3d_.Destroy();
  outlines_.Destroy();
  decals_.Destroy();
  water_.Destroy();
  ssao_.Destroy();
  hzb_.Destroy();
  depth_velocity_.Destroy();
  shadow_cull_.Destroy();
  cull_.Destroy();
  clustered_.Destroy();
  shadows_.Destroy();
  sky_.Destroy();
  pbr_.Destroy();
  reflection_uniforms_.Destroy();
  uniforms_.Destroy();
  stats_ = {};
  has_history_ = false;
  hzb_built_ = false;
  jitter_index_ = 0u;
  width_ = 0u;
  height_ = 0u;
  device_ = nullptr;
}

Result<gfx::GraphHandle> Forward3DPipeline::AddToGraph(gfx::FrameBuilder &frame,
                                                       const Forward3DFrameInput &in) {
  if (!IsValid() || in.scene == nullptr) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "Forward3DPipeline::AddToGraph: needs a live pipeline and scene"});
  }
  if (frame.IsSkipped()) {
    return gfx::GraphHandle{};
  }

  Forward3DTargets targets{};
  targets.output = in.output.IsValid() ? in.output : frame.ImportSwapchain();
  if (!targets.output.IsValid()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "Forward3DPipeline::AddToGraph: no output target"});
  }
  const auto [width, height] = frame.Extent(targets.output);
  const auto view = frame.BeginView(in.target_prefix, width, height);
  if (frame.WasResized() || in.reset_history || width != width_ || height != height_) {
    has_history_ = false;
    hzb_built_ = false;
    jitter_index_ = 0u;
    width_ = width;
    height_ = height;
  }

  const RenderCameraDesc &camera = in.camera;
  const bool hdr = post_.IsValid();
  const AntiAliasingMode aa = hdr ? in.aa_mode.value_or(config_.aa_mode) : AntiAliasingMode::None;
  const bool msaa = aa == AntiAliasingMode::Msaa4x;
  const bool taa = aa == AntiAliasingMode::Taa && post_.HasTaa();
  const bool fxaa = aa == AntiAliasingMode::Fxaa && post_.HasFxaa();
  const bool run_clustered = in.clustered_lights && clustered_.IsValid();
  const bool run_cull = in.gpu_culling && cull_.IsValid();
  const bool run_shadows = in.shadows && shadows_.IsValid() && in.sun.intensity > 1e-4f;
  const bool run_sky = in.sky && sky_.IsValid();
  const bool run_water = water_.IsValid() && !in.water_surfaces.empty();
  const bool run_decals = decals_.IsValid() && !in.decals.empty();
  const bool run_outlines = outlines_.IsValid() && !in.outline_targets.empty();
  const bool run_particles = particles_3d_.IsValid() && !in.particles_3d.empty();
  const bool snapshot =
      (in.capture_scene_snapshot || run_water || run_decals || run_particles) && hdr && !msaa;

  const rhi::TextureUsage color_usage =
      snapshot ? (rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                  rhi::TextureUsage::TransferSource)
               : rhi::TextureUsage::None;
  const rhi::TextureUsage depth_usage =
      snapshot ? (rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled |
                  rhi::TextureUsage::TransferSource)
               : rhi::TextureUsage::None;
  targets.color =
      hdr ? frame.Target("HdrColor", HdrPostProcessPass::kHdrFormat, width, height, color_usage)
          : targets.output;
  targets.depth = frame.Target("SceneDepth", rhi::Format::D32_FLOAT, width, height, depth_usage);
  if (snapshot) {
    constexpr rhi::TextureUsage kSnapshotUsage =
        rhi::TextureUsage::TransferDestination | rhi::TextureUsage::Sampled;
    targets.color_snapshot = frame.Target("SceneColorSnapshot", HdrPostProcessPass::kHdrFormat,
                                          width, height, kSnapshotUsage);
    targets.depth_snapshot =
        frame.Target("SceneDepthSnapshot", rhi::Format::D32_FLOAT, width, height, kSnapshotUsage);
  }
  gfx::GraphHandle msaa_color{};
  gfx::GraphHandle msaa_depth{};
  if (msaa) {
    msaa_color = frame.Target("MsaaColor4x", HdrPostProcessPass::kHdrFormat, width, height,
                              rhi::TextureUsage::ColorAttachment, 4u);
    msaa_depth = frame.Target("MsaaDepth4x", rhi::Format::D32_FLOAT, width, height,
                              rhi::TextureUsage::DepthStencilAttachment, 4u);
  }

  const glm::mat4 view_proj = camera.proj * camera.view;
  const glm::mat4 inv_view_proj = glm::inverse(view_proj);
  glm::mat4 jittered_proj = camera.proj;
  glm::vec2 jitter{0.0f, 0.0f};
  if (taa) {
    jitter = ComputeTaaJitterNdc(jitter_index_, width, height);
    jittered_proj = ApplyTaaJitter(camera.proj, jitter);
  }
  /* The last frame's matrix for positions relative to this frame's origin. Everything that looks
     back uses it: motion vectors, TAA and the occlusion test. */
  const glm::mat4 last_view_proj =
      glm::translate(prev_view_proj_, glm::vec3(camera.world_origin - prev_origin_));
  const glm::mat4 prev_view_proj = has_history_ ? last_view_proj : view_proj;
  const glm::vec3 sun_dir = glm::normalize(in.sun.direction);

  stats_ = {};
  stats_.objects_considered = static_cast<u32>(in.scene->Queue().size());
  stats_.gpu_driven = run_cull;

  gfx::GraphHandle light_grid{};
  if (run_clustered) {
    light_grid = clustered_.AddToGraph(frame, {.lights = in.lights,
                                               .view = camera.view,
                                               .proj = camera.proj,
                                               .near_z = camera.near_z,
                                               .far_z = camera.far_z});
    stats_.lights = static_cast<u32>(in.lights.size());
  }

  gfx::GraphHandle indirect{};
  if (run_cull) {
    indirect =
        cull_.AddToGraph(frame, {.scene = in.scene,
                                 .view_proj = view_proj,
                                 .camera_pos = camera.position,
                                 .fovy_rad = camera.fovy_rad,
                                 .hzb = hzb_.BuildCullInput(frame, last_view_proj, hzb_built_),
                                 .layer_mask = in.layer_mask,
                                 .reads = in.geometry_reads,
                                 .out_submitted = &stats_.cull_submitted});
  }

  CascadeShadowData cascades{};
  if (run_shadows) {
    const f32 aspect = static_cast<f32>(width) / static_cast<f32>(std::max(height, 1u));
    cascades = ComputeCascadeMatrices(camera.view, camera.fovy_rad, aspect, camera.near_z,
                                      in.shadow_distance, -sun_dir, shadows_.CascadeResolution(),
                                      in.cascade_lambda);
    targets.shadow_map = shadows_.AddToGraph(
        frame, {.scene = in.scene,
                .cascades = cascades,
                .layer_mask = in.shadow_layer_mask,
                .cull = (run_cull && shadow_cull_.IsValid()) ? &shadow_cull_ : nullptr,
                .reads = in.geometry_reads,
                .out_stats = &stats_.shadow});
    stats_.shadow_cascades = static_cast<u32>(cascades.light_vp.size());
  }

  const glm::vec4 clip_plane = in.clip_plane;
  const bool has_clip_plane =
      glm::dot(glm::vec3{clip_plane}, glm::vec3{clip_plane}) > 0.0f || clip_plane.w != 0.0f;
  const bool hw_clip = device_->GetCaps().shader_clip_distance;
  const bool need_prepass =
      run_cull && depth_velocity_.IsValid() && !(msaa && !in.ssao) && !(has_clip_plane && !hw_clip);
  bool ran_prepass = false;
  bool builds_hzb = false;
  if (need_prepass) {
    targets.velocity =
        depth_velocity_.AddToGraph(frame, {.cull_pass = &cull_,
                                           .cull_indirect = indirect,
                                           .depth_target = targets.depth,
                                           .curr_vp_jittered = jittered_proj * camera.view,
                                           .curr_vp_unjittered = view_proj,
                                           .prev_vp_unjittered = prev_view_proj,
                                           .clip_plane = clip_plane,
                                           .write_velocity = taa});
    ran_prepass = true;
    builds_hzb =
        hzb_.AddToGraph(frame, {.depth = targets.depth, .after_pass = "DepthVelocityPrePass"})
            .IsValid();
    if (in.ssao && ssao_.IsValid()) {
      targets.ambient_occlusion = ssao_.AddToGraph(frame, {.depth = targets.depth,
                                                           .proj = camera.proj,
                                                           .settings = in.ssao_settings,
                                                           .pass_name = "SsaoPreForward",
                                                           .after_pass = "DepthVelocityPrePass"});
    }
  }

  FrameUniforms ubo{};
  ubo.SetCamera(camera.view, jittered_proj, camera.position, in.fog_density)
      .SetSun(sun_dir, in.sun.color, in.sun.intensity)
      .SetExposure(in.exposure)
      .SetShadows(cascades, run_shadows ? shadows_.ShadowTextureBindless() : 0u,
                  run_shadows ? shadows_.ShadowSamplerBindless() : 0u,
                  run_shadows ? shadows_.AtlasResolution() : 2048u,
                  run_shadows ? kShadowModeCsm4 : kShadowModeNone)
      .SetOutputMode(frame.TextureFormat(targets.output), hdr)
      .SetClustered(camera.near_z, camera.far_z, width, height,
                    run_clustered ? clustered_.LightsBufferSlot() : 0u,
                    run_clustered ? clustered_.GridBufferSlot() : 0u,
                    run_clustered ? clustered_.IndicesBufferSlot() : 0u, run_clustered)
      .SetSsao(targets.ambient_occlusion.IsValid() ? ssao_.OutputBindlessSlot() : 0u,
               ssao_.IsValid() ? ssao_.SamplerSlot() : 0u, in.ssao_strength)
      .SetVelocitySlot(targets.velocity.IsValid() ? depth_velocity_.VelocityBindlessSlot() : 0u)
      .SetIbl(in.ibl.environment_slot, in.ibl.brdf_lut_slot, in.ibl.environment_mips,
              in.ibl.sampler_slot);
  ubo.inv_view_proj = inv_view_proj;
  ubo.SetClipPlane(clip_plane);
  if (in.edit_uniforms) {
    in.edit_uniforms(ubo);
  }
  MOSAIC_TRY(uniforms_.Update(frame, ubo));

  if (run_water && in.water_planar_reflection && in.water_surfaces[0].reflection_enabled &&
      reflection_uniforms_.IsValid() && hdr && !msaa) {
    const auto refl_targets = water_.AcquireReflectionTargets(
        frame, width, height, in.water_surfaces[0], HdrPostProcessPass::kHdrFormat);
    if (refl_targets.color.IsValid() && refl_targets.depth.IsValid()) {
      const PlanarReflectionCamera refl_cam = ComputePlanarReflectionViewProj(
          camera.view, camera.proj, camera.position, in.water_surfaces[0].plane_height);
      FrameUniforms refl_ubo = ubo;
      refl_ubo.SetCamera(refl_cam.view, camera.proj, refl_cam.position, in.fog_density);
      refl_ubo.inv_view_proj = glm::inverse(refl_cam.view_proj);
      refl_ubo.SetClipPlane(refl_cam.clip_plane);
      MOSAIC_TRY(reflection_uniforms_.Update(frame, refl_ubo));

      (void)pbr_.AddToGraph(frame, {.scene = in.scene,
                                    .cull_pass = nullptr,
                                    .frame_ubo = reflection_uniforms_.Current(),
                                    .camera_pos = refl_cam.position,
                                    .fovy_rad = camera.fovy_rad,
                                    .layer_mask = in.layer_mask,
                                    .color_target = refl_targets.color,
                                    .depth_target = refl_targets.depth,
                                    .shadow_map = targets.shadow_map,
                                    .ibl = in.ibl,
                                    .subset = ForwardPbrInput::DrawSubset::OpaqueOnly,
                                    .load_existing_depth = false,
                                    .depth_prepass_active = false,
                                    .clear_color = in.clear_color,
                                    .pass_name = "PlanarReflectionPBR"});
      if (run_sky) {
        (void)sky_.AddToGraph(frame, {.color_target = refl_targets.color,
                                      .depth_target = refl_targets.depth,
                                      .frame_ubo = reflection_uniforms_.Current(),
                                      .pass_name = "PlanarReflectionSky",
                                      .after_pass = "PlanarReflectionPBR"});
      }
      targets.planar_reflection = refl_targets.color;
      stats_.planar_reflection_rendered = true;
    }
  }

  const bool prepass = ran_prepass && !msaa;
  (void)pbr_.AddToGraph(frame, {.scene = in.scene,
                                .cull_pass = run_cull ? &cull_ : nullptr,
                                .cull_indirect = indirect,
                                .frame_ubo = uniforms_.Current(),
                                .camera_pos = camera.position,
                                .fovy_rad = camera.fovy_rad,
                                .layer_mask = in.layer_mask,
                                .color_target = targets.color,
                                .depth_target = targets.depth,
                                .msaa_color_target = msaa_color,
                                .msaa_depth_target = msaa_depth,
                                .shadow_map = targets.shadow_map,
                                .light_grid = light_grid,
                                .ambient_occlusion = targets.ambient_occlusion,
                                .ibl = in.ibl,
                                .subset = snapshot ? ForwardPbrInput::DrawSubset::OpaqueOnly
                                                   : ForwardPbrInput::DrawSubset::All,
                                .load_existing_depth = prepass,
                                .depth_prepass_active = prepass,
                                .clear_color = in.clear_color,
                                .out_stats = &stats_.forward});
  targets.last_scene_pass = "ForwardPBR";
  if (run_cull && !need_prepass) {
    builds_hzb =
        hzb_.AddToGraph(frame, {.depth = targets.depth, .after_pass = "ForwardPBR"}).IsValid();
  }

  if (run_sky) {
    (void)sky_.AddToGraph(frame, {.color_target = targets.color,
                                  .depth_target = targets.depth,
                                  .frame_ubo = uniforms_.Current(),
                                  .after_pass = "ForwardPBR"});
    targets.last_scene_pass = "SkyDome";
  }
  if (snapshot) {
    frame.AddPass("SceneSnapshot", rhi::QueueType::Graphics)
        .Read(targets.color, rhi::ImageLayout::TransferSource, rhi::PipelineStage::Transfer,
              rhi::AccessFlags::TransferRead)
        .Read(targets.depth, rhi::ImageLayout::TransferSource, rhi::PipelineStage::Transfer,
              rhi::AccessFlags::TransferRead)
        .Write(targets.color_snapshot, rhi::ImageLayout::TransferDestination,
               rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite)
        .Write(targets.depth_snapshot, rhi::ImageLayout::TransferDestination,
               rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite)
        .After(targets.last_scene_pass)
        .Execute([src_color = targets.color, src_depth = targets.depth,
                  dst_color = targets.color_snapshot,
                  dst_depth = targets.depth_snapshot](gfx::RenderPassCtx &ctx) -> VoidResult {
          const rhi::TextureRegion color_region{.aspect = rhi::ImageAspect::Color,
                                                .width = ctx.width,
                                                .height = ctx.height,
                                                .depth = 1u};
          const rhi::TextureRegion depth_region{.aspect = rhi::ImageAspect::Depth,
                                                .width = ctx.width,
                                                .height = ctx.height,
                                                .depth = 1u};
          MOSAIC_TRY(ctx.encoder.CopyTexture(
              ctx.Texture(src_color), rhi::ImageLayout::TransferSource, ctx.Texture(dst_color),
              rhi::ImageLayout::TransferDestination, color_region, color_region));
          return ctx.encoder.CopyTexture(
              ctx.Texture(src_depth), rhi::ImageLayout::TransferSource, ctx.Texture(dst_depth),
              rhi::ImageLayout::TransferDestination, depth_region, depth_region);
        });
    targets.last_scene_pass = "SceneSnapshot";
    stats_.scene_snapshot_captured = true;

    if (run_decals) {
      (void)decals_.AddToGraph(frame, {.color_target = targets.color,
                                       .depth_snapshot = targets.depth_snapshot,
                                       .frame_ubo = uniforms_.Current(),
                                       .decals = in.decals,
                                       .after_pass = targets.last_scene_pass});
      targets.last_scene_pass = "DecalPass";
      stats_.decals = static_cast<u32>(in.decals.size());
    }
    if (run_water) {
      static constexpr std::array<std::string_view, 8> kWaterPassNames = {
          "WaterSurface",   "WaterSurface_1", "WaterSurface_2", "WaterSurface_3",
          "WaterSurface_4", "WaterSurface_5", "WaterSurface_6", "WaterSurface_7"};
      const size_t water_count = std::min(in.water_surfaces.size(), kWaterPassNames.size());
      for (size_t i = 0u; i < water_count; ++i) {
        const std::string_view pass_name = kWaterPassNames[i];
        (void)water_.AddToGraph(
            frame, {.color_target = targets.color,
                    .depth_target = targets.depth,
                    .color_snapshot = targets.color_snapshot,
                    .depth_snapshot = targets.depth_snapshot,
                    .reflection_color = (i == 0u) ? targets.planar_reflection : gfx::GraphHandle{},
                    .frame_ubo = uniforms_.Current(),
                    .surface = &in.water_surfaces[i],
                    .time_sec = in.time_sec,
                    .pass_name = pass_name,
                    .after_pass = targets.last_scene_pass});
        targets.last_scene_pass = pass_name;
      }
      stats_.water_surfaces = static_cast<u32>(water_count);
    }

    const std::array<gfx::GraphHandle, 2> snapshot_reads{targets.color_snapshot,
                                                         targets.depth_snapshot};
    (void)pbr_.AddToGraph(frame, {.scene = in.scene,
                                  .cull_pass = run_cull ? &cull_ : nullptr,
                                  .cull_indirect = indirect,
                                  .frame_ubo = uniforms_.Current(),
                                  .camera_pos = camera.position,
                                  .fovy_rad = camera.fovy_rad,
                                  .layer_mask = in.layer_mask,
                                  .color_target = targets.color,
                                  .depth_target = targets.depth,
                                  .shadow_map = targets.shadow_map,
                                  .light_grid = light_grid,
                                  .ambient_occlusion = targets.ambient_occlusion,
                                  .ibl = in.ibl,
                                  .subset = ForwardPbrInput::DrawSubset::TransparentOnly,
                                  .load_existing_color = true,
                                  .load_existing_depth = true,
                                  .depth_prepass_active = false,
                                  .extra_reads = snapshot_reads,
                                  .after_pass = targets.last_scene_pass,
                                  .clear_color = in.clear_color,
                                  .out_stats = &stats_.forward_transparent,
                                  .pass_name = "ForwardPBRTransparent"});
    targets.last_scene_pass = "ForwardPBRTransparent";
  }
  if (run_particles) {
    (void)particles_3d_.AddToGraph(frame, {.color_target = targets.color,
                                           .depth_snapshot = targets.depth_snapshot,
                                           .depth_target = targets.depth,
                                           .frame_ubo = uniforms_.Current(),
                                           .blend_mode = in.particles_3d_blend,
                                           .particles = in.particles_3d,
                                           .after_pass = targets.last_scene_pass});
    targets.last_scene_pass = "Particle3DPass";
    stats_.particles_3d = static_cast<u32>(in.particles_3d.size());
  }
  if (run_outlines) {
    (void)outlines_.AddToGraph(frame, {.scene = in.scene,
                                       .color_target = targets.color,
                                       .depth_target = targets.depth,
                                       .frame_ubo = uniforms_.Current(),
                                       .objects = in.outline_targets,
                                       .after_pass = targets.last_scene_pass});
    targets.last_scene_pass = "OutlinePass";
    stats_.outline_targets = static_cast<u32>(in.outline_targets.size());
  }
  if (debug_.IsValid() && debug_.LineCount() > 0u) {
    (void)debug_.AddToGraph(frame, {.color_target = targets.color,
                                    .depth_target = targets.depth,
                                    .view_proj = taa ? (jittered_proj * camera.view) : view_proj,
                                    .after_pass = targets.last_scene_pass});
    targets.last_scene_pass = "DebugDraw";
  }
  if (in.before_post) {
    in.before_post(frame, targets);
  }

  std::string_view hud_after = targets.last_scene_pass;
  if (hdr) {
    HdrPostProcessSettings post = in.post;
    post.exposure = in.exposure;
    post.taa_enabled = taa;
    post.taa_reset_history = !has_history_;
    post.taa_jitter_current = jitter;
    post.taa_reproj_matrix = has_history_ ? (last_view_proj * inv_view_proj) : glm::mat4{1.0f};
    post.fxaa_enabled = fxaa;
    (void)post_.AddToGraph(frame, {.hdr_color = targets.color,
                                   .destination = targets.output,
                                   .depth = targets.depth,
                                   .velocity = targets.velocity,
                                   .settings = post});
    hud_after = "HdrPostProcess";
  }
  if (in.before_hud) {
    in.before_hud(frame, targets);
  }
  if (in.hud && hud_.IsValid()) {
    (void)hud_.AddToGraph(frame, {.target = targets.output, .after_pass = hud_after});
  }

  frame.OnSubmitted(
      [this, view_proj, origin = camera.world_origin, taa, builds_hzb](rhi::TimelinePoint) {
        prev_view_proj_ = view_proj;
        prev_origin_ = origin;
        has_history_ = true;
        hzb_built_ = builds_hzb;
        if (taa) {
          ++jitter_index_;
        }
      });
  return targets.output;
}

} /* namespace mosaic::gfx_3d */
