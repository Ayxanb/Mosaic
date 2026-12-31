#include "scene_view/scene_view.hpp"

#include <utility>

#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx/shader_hot_reload.hpp>
#include <mosaic/gfx/staging_uploader.hpp>

namespace mosaic::editor {

namespace {

// forward_pbr.slang's vertex stage and the draw constants it reads are reused, so that the pass
// draws the scene with another fragment shader.
constexpr std::string_view kForwardVertex = "assets/shaders/forward_pbr.vertex";
constexpr std::string_view kSurfaceFragment = "shaders/scene_view_surface.fragment";

[[nodiscard]] Result<rhi::PipelineHandle> CreateSurface(rhi::RhiDevice &device,
                                                        rhi::ShaderHandle vertex,
                                                        rhi::ShaderHandle fragment,
                                                        bool wireframe) {
  const std::array<rhi::Format, 1> colors{gfx_3d::HdrPostProcessPass::kHdrFormat};
  const std::array<rhi::SpecializationEntry, 1> constants{
      rhi::SpecializationEntry{.constant_id = 0u, .value = wireframe ? 1u : 0u}};

  rhi::GraphicsPipelineDesc desc{};
  desc.vertex = vertex;
  desc.fragment = fragment;
  desc.vertex_entry = "vertexMain";
  desc.fragment_entry = "fragmentMain";
  desc.fragment_specialization = constants;
  desc.color_formats = colors;
  desc.depth_format = rhi::Format::D32_FLOAT;
  desc.rasterizer.cull_mode = rhi::CullMode::NONE;
  desc.rasterizer.fill_mode = wireframe ? rhi::FillMode::WIREFRAME : rhi::FillMode::SOLID;
  desc.depth_stencil.depth_enable = true;
  desc.depth_stencil.depth_write_mask = true;
  desc.depth_stencil.depth_func = rhi::ComparisonFunc::GREATER_EQUAL;
  desc.debug_name = wireframe ? "SceneViewWireframe" : "SceneViewUnlit";
  return device.CreateGraphicsPipeline(desc);
}

} // namespace

std::string_view ShadingModeName(ShadingMode mode) noexcept {
  switch (mode) {
  case ShadingMode::Lit:
    return "Lit";
  case ShadingMode::Unlit:
    return "Unlit";
  case ShadingMode::AmbientOcclusion:
    return "Ambient occlusion";
  case ShadingMode::Wireframe:
    return "Wireframe";
  }
  return "";
}

Result<std::unique_ptr<SceneViewShared>> SceneViewShared::Create(rhi::RhiDevice &device,
                                                                 const Assets &assets,
                                                                 gfx::ShaderHotReloader &reloader) {
  std::unique_ptr<SceneViewShared> shared(new SceneViewShared(device, assets));
  MOSAIC_TRY(shared->Init(reloader));
  return shared;
}

VoidResult SceneViewShared::Init(gfx::ShaderHotReloader &reloader) {
  MOSAIC_TRY_ASSIGN(gfx::StagingUploader uploader, gfx::StagingUploader::Create(device_));
  MOSAIC_TRY_ASSIGN(rhi::CommandEncoder encoder, device_.BeginCommands(rhi::QueueType::Graphics));
  MOSAIC_TRY_ASSIGN(sky_, gfx::GenerateProceduralSkyIbl(device_, uploader, encoder));
  MOSAIC_TRY_ASSIGN(const rhi::TimelinePoint uploaded,
                    uploader.Submit(device_, std::move(encoder)));
  if (const Result<bool> waited = device_.Wait(uploaded); !waited) {
    return std::unexpected(waited.error());
  }

  MOSAIC_TRY_ASSIGN(const rhi::ShaderHandle vertex,
                    gfx::LoadShaderModule(device_, &assets_, kForwardVertex,
                                          rhi::ShaderStage::Vertex,
                                          sizeof(gfx_3d::ForwardDrawPush)));
  const Result<rhi::ShaderHandle> fragment =
      gfx::LoadShaderModule(device_, &assets_, kSurfaceFragment, rhi::ShaderStage::Fragment,
                            sizeof(gfx_3d::ForwardDrawPush));
  if (!fragment) {
    (void)device_.Destroy(vertex);
    return std::unexpected(fragment.error());
  }
  const Result<rhi::PipelineHandle> unlit = CreateSurface(device_, vertex, *fragment, false);
  // Fails only where the device cannot rasterize lines; Supports() then says so.
  const Result<rhi::PipelineHandle> wireframe = CreateSurface(device_, vertex, *fragment, true);
  (void)device_.Destroy(vertex);
  (void)device_.Destroy(*fragment);
  if (wireframe) {
    wireframe_ = *wireframe;
  }
  if (!unlit) {
    return std::unexpected(unlit.error());
  }
  unlit_ = *unlit;

  MOSAIC_TRY_ASSIGN(occlusion_, gfx::ShaderPipeline::CreateFullscreen(
                                    device_, assets_,
                                    {.vertex_shader = "shaders/scene_view_occlusion.vertex",
                                     .fragment_shader = "shaders/scene_view_occlusion.fragment",
                                     .color_format = rhi::Format::R8G8B8A8_UNORM,
                                     .debug_name = "SceneViewOcclusion",
                                     .block_sizes = {.push_constants = sizeof(u32)}}));
  occlusion_.AttachHotReload(reloader, device_);
  return {};
}

SceneViewShared::~SceneViewShared() {
  occlusion_.Destroy(device_);
  if (unlit_) {
    (void)device_.Destroy(unlit_);
  }
  if (wireframe_) {
    (void)device_.Destroy(wireframe_);
  }
  gfx::DestroyProceduralIbl(device_, sky_);
}

bool SceneViewShared::Supports(ShadingMode mode) const noexcept {
  return mode != ShadingMode::Wireframe || static_cast<bool>(wireframe_);
}

gfx::GraphHandle SceneView::Picture(gfx::FrameBuilder &frame, u32 width, u32 height) const {
  return frame.Target(prefix_ + "Picture", rhi::Format::R8G8B8A8_UNORM, width, height);
}

VoidResult SceneView::AddToGraph(gfx::FrameBuilder &frame, gfx::GraphHandle picture,
                                 const SceneViewInput &input) {
  const ShadingMode mode = shared_->Supports(input.shading) ? input.shading : ShadingMode::Lit;
  const bool surfaces = mode == ShadingMode::Unlit || mode == ShadingMode::Wireframe;
  const RenderSettings render =
      input.settings != nullptr ? input.settings->render : RenderSettings{};
  const EnvironmentSettings environment =
      input.settings != nullptr && !surfaces ? input.settings->environment : EnvironmentSettings{};
  // The shadow atlas is made with the pipeline, so another size takes another one.
  if (pipeline_.IsValid() && (pipeline_.Config().shadows != render.shadows ||
                              pipeline_.Config().csm_resolution != render.shadow_resolution)) {
    pipeline_.Destroy();
  }
  if (!pipeline_.IsValid()) {
    MOSAIC_TRY_ASSIGN(pipeline_,
                      gfx_3d::Forward3DPipeline::Create(shared_->device_, shared_->assets_,
                                                        {.shadows = render.shadows,
                                                         .debug_draw = false,
                                                         .hud = false,
                                                         .csm_resolution = render.shadow_resolution,
                                                         .aa_mode = render.anti_aliasing}));
  }
  idle_seconds_ = 0.0f;

  gfx_3d::Forward3DFrameInput in{};
  in.scene = input.scene;
  in.camera = input.camera;
  in.sun = input.sun;
  in.lights = input.lights;
  in.ibl = input.ibl && !surfaces ? *input.ibl : gfx_3d::IblInput::From(shared_->sky_);
  in.sky = input.sky && mode != ShadingMode::Wireframe;
  in.clear_color = {input.background.r, input.background.g, input.background.b, 1.0f};
  in.output = picture;
  in.target_prefix = prefix_;
  in.post.vignette_strength = 0.0f;
  in.shadows = input.shadows && render.shadows;
  in.shadow_distance = render.shadow_distance;
  // The occlusion mode shows what the pass produces, also while lit scenes go without it.
  in.ssao = render.ambient_occlusion || mode == ShadingMode::AmbientOcclusion;
  in.ssao_settings.radius = render.occlusion_radius;
  in.ssao_strength = render.occlusion_strength;
  in.post.bloom_enabled = render.bloom;
  in.post.bloom_intensity = render.bloom_intensity;
  in.post.bloom_threshold = render.bloom_threshold;
  // The shaders of the surface modes are built for one sample.
  in.aa_mode = surfaces ? gfx_3d::AntiAliasingMode::Fxaa : render.anti_aliasing;
  in.exposure = environment.exposure;
  in.edit_uniforms = [&environment](gfx_3d::FrameUniforms &uniforms) {
    // The fourth components hold ambient and fog values.
    uniforms.sky_zenith = {environment.zenith, uniforms.sky_zenith.w};
    uniforms.sky_horizon = {environment.horizon, uniforms.sky_horizon.w};
    uniforms.ground_col = {environment.ground, uniforms.ground_col.w};
  };

  rhi::PipelineHandle surface{};
  if (mode == ShadingMode::Unlit) {
    surface = shared_->unlit_;
  } else if (mode == ShadingMode::Wireframe) {
    surface = shared_->wireframe_;
  }
  // The override draws on the CPU path: no pre-pass, so no occlusion either.
  if (surface) {
    in.shadows = false;
    in.clustered_lights = false;
    in.gpu_culling = false;
    in.ssao = false;
    in.post.bloom_enabled = false;
  }
  if (auto *pbr = pipeline_.Pbr()) {
    pbr->SetCustomPipeline(surface);
  }

  if (mode == ShadingMode::AmbientOcclusion || input.overlay) {
    in.before_hud = [this, mode, &input](gfx::FrameBuilder &graph,
                                         const gfx_3d::Forward3DTargets &targets) {
      if (mode == ShadingMode::AmbientOcclusion) {
        AddOcclusion(graph, targets);
      }
      if (input.overlay) {
        input.overlay(graph, targets);
      }
    };
  }
  MOSAIC_TRY(pipeline_.AddToGraph(frame, in));
  return {};
}

void SceneView::AddOcclusion(gfx::FrameBuilder &frame,
                             const gfx_3d::Forward3DTargets &targets) const {
  const gfx::GraphHandle source = targets.ambient_occlusion;
  if (!source.IsValid()) {
    return;
  }
  const std::string pass_name = prefix_ + "SceneViewOcclusion";
  frame.AddPass(pass_name)
      .Read(source)
      .Write(targets.output, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .Execute([pipeline = shared_->occlusion_.Handle(), source, output = targets.output,
                pass_name](gfx::RenderPassCtx &ctx) -> VoidResult {
        const std::array<rhi::RenderingAttachment, 1> colors{rhi::RenderingAttachment{
            .texture = ctx.Texture(output), .load = rhi::LoadOp::DONT_CARE}};
        if (ctx.gpu_profiler_enabled) {
          MOSAIC_TRY(ctx.encoder.BeginTimestamp(pass_name));
        }
        MOSAIC_TRY_ASSIGN(
            rhi::RenderScope scope,
            rhi::RenderScope::Begin(ctx.encoder,
                                    {.width = ctx.width, .height = ctx.height, .colors = colors}));
        MOSAIC_TRY(ctx.encoder.SetViewport(
            {.w = static_cast<f32>(ctx.width), .h = static_cast<f32>(ctx.height)}));
        MOSAIC_TRY(ctx.encoder.SetScissor({0, 0, ctx.width, ctx.height}));
        MOSAIC_TRY(ctx.encoder.BindPipeline(pipeline));
        MOSAIC_TRY(gfx::PushConstants(ctx.encoder, ctx.BindlessSlot(source)));
        MOSAIC_TRY(ctx.encoder.Draw(3u));
        MOSAIC_TRY(scope.End());
        return ctx.gpu_profiler_enabled ? ctx.encoder.EndTimestamp() : VoidResult{};
      });
}

void SceneView::Age(f32 delta_seconds) noexcept {
  if (!pipeline_.IsValid()) {
    return;
  }
  idle_seconds_ += delta_seconds;
  if (idle_seconds_ > kKeepSeconds) {
    pipeline_.Destroy();
  }
}

} // namespace mosaic::editor
