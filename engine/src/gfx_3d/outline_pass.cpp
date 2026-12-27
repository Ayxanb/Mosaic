#include <mosaic/gfx_3d/outline_pass.hpp>

#include <algorithm>
#include <array>
#include <utility>

#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>

namespace mosaic::gfx_3d {

namespace {

struct alignas(16) OutlinePush {
  glm::mat4 model{1.0f};
  glm::vec4 color{1.0f};
  f32 thickness = 0.03f;
  u32 frame_ubo_slot = 0u;
  u32 vertex_buffer_slot = 0u;
  u32 reserved = 0u;
};
static_assert(sizeof(OutlinePush) == 96u,
              "OutlinePush must match 96-byte outline.slang push layout.");

} // namespace

OutlinePass::OutlinePass(OutlinePass &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)), vs_(std::move(other.vs_)),
      fs_(std::move(other.fs_)), pipeline_(std::move(other.pipeline_)),
      color_format_(std::exchange(other.color_format_, rhi::Format::UNKNOWN)),
      depth_format_(std::exchange(other.depth_format_, rhi::Format::UNKNOWN)),
      scratch_(std::move(other.scratch_)) {}

OutlinePass &OutlinePass::operator=(OutlinePass &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    vs_ = std::move(other.vs_);
    fs_ = std::move(other.fs_);
    pipeline_ = std::move(other.pipeline_);
    color_format_ = std::exchange(other.color_format_, rhi::Format::UNKNOWN);
    depth_format_ = std::exchange(other.depth_format_, rhi::Format::UNKNOWN);
    scratch_ = std::move(other.scratch_);
  }
  return *this;
}

OutlinePass::~OutlinePass() noexcept { Destroy(); }

Result<OutlinePass> OutlinePass::Create(rhi::RhiDevice &device, const Assets &assets,
                                        rhi::Format color_format, rhi::Format depth_format) {
  OutlinePass pass;
  if (auto r = pass.Init(device, assets, color_format, depth_format); !r) {
    return std::unexpected(r.error());
  }
  return pass;
}

VoidResult OutlinePass::Init(rhi::RhiDevice &device, const Assets &assets, rhi::Format color_format,
                             rhi::Format depth_format) {
  device_ = &device;

  auto vs_res = gfx::LoadShaderModule(device, assets, "assets/shaders/outline.vertex.spv",
                                      rhi::ShaderStage::Vertex, sizeof(OutlinePush));
  if (!vs_res) {
    Release(device);
    return std::unexpected(vs_res.error());
  }
  vs_ = *vs_res;

  auto fs_res = gfx::LoadShaderModule(device, assets, "assets/shaders/outline.fragment.spv",
                                      rhi::ShaderStage::Fragment, sizeof(OutlinePush));
  if (!fs_res) {
    Release(device);
    return std::unexpected(fs_res.error());
  }
  fs_ = *fs_res;

  color_format_ = color_format;
  depth_format_ = depth_format;
  return {};
}

VoidResult OutlinePass::EnsurePipeline(rhi::RhiDevice &device, rhi::Format color_format,
                                       rhi::Format depth_format) {
  if (!vs_ || !fs_) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "OutlinePass::EnsurePipeline: shaders are not initialized",
    });
  }
  if (color_format == rhi::Format::UNKNOWN) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "OutlinePass::EnsurePipeline: color_format must be valid",
    });
  }
  if (pipeline_ && color_format_ == color_format && depth_format_ == depth_format) {
    return {};
  }

  const std::array<rhi::Format, 1> color_formats = {color_format};
  rhi::GraphicsPipelineDesc pdesc{};
  pdesc.vertex = vs_.Get();
  pdesc.fragment = fs_.Get();
  pdesc.vertex_entry = "vertexMain";
  pdesc.fragment_entry = "fragmentMain";
  pdesc.color_formats = color_formats;
  pdesc.depth_format = depth_format;
  pdesc.samples = 1u;
  // Inverted-hull extrusion culls front faces so only the extruded silhouette backfaces appear.
  pdesc.rasterizer.cull_mode = rhi::CullMode::FRONT;
  pdesc.front_face = rhi::FrontFace::CounterClockwise;
  pdesc.depth_stencil.depth_enable = (depth_format != rhi::Format::UNKNOWN);
  pdesc.depth_stencil.depth_write_mask = false;
  pdesc.depth_stencil.depth_func = kDepthCompareEqualOk;
  auto &rt = pdesc.blend.render_target[0];
  rt.blend_enable = true;
  rt.src_blend = rhi::BlendFactor::SRC_ALPHA;
  rt.dst_blend = rhi::BlendFactor::INV_SRC_ALPHA;
  rt.blend_op = rhi::BlendOp::ADD;
  rt.src_blend_alpha = rhi::BlendFactor::ONE;
  rt.dst_blend_alpha = rhi::BlendFactor::INV_SRC_ALPHA;
  rt.blend_op_alpha = rhi::BlendOp::ADD;
  rt.render_target_write_mask = 0xFu;
  pdesc.debug_name = "OutlinePass";

  auto pipe_res = device.CreateGraphicsPipeline(pdesc);
  if (!pipe_res) {
    return std::unexpected(pipe_res.error());
  }
  pipeline_.Destroy(device);
  pipeline_ = *pipe_res;
  color_format_ = color_format;
  depth_format_ = depth_format;
  return {};
}

gfx::GraphHandle OutlinePass::AddToGraph(gfx::FrameBuilder &frame, const OutlineInput &input) {
  if (frame.IsSkipped() || !IsValid() || input.scene == nullptr || input.objects.empty() ||
      !input.color_target.IsValid() || !input.depth_target.IsValid()) {
    return input.color_target;
  }

  scratch_.assign(input.objects.begin(), input.objects.end());
  const GpuScene *scene = input.scene;
  const gfx::GraphHandle color_target = input.color_target;
  const gfx::GraphHandle depth_target = input.depth_target;

  gfx::PassBuilder pass = frame.AddPass(input.pass_name, rhi::QueueType::Graphics);
  if (!input.after_pass.empty()) {
    pass.After(input.after_pass);
  }
  pass.Read(depth_target, rhi::ImageLayout::DepthStencilAttachment,
            rhi::PipelineStage::DepthStencil)
      .Write(color_target, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .Execute([this, scene, color_target, depth_target, frame_ubo_slot = input.frame_ubo.slot,
                frame_ubo_handle = input.frame_ubo.handle](gfx::RenderPassCtx &ctx) -> VoidResult {
        const rhi::Format col_fmt = ctx.TextureFormat(color_target);
        const rhi::Format dep_fmt = ctx.TextureFormat(depth_target);
        if (auto r = EnsurePipeline(ctx.device,
                                    col_fmt != rhi::Format::UNKNOWN ? col_fmt : color_format_,
                                    dep_fmt != rhi::Format::UNKNOWN ? dep_fmt : depth_format_);
            !r) {
          return r;
        }

        const rhi::RenderingAttachment col_att{
            .texture = ctx.Texture(color_target),
            .layout = rhi::ImageLayout::ColorAttachment,
            .load = rhi::LoadOp::LOAD,
            .store = rhi::StoreOp::STORE,
        };
        const rhi::RenderingAttachment dep_att{
            .texture = ctx.Texture(depth_target),
            .layout = rhi::ImageLayout::DepthStencilAttachment,
            .load = rhi::LoadOp::LOAD,
            .store = rhi::StoreOp::STORE,
        };
        const std::array<rhi::RenderingAttachment, 1> colors = {col_att};
        if (auto r = ctx.encoder.BeginRendering({.width = ctx.width,
                                                 .height = ctx.height,
                                                 .colors = colors,
                                                 .depth_stencil = &dep_att});
            !r) {
          return r;
        }

        (void)ctx.encoder.SetViewport(
            {0.0f, 0.0f, static_cast<f32>(ctx.width), static_cast<f32>(ctx.height), 0.0f, 1.0f});
        (void)ctx.encoder.SetScissor({0, 0, ctx.width, ctx.height});
        if (frame_ubo_handle) {
          (void)ctx.encoder.UseResource(frame_ubo_handle);
        }

        if (auto r = ctx.encoder.BindPipeline(pipeline_.Get()); !r) {
          (void)ctx.encoder.EndRendering();
          return r;
        }

        rhi::BufferHandle bound_ib{};
        for (const OutlineObject &obj : scratch_) {
          const GpuMesh *mesh = scene->GetMesh(obj.mesh);
          if (mesh == nullptr || mesh->vertex_buffer_slot == 0u) {
            continue;
          }
          if (mesh->vertex_buffer) {
            (void)ctx.encoder.UseResource(mesh->vertex_buffer);
          }

          OutlinePush pc{};
          pc.model = obj.model;
          pc.color = obj.color;
          pc.thickness = obj.thickness;
          pc.frame_ubo_slot = frame_ubo_slot;
          pc.vertex_buffer_slot = mesh->vertex_buffer_slot;

          if (auto r = gfx::PushConstants(ctx.encoder, pc); !r) {
            (void)ctx.encoder.EndRendering();
            return r;
          }

          if (mesh->index_buffer && mesh->index_count > 0u) {
            if (mesh->index_buffer != bound_ib) {
              (void)ctx.encoder.BindIndexBuffer(mesh->index_buffer, rhi::IndexFormat::UINT32, 0u);
              bound_ib = mesh->index_buffer;
            }
            (void)ctx.encoder.DrawIndexed(mesh->index_count, 1u, mesh->first_index,
                                          mesh->vertex_offset, 0u);
          } else if (mesh->vertex_count > 0u) {
            const u32 first_vtx = static_cast<u32>(std::max(0, mesh->vertex_offset));
            (void)ctx.encoder.Draw(mesh->vertex_count, 1u, first_vtx, 0u);
          }
        }

        return ctx.encoder.EndRendering();
      });

  return color_target;
}

void OutlinePass::Release(rhi::RhiDevice &device) noexcept {
  pipeline_.Destroy(device);
  vs_.Destroy(device);
  fs_.Destroy(device);
  color_format_ = rhi::Format::UNKNOWN;
  depth_format_ = rhi::Format::UNKNOWN;
  scratch_.clear();
  device_ = nullptr;
}

void OutlinePass::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

} // namespace mosaic::gfx_3d
