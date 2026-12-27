#include "modules/editor_viewport/overlay_passes.hpp"

#include <algorithm>
#include <array>
#include <cmath>

#include <glm/matrix.hpp>
#include <glm/packing.hpp>

#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx/shader_hot_reload.hpp>

namespace mosaic::editor {

namespace {

constexpr f32 kHiddenOpacity = 0.4f;

struct GroundPush {
  glm::vec4 eye;
  glm::vec4 right;
  glm::vec4 up;
  glm::vec4 forward;
  glm::vec4 line;
  glm::vec4 x_axis;
  glm::vec4 z_axis;
  u32 depth;
  u32 background_top;
  u32 background_bottom;
  u32 padding;
};

struct MaskPush {
  glm::mat4 model_view_projection;
  u32 depth;
  u32 padding[3];
};

struct OutlinePush {
  glm::vec4 color;
  f32 width;
  f32 hidden_opacity;
  u32 mask;
  u32 padding;
};

[[nodiscard]] Result<rhi::PipelineHandle> CreateMask(rhi::RhiDevice &device, const Assets &assets) {
  MOSAIC_TRY_ASSIGN(const rhi::ShaderHandle vertex,
                    gfx::LoadShaderModule(device, &assets,
                                          "shaders/viewport_selection_mask.vertex.spv",
                                          rhi::ShaderStage::Vertex, sizeof(MaskPush)));
  const Result<rhi::ShaderHandle> fragment =
      gfx::LoadShaderModule(device, &assets, "shaders/viewport_selection_mask.fragment.spv",
                            rhi::ShaderStage::Fragment, sizeof(MaskPush));
  if (!fragment) {
    (void)device.Destroy(vertex);
    return std::unexpected(fragment.error());
  }

  rhi::InputLayout layout{};
  layout.stride = sizeof(assets::MeshVertex);
  layout.elements = {
      {.semantic_name = "POSITION", .aligned_offset = 0u, .format = rhi::Format::R32G32B32_FLOAT}};
  const std::array<rhi::Format, 1> colors{rhi::Format::R8G8_UNORM};
  const std::array<u32, 1> strides{sizeof(assets::MeshVertex)};

  rhi::GraphicsPipelineDesc desc{};
  desc.vertex = vertex;
  desc.fragment = *fragment;
  desc.vertex_entry = "vertexMain";
  desc.fragment_entry = "fragmentMain";
  desc.color_formats = colors;
  desc.input_layout = layout;
  desc.vertex_binding_strides = strides;
  desc.rasterizer.cull_mode = rhi::CullMode::NONE;
  // The largest value wins, so that a visible part of a mesh is not lost under a hidden one.
  rhi::BlendState::RenderTargetBlend &blend = desc.blend.render_target[0];
  blend.blend_enable = true;
  blend.src_blend = rhi::BlendFactor::ONE;
  blend.dst_blend = rhi::BlendFactor::ONE;
  blend.blend_op = rhi::BlendOp::MAX;
  blend.src_blend_alpha = rhi::BlendFactor::ONE;
  blend.dst_blend_alpha = rhi::BlendFactor::ONE;
  blend.blend_op_alpha = rhi::BlendOp::MAX;
  desc.debug_name = "ViewportSelectionMask";
  const Result<rhi::PipelineHandle> pipeline = device.CreateGraphicsPipeline(desc);
  (void)device.Destroy(vertex);
  (void)device.Destroy(*fragment);
  return pipeline;
}

[[nodiscard]] Result<gfx::ShaderPipeline>
CreateOverlay(rhi::RhiDevice &device, const Assets &assets, std::string_view name, u32 push_bytes) {
  return gfx::ShaderPipeline::CreateFullscreen(
      device, assets,
      {.vertex_spv = std::string("shaders/").append(name).append(".vertex.spv"),
       .fragment_spv = std::string("shaders/").append(name).append(".fragment.spv"),
       .color_format = rhi::Format::R8G8B8A8_UNORM,
       .blend_mode = gfx::FullscreenBlendMode::AlphaBlend,
       .debug_name = std::string(name),
       .block_sizes = {.push_constants = push_bytes}});
}

[[nodiscard]] VoidResult Prepare(gfx::RenderPassCtx &ctx, const rhi::RenderingAttachment &color,
                                 rhi::PipelineHandle pipeline, const rhi::Scissor &scissor,
                                 rhi::RenderScope &scope) {
  const std::array<rhi::RenderingAttachment, 1> colors{color};
  MOSAIC_TRY_ASSIGN(
      scope, rhi::RenderScope::Begin(ctx.encoder,
                                     {.width = ctx.width, .height = ctx.height, .colors = colors}));
  MOSAIC_TRY(ctx.encoder.SetViewport(
      {.w = static_cast<f32>(ctx.width), .h = static_cast<f32>(ctx.height)}));
  MOSAIC_TRY(ctx.encoder.SetScissor(scissor));
  return ctx.encoder.BindPipeline(pipeline);
}

// The frame's profiler times the passes that ask for it. `label` must be a literal.
[[nodiscard]] VoidResult BeginTiming(gfx::RenderPassCtx &ctx, std::string_view label) {
  return ctx.gpu_profiler_enabled ? ctx.encoder.BeginTimestamp(label) : VoidResult{};
}

[[nodiscard]] VoidResult End(gfx::RenderPassCtx &ctx, rhi::RenderScope &scope) {
  MOSAIC_TRY(scope.End());
  return ctx.gpu_profiler_enabled ? ctx.encoder.EndTimestamp() : VoidResult{};
}

/// The pixels the meshes can cover, grown by `margin`; all of the picture when a mesh reaches
/// behind the camera.
[[nodiscard]] rhi::Scissor Bounds(const gfx_3d::GpuScene &scene,
                                  std::span<const SelectedMesh> meshes, const glm::mat4 &view_proj,
                                  u32 width, u32 height, f32 margin) {
  const rhi::Scissor all{0, 0, width, height};
  glm::vec2 lo(static_cast<f32>(width), static_cast<f32>(height));
  glm::vec2 hi(0.0f);
  for (const SelectedMesh &selected : meshes) {
    const gfx_3d::GpuMesh *mesh = scene.GetMesh(selected.mesh);
    if (mesh == nullptr) {
      continue;
    }
    for (int corner = 0; corner < 8; ++corner) {
      const glm::vec3 local((corner & 1) != 0 ? mesh->aabb_max.x : mesh->aabb_min.x,
                            (corner & 2) != 0 ? mesh->aabb_max.y : mesh->aabb_min.y,
                            (corner & 4) != 0 ? mesh->aabb_max.z : mesh->aabb_min.z);
      const glm::vec4 clip = view_proj * selected.model * glm::vec4(local, 1.0f);
      if (clip.w <= 0.01f) {
        return all;
      }
      const glm::vec2 pixel((0.5f + 0.5f * clip.x / clip.w) * static_cast<f32>(width),
                            (0.5f - 0.5f * clip.y / clip.w) * static_cast<f32>(height));
      lo = glm::min(lo, pixel);
      hi = glm::max(hi, pixel);
    }
  }
  const auto clamped = [](f32 value, u32 limit) {
    return static_cast<u32>(std::clamp(value, 0.0f, static_cast<f32>(limit)));
  };
  const u32 left = clamped(std::floor(lo.x - margin), width);
  const u32 top = clamped(std::floor(lo.y - margin), height);
  return {static_cast<i32>(left), static_cast<i32>(top),
          std::max(clamped(std::ceil(hi.x + margin), width), left),
          std::max(clamped(std::ceil(hi.y + margin), height), top)};
}

} // namespace

Result<std::unique_ptr<OverlayPasses>> OverlayPasses::Create(rhi::RhiDevice &device,
                                                             const Assets &assets,
                                                             gfx::ShaderHotReloader &reloader) {
  std::unique_ptr<OverlayPasses> passes(new OverlayPasses(device));
  MOSAIC_TRY_ASSIGN(passes->ground_,
                    CreateOverlay(device, assets, "viewport_ground", sizeof(GroundPush)));
  MOSAIC_TRY_ASSIGN(passes->outline_,
                    CreateOverlay(device, assets, "selection_outline", sizeof(OutlinePush)));
  MOSAIC_TRY_ASSIGN(passes->mask_, CreateMask(device, assets));
  passes->ground_.AttachHotReload(reloader, device);
  passes->outline_.AttachHotReload(reloader, device);
  return passes;
}

OverlayPasses::~OverlayPasses() {
  ground_.Destroy(device_);
  outline_.Destroy(device_);
  if (mask_) {
    (void)device_.Destroy(mask_);
  }
}

void OverlayPasses::AddGround(gfx::FrameBuilder &frame, const gfx_3d::Forward3DTargets &targets,
                              const gfx_3d::RenderCameraDesc &camera,
                              const std::optional<GridStyle> &grid,
                              const std::optional<BackgroundStyle> &background) const {
  if (!grid && !background) {
    return;
  }
  // The rows of the view matrix are the camera's axes.
  const glm::mat4 rows = glm::transpose(camera.view);
  const glm::vec3 right(rows[0]);
  const glm::vec3 up(rows[1]);
  const glm::vec3 forward = -glm::vec3(rows[2]);
  GroundPush push{};
  push.eye = glm::vec4(camera.position, camera.near_z);
  push.right = glm::vec4(right / camera.proj[0][0], camera.far_z);
  push.up = glm::vec4(up / camera.proj[1][1], std::max(40.0f, 14.0f * std::abs(camera.position.y)));
  push.forward = glm::vec4(forward, 0.0f);
  // All transparent without a grid.
  const GridStyle lines = grid.value_or(GridStyle{});
  push.line = lines.line;
  push.x_axis = lines.x_axis;
  push.z_axis = lines.z_axis;
  if (background) {
    push.background_top = glm::packUnorm4x8(glm::vec4(background->top, 1.0f));
    push.background_bottom = glm::packUnorm4x8(glm::vec4(background->bottom, 1.0f));
  }

  frame.AddPass("ViewportGround")
      .Read(targets.depth)
      .Write(targets.output, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .Execute([pipeline = ground_.Handle(), push, depth = targets.depth,
                output = targets.output](gfx::RenderPassCtx &ctx) mutable -> VoidResult {
        rhi::RenderScope scope;
        MOSAIC_TRY(BeginTiming(ctx, "ViewportGround"));
        MOSAIC_TRY(Prepare(ctx, {.texture = ctx.Texture(output)}, pipeline,
                           {0, 0, ctx.width, ctx.height}, scope));
        push.depth = ctx.BindlessSlot(depth);
        MOSAIC_TRY(gfx::PushConstants(ctx.encoder, push));
        MOSAIC_TRY(ctx.encoder.Draw(3u));
        return End(ctx, scope);
      });
}

void OverlayPasses::AddOutline(gfx::FrameBuilder &frame, const gfx_3d::Forward3DTargets &targets,
                               const gfx_3d::GpuScene &scene,
                               const gfx_3d::RenderCameraDesc &camera,
                               std::span<const SelectedMesh> meshes,
                               const OutlineStyle &style) const {
  if (meshes.empty()) {
    return;
  }
  const glm::mat4 view_proj = camera.proj * camera.view;
  const gfx::GraphHandle mask = frame.Target("SelectionMask", rhi::Format::R8G8_UNORM);
  frame.AddPass("SelectionMask")
      .Read(targets.depth)
      .Write(mask, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .Execute([pipeline = mask_, &scene, view_proj,
                drawn = std::vector<SelectedMesh>(meshes.begin(), meshes.end()),
                depth = targets.depth, mask](gfx::RenderPassCtx &ctx) -> VoidResult {
        rhi::RenderScope scope;
        MOSAIC_TRY(BeginTiming(ctx, "SelectionMask"));
        MOSAIC_TRY(Prepare(ctx, {.texture = ctx.Texture(mask), .load = rhi::LoadOp::CLEAR},
                           pipeline, {0, 0, ctx.width, ctx.height}, scope));
        const u32 depth_slot = ctx.BindlessSlot(depth);
        for (const SelectedMesh &selected : drawn) {
          const gfx_3d::GpuMesh *mesh = scene.GetMesh(selected.mesh);
          if (mesh == nullptr) {
            continue;
          }
          MOSAIC_TRY(ctx.encoder.BindVertexBuffer(0u, mesh->vertex_buffer));
          MOSAIC_TRY(ctx.encoder.BindIndexBuffer(mesh->index_buffer, rhi::IndexFormat::UINT32));
          MOSAIC_TRY(gfx::PushConstants(ctx.encoder,
                                        MaskPush{view_proj * selected.model, depth_slot, {}}));
          MOSAIC_TRY(ctx.encoder.DrawIndexed(mesh->index_count, 1u, mesh->first_index,
                                             mesh->vertex_offset));
        }
        return End(ctx, scope);
      });

  const rhi::Scissor bounds =
      Bounds(scene, meshes, view_proj, frame.Width(), frame.Height(), style.width + 2.0f);
  frame.AddPass("SelectionOutline")
      .Read(mask)
      .Write(targets.output, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .Execute([pipeline = outline_.Handle(), style, bounds, mask,
                output = targets.output](gfx::RenderPassCtx &ctx) -> VoidResult {
        rhi::RenderScope scope;
        MOSAIC_TRY(BeginTiming(ctx, "SelectionOutline"));
        MOSAIC_TRY(Prepare(ctx, {.texture = ctx.Texture(output)}, pipeline, bounds, scope));
        MOSAIC_TRY(
            gfx::PushConstants(ctx.encoder, OutlinePush{style.color, style.width, kHiddenOpacity,
                                                        ctx.BindlessSlot(mask), 0u}));
        MOSAIC_TRY(ctx.encoder.Draw(3u));
        return End(ctx, scope);
      });
}

} // namespace mosaic::editor
