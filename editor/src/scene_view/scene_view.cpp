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
constexpr std::string_view kForwardVertex = "assets/shaders/forward_pbr.vertex.spv";
constexpr std::string_view kSurfaceFragment = "shaders/scene_view_surface.fragment.spv";

[[nodiscard]] Result<rhi::PipelineHandle> CreateSurface(rhi::RhiDevice &device,
                                                        rhi::ShaderHandle vertex,
                                                        rhi::ShaderHandle fragment,
                                                        bool wireframe) {
  rhi::InputLayout layout{};
  layout.stride = sizeof(assets::MeshVertex);
  layout.elements = {
      {.semantic_name = "POSITION", .aligned_offset = 0u, .format = rhi::Format::R32G32B32_FLOAT},
      {.semantic_name = "NORMAL", .aligned_offset = 12u, .format = rhi::Format::R32G32B32_FLOAT},
      {.semantic_name = "TEXCOORD0", .aligned_offset = 24u, .format = rhi::Format::R32G32_FLOAT},
      {.semantic_name = "TANGENT",
       .aligned_offset = 32u,
       .format = rhi::Format::R32G32B32A32_FLOAT},
  };
  const std::array<rhi::Format, 1> colors{gfx_3d::HdrPostProcessPass::kHdrFormat};
  const std::array<u32, 1> strides{sizeof(assets::MeshVertex)};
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
  desc.input_layout = layout;
  desc.vertex_binding_strides = strides;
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
                                    {.vertex_spv = "shaders/scene_view_occlusion.vertex.spv",
                                     .fragment_spv = "shaders/scene_view_occlusion.fragment.spv",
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
  if (!pipeline_.IsValid()) {
    // FXAA rather than TAA: no history to smear while things are dragged, and a depth that does
    // not move under the overlays.
    MOSAIC_TRY_ASSIGN(
        pipeline_,
        gfx_3d::Forward3DPipeline::Create(
            shared_->device_, shared_->assets_,
            {.debug_draw = false, .hud = false, .aa_mode = gfx_3d::AntiAliasingMode::Fxaa}));
  }
  idle_seconds_ = 0.0f;

  const ShadingMode mode = shared_->Supports(input.shading) ? input.shading : ShadingMode::Lit;
  gfx_3d::Forward3DFrameInput in{};
  in.scene = input.scene;
  in.camera = input.camera;
  in.sun = input.sun;
  in.lights = input.lights;
  in.ibl = gfx_3d::IblInput::From(shared_->sky_);
  in.sky = input.sky && mode != ShadingMode::Wireframe;
  in.clear_color = {input.background.r, input.background.g, input.background.b, 1.0f};
  in.output = picture;
  in.target_prefix = prefix_;
  in.post.vignette_strength = 0.0f;
  in.shadows = input.shadows;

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
