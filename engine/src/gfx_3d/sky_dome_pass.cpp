#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>
#include <mosaic/gfx_3d/render_passes.hpp>

#include <array>
#include <utility>

namespace mosaic::gfx_3d {

namespace {

struct alignas(16) SkyDomePush {
  glm::uvec4 frame_slot{0u, 0u, 0u, 0u};
};
static_assert(sizeof(SkyDomePush) == 16u, "SkyDomePush must match 16-byte SkyPush shader layout.");

} /* namespace */

/* SkyDomePass */

SkyDomePass::SkyDomePass(SkyDomePass &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)),
      vertex_shader_(std::exchange(other.vertex_shader_, rhi::ShaderHandle{})),
      fragment_shader_(std::exchange(other.fragment_shader_, rhi::ShaderHandle{})),
      default_pipeline_(std::exchange(other.default_pipeline_, rhi::PipelineHandle{})),
      custom_pipeline_(std::exchange(other.custom_pipeline_, rhi::PipelineHandle{})),
      color_format_(std::exchange(other.color_format_, rhi::Format::UNKNOWN)),
      depth_format_(std::exchange(other.depth_format_, rhi::Format::UNKNOWN)),
      samples_(std::exchange(other.samples_, 1u)) {}

SkyDomePass &SkyDomePass::operator=(SkyDomePass &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    vertex_shader_ = std::exchange(other.vertex_shader_, rhi::ShaderHandle{});
    fragment_shader_ = std::exchange(other.fragment_shader_, rhi::ShaderHandle{});
    default_pipeline_ = std::exchange(other.default_pipeline_, rhi::PipelineHandle{});
    custom_pipeline_ = std::exchange(other.custom_pipeline_, rhi::PipelineHandle{});
    color_format_ = std::exchange(other.color_format_, rhi::Format::UNKNOWN);
    depth_format_ = std::exchange(other.depth_format_, rhi::Format::UNKNOWN);
    samples_ = std::exchange(other.samples_, 1u);
  }
  return *this;
}

SkyDomePass::~SkyDomePass() noexcept { Destroy(); }

Result<SkyDomePass> SkyDomePass::Create(rhi::RhiDevice &device, const Assets &assets,
                                        const SkyDomeDesc &desc) {
  SkyDomePass pass;
  if (auto r = pass.Init(device, assets, desc); !r) {
    return std::unexpected(r.error());
  }
  return pass;
}

VoidResult SkyDomePass::Init(rhi::RhiDevice &device, const Assets &assets,
                             const SkyDomeDesc &desc) {
  device_ = &device;

  auto vs_res = gfx::LoadShaderModule(device, assets, "assets/shaders/sky_dome.vertex.spv",
                                      rhi::ShaderStage::Vertex, sizeof(SkyDomePush));
  if (!vs_res) {
    return std::unexpected(vs_res.error());
  }
  vertex_shader_ = *vs_res;

  auto fs_res = gfx::LoadShaderModule(device, assets, "assets/shaders/sky_dome.fragment.spv",
                                      rhi::ShaderStage::Fragment, sizeof(SkyDomePush));
  if (!fs_res) {
    return std::unexpected(fs_res.error());
  }
  fragment_shader_ = *fs_res;

  if (desc.color_format != rhi::Format::UNKNOWN) {
    return RecreateForFormat(device, desc.color_format, desc.depth_format);
  }
  return {};
}

VoidResult SkyDomePass::RecreateForFormat(rhi::RhiDevice &device, rhi::Format color_format,
                                          rhi::Format depth_format, u32 samples) {
  if (!vertex_shader_ || !fragment_shader_) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "SkyDomePass::RecreateForFormat: pass shaders are not initialized",
    });
  }
  if (color_format == rhi::Format::UNKNOWN) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "SkyDomePass::RecreateForFormat: color_format must be valid",
    });
  }
  if (default_pipeline_ && color_format_ == color_format && depth_format_ == depth_format &&
      samples_ == samples) {
    return {};
  }

  const std::array<rhi::Format, 1> color_formats = {color_format};

  rhi::GraphicsPipelineDesc pdesc{};
  pdesc.vertex = vertex_shader_;
  pdesc.fragment = fragment_shader_;
  pdesc.vertex_entry = "vertexMain";
  pdesc.fragment_entry = "fragmentMain";
  pdesc.color_formats = color_formats;
  pdesc.depth_format = depth_format;
  pdesc.samples = samples;
  pdesc.rasterizer.cull_mode = rhi::CullMode::NONE;
  pdesc.front_face = rhi::FrontFace::CounterClockwise;
  pdesc.depth_stencil.depth_enable = (depth_format != rhi::Format::UNKNOWN);
  pdesc.depth_stencil.depth_write_mask = false;
  pdesc.depth_stencil.depth_func = kDepthCompareEqualOk;

  auto pipe_res = device.CreateGraphicsPipeline(pdesc);
  if (!pipe_res) {
    return std::unexpected(pipe_res.error());
  }

  if (default_pipeline_) {
    (void)device.Destroy(default_pipeline_);
  }
  default_pipeline_ = *pipe_res;
  color_format_ = color_format;
  depth_format_ = depth_format;
  samples_ = samples;
  return {};
}

VoidResult SkyDomePass::ReloadShader(rhi::RhiDevice &device, rhi::ShaderStage stage,
                                     rhi::ShaderHandle new_shader) {
  if (!new_shader) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "SkyDomePass::ReloadShader: new_shader handle must be valid",
    });
  }
  if (stage != rhi::ShaderStage::Vertex && stage != rhi::ShaderStage::Fragment) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "SkyDomePass::ReloadShader: stage must be Vertex or Fragment",
    });
  }

  rhi::ShaderHandle &slot = (stage == rhi::ShaderStage::Vertex) ? vertex_shader_ : fragment_shader_;
  const rhi::ShaderHandle old_shader = slot;
  const rhi::Format prev_color = color_format_;
  const rhi::Format prev_depth = depth_format_;

  slot = new_shader;
  if (prev_color != rhi::Format::UNKNOWN) {
    color_format_ = rhi::Format::UNKNOWN;
    if (auto r = RecreateForFormat(device, prev_color, prev_depth, samples_); !r) {
      slot = old_shader;
      color_format_ = prev_color;
      return std::unexpected(r.error());
    }
  }

  if (old_shader) {
    (void)device.Destroy(old_shader);
  }
  return {};
}

void SkyDomePass::SetCustomPipeline(rhi::PipelineHandle pipeline) noexcept {
  custom_pipeline_ = pipeline;
}

void SkyDomePass::Record(rhi::CommandEncoder &enc, u32 frame_ubo_slot) const {
  const rhi::PipelineHandle active_pipeline =
      custom_pipeline_ ? custom_pipeline_ : default_pipeline_;
  if (!active_pipeline) {
    return;
  }

  if (!enc.BindPipeline(active_pipeline)) {
    return;
  }

  const SkyDomePush pc{.frame_slot = glm::uvec4(frame_ubo_slot, 0u, 0u, 0u)};
  if (!gfx::PushConstants(enc, pc)) {
    return;
  }
  (void)enc.Draw(3u, 1u, 0u, 0u);
}

gfx::GraphHandle SkyDomePass::AddToGraph(gfx::FrameBuilder &frame, const SkyDomeInput &input) {
  const gfx::GraphHandle color_target = input.color_target;
  const gfx::GraphHandle depth_target = input.depth_target;
  if (frame.IsSkipped() || !IsValid() || !color_target.IsValid() || !depth_target.IsValid()) {
    return {};
  }
  gfx::PassBuilder pass = frame.AddPass(input.pass_name, rhi::QueueType::Graphics);
  if (!input.after_pass.empty()) {
    pass.After(input.after_pass);
  }
  pass.Read(depth_target, rhi::ImageLayout::DepthStencilAttachment,
            rhi::PipelineStage::DepthStencil)
      .Write(color_target, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .Execute([this, color_target, depth_target, frame_ubo_slot = input.frame_ubo.slot,
                frame_ubo_handle = input.frame_ubo.handle](gfx::RenderPassCtx &ctx) -> VoidResult {
        const rhi::TextureHandle col_tex = ctx.Texture(color_target);
        const rhi::TextureHandle dep_tex = ctx.Texture(depth_target);
        const rhi::Format col_fmt = ctx.TextureFormat(color_target);
        const rhi::Format dep_fmt = ctx.TextureFormat(depth_target);
        if (col_fmt != rhi::Format::UNKNOWN && dep_fmt != rhi::Format::UNKNOWN) {
          if (auto r = RecreateForFormat(ctx.device, col_fmt, dep_fmt, 1u); !r) {
            return r;
          }
        }
        const rhi::RenderingAttachment col_att{
            .texture = col_tex,
            .layout = rhi::ImageLayout::ColorAttachment,
            .load = rhi::LoadOp::LOAD,
            .store = rhi::StoreOp::STORE,
        };
        const rhi::RenderingAttachment dep_att{
            .texture = dep_tex,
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
        Record(ctx.encoder, frame_ubo_slot);
        return ctx.encoder.EndRendering();
      });
  return color_target;
}

void SkyDomePass::Release(rhi::RhiDevice &device) noexcept {
  gfx::DestroyHandle(device, default_pipeline_);
  gfx::DestroyHandle(device, vertex_shader_);
  gfx::DestroyHandle(device, fragment_shader_);
  custom_pipeline_ = rhi::PipelineHandle{};
  color_format_ = rhi::Format::UNKNOWN;
  depth_format_ = rhi::Format::UNKNOWN;
  device_ = nullptr;
}

void SkyDomePass::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

} /* namespace mosaic::gfx_3d */
