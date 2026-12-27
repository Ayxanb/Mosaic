#include <mosaic/gfx_3d/particle_3d_pass.hpp>

#include <algorithm>
#include <array>
#include <utility>

#include <glm/vec2.hpp>

#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx_3d/depth_convention.hpp>

namespace mosaic::gfx_3d {

namespace {

struct alignas(16) Particle3DPush {
  u32 frame_ubo_slot = 0u;
  u32 particle_ssbo_slot = 0u;
  u32 depth_tex_slot = 0u;
  u32 default_sampler_slot = 0u;
  glm::vec2 inv_resolution{0.0f, 0.0f};
  u32 particle_count = 0u;
  u32 flags = 0u;
};
static_assert(sizeof(Particle3DPush) == 32u,
              "Particle3DPush must match 32-byte particle_3d.slang push layout.");

} // namespace

Particle3DPass::Particle3DPass(Particle3DPass &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)), vs_(std::move(other.vs_)),
      fs_(std::move(other.fs_)), alpha_pipeline_(std::move(other.alpha_pipeline_)),
      additive_pipeline_(std::move(other.additive_pipeline_)),
      fallback_sampler_(std::move(other.fallback_sampler_)),
      fallback_sampler_slot_(std::exchange(other.fallback_sampler_slot_, 0u)),
      color_format_(std::exchange(other.color_format_, rhi::Format::UNKNOWN)),
      depth_format_(std::exchange(other.depth_format_, rhi::Format::UNKNOWN)),
      particle_ring_(std::move(other.particle_ring_)), scratch_(std::move(other.scratch_)) {}

Particle3DPass &Particle3DPass::operator=(Particle3DPass &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    vs_ = std::move(other.vs_);
    fs_ = std::move(other.fs_);
    alpha_pipeline_ = std::move(other.alpha_pipeline_);
    additive_pipeline_ = std::move(other.additive_pipeline_);
    fallback_sampler_ = std::move(other.fallback_sampler_);
    fallback_sampler_slot_ = std::exchange(other.fallback_sampler_slot_, 0u);
    color_format_ = std::exchange(other.color_format_, rhi::Format::UNKNOWN);
    depth_format_ = std::exchange(other.depth_format_, rhi::Format::UNKNOWN);
    particle_ring_ = std::move(other.particle_ring_);
    scratch_ = std::move(other.scratch_);
  }
  return *this;
}

Particle3DPass::~Particle3DPass() noexcept { Destroy(); }

Result<Particle3DPass> Particle3DPass::Create(rhi::RhiDevice &device, const Assets &assets,
                                              rhi::Format color_format, rhi::Format depth_format) {
  Particle3DPass pass;
  if (auto r = pass.Init(device, assets, color_format, depth_format); !r) {
    return std::unexpected(r.error());
  }
  return pass;
}

VoidResult Particle3DPass::Init(rhi::RhiDevice &device, const Assets &assets,
                                rhi::Format color_format, rhi::Format depth_format) {
  device_ = &device;

  auto vs_res = gfx::LoadShaderModule(device, assets, "assets/shaders/particle_3d.vertex.spv",
                                      rhi::ShaderStage::Vertex, sizeof(Particle3DPush));
  if (!vs_res) {
    Release(device);
    return std::unexpected(vs_res.error());
  }
  vs_ = *vs_res;

  auto fs_res = gfx::LoadShaderModule(device, assets, "assets/shaders/particle_3d.fragment.spv",
                                      rhi::ShaderStage::Fragment, sizeof(Particle3DPush));
  if (!fs_res) {
    Release(device);
    return std::unexpected(fs_res.error());
  }
  fs_ = *fs_res;

  rhi::SamplerDesc sdesc{};
  sdesc.debug_name = "Particle3DFallbackSampler";
  sdesc.filter = rhi::FilterMode::BILINEAR;
  sdesc.address_u = rhi::TextureAddressMode::CLAMP;
  sdesc.address_v = rhi::TextureAddressMode::CLAMP;
  sdesc.address_w = rhi::TextureAddressMode::CLAMP;
  auto samp_res = device.CreateSampler(sdesc);
  if (!samp_res) {
    Release(device);
    return std::unexpected(samp_res.error());
  }
  fallback_sampler_ = *samp_res;

  auto slot_res = device.GetBindlessIndex(fallback_sampler_.Get(), rhi::DescriptorTable::Sampler);
  if (!slot_res) {
    Release(device);
    return std::unexpected(slot_res.error());
  }
  fallback_sampler_slot_ = *slot_res;

  color_format_ = color_format;
  depth_format_ = depth_format;
  return {};
}

VoidResult Particle3DPass::EnsureCapacity(rhi::RhiDevice &device, u32 required_count) {
  if (particle_ring_.IsValid() && particle_ring_.Capacity() >= required_count) {
    return {};
  }
  u32 cap = std::max(kInitialCapacity, particle_ring_.Capacity());
  while (cap < required_count) {
    cap *= 2u;
  }
  return particle_ring_.Create(device, cap, "Particle3DPassSSBO");
}

VoidResult Particle3DPass::EnsurePipelines(rhi::RhiDevice &device, rhi::Format color_format,
                                           rhi::Format depth_format) {
  if (!vs_ || !fs_) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "Particle3DPass::EnsurePipelines: shaders are not initialized",
    });
  }
  if (color_format == rhi::Format::UNKNOWN) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "Particle3DPass::EnsurePipelines: color_format must be valid",
    });
  }
  if (alpha_pipeline_ && additive_pipeline_ && color_format_ == color_format &&
      depth_format_ == depth_format) {
    return {};
  }

  const std::array<rhi::Format, 1> color_formats = {color_format};
  auto make_pipe = [&](bool additive, const char *name) -> Result<rhi::PipelineHandle> {
    rhi::GraphicsPipelineDesc pdesc{};
    pdesc.vertex = vs_.Get();
    pdesc.fragment = fs_.Get();
    pdesc.vertex_entry = "vertexMain";
    pdesc.fragment_entry = "fragmentMain";
    pdesc.color_formats = color_formats;
    pdesc.depth_format = depth_format;
    pdesc.samples = 1u;
    pdesc.rasterizer.cull_mode = rhi::CullMode::NONE;
    pdesc.front_face = rhi::FrontFace::CounterClockwise;
    pdesc.depth_stencil.depth_enable = (depth_format != rhi::Format::UNKNOWN);
    pdesc.depth_stencil.depth_write_mask = false;
    pdesc.depth_stencil.depth_func = kDepthCompareEqualOk;
    auto &rt = pdesc.blend.render_target[0];
    rt.blend_enable = true;
    rt.src_blend = rhi::BlendFactor::SRC_ALPHA;
    rt.dst_blend = additive ? rhi::BlendFactor::ONE : rhi::BlendFactor::INV_SRC_ALPHA;
    rt.blend_op = rhi::BlendOp::ADD;
    rt.src_blend_alpha = rhi::BlendFactor::ONE;
    rt.dst_blend_alpha = additive ? rhi::BlendFactor::ONE : rhi::BlendFactor::INV_SRC_ALPHA;
    rt.blend_op_alpha = rhi::BlendOp::ADD;
    rt.render_target_write_mask = 0xFu;
    pdesc.debug_name = name;
    return device.CreateGraphicsPipeline(pdesc);
  };

  auto alpha_res = make_pipe(false, "Particle3DPass_Alpha");
  if (!alpha_res) {
    return std::unexpected(alpha_res.error());
  }
  auto add_res = make_pipe(true, "Particle3DPass_Additive");
  if (!add_res) {
    (void)device.Destroy(*alpha_res);
    return std::unexpected(add_res.error());
  }

  alpha_pipeline_.Destroy(device);
  additive_pipeline_.Destroy(device);
  alpha_pipeline_ = *alpha_res;
  additive_pipeline_ = *add_res;
  color_format_ = color_format;
  depth_format_ = depth_format;
  return {};
}

gfx::GraphHandle Particle3DPass::AddToGraph(gfx::FrameBuilder &frame,
                                            const Particle3DInput &input) {
  if (frame.IsSkipped() || !IsValid() || input.particles.empty() || !input.color_target.IsValid()) {
    return input.color_target;
  }

  scratch_.assign(input.particles.begin(), input.particles.end());
  const u32 count = static_cast<u32>(scratch_.size());
  const gfx::GraphHandle color_target = input.color_target;
  const gfx::GraphHandle depth_snapshot = input.depth_snapshot;
  const gfx::GraphHandle depth_target = input.depth_target;
  const Particle3DBlendMode blend_mode = input.blend_mode;
  const u32 sampler_slot =
      input.default_sampler_slot != 0u ? input.default_sampler_slot : fallback_sampler_slot_;

  gfx::PassBuilder pass = frame.AddPass(input.pass_name, rhi::QueueType::Graphics);
  if (!input.after_pass.empty()) {
    pass.After(input.after_pass);
  }
  if (depth_snapshot.IsValid()) {
    pass.Read(depth_snapshot, rhi::ImageLayout::ShaderReadOnly, rhi::PipelineStage::FragmentShader);
  }
  if (depth_target.IsValid()) {
    pass.Read(depth_target, rhi::ImageLayout::DepthStencilAttachment,
              rhi::PipelineStage::DepthStencil);
  }
  pass.Write(color_target, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .Execute([this, color_target, depth_snapshot, depth_target, count, blend_mode, sampler_slot,
                frame_ubo_slot = input.frame_ubo.slot,
                frame_ubo_handle = input.frame_ubo.handle](gfx::RenderPassCtx &ctx) -> VoidResult {
        const rhi::Format col_fmt = ctx.TextureFormat(color_target);
        const rhi::Format dep_fmt =
            depth_target.IsValid() ? ctx.TextureFormat(depth_target) : rhi::Format::UNKNOWN;
        if (auto r = EnsurePipelines(ctx.device,
                                     col_fmt != rhi::Format::UNKNOWN ? col_fmt : color_format_,
                                     dep_fmt);
            !r) {
          return r;
        }
        if (auto r = EnsureCapacity(ctx.device, count); !r) {
          return r;
        }

        const u32 ring_slot = particle_ring_.AdvanceSlot();
        if (auto r = particle_ring_.WriteSlot(
                ctx.device, ring_slot, std::span<const GpuParticle3D>(scratch_.data(), count));
            !r) {
          return r;
        }

        const rhi::RenderingAttachment col_att{
            .texture = ctx.Texture(color_target),
            .layout = rhi::ImageLayout::ColorAttachment,
            .load = rhi::LoadOp::LOAD,
            .store = rhi::StoreOp::STORE,
        };
        rhi::RenderingAttachment dep_att{};
        const rhi::RenderingAttachment *dep_ptr = nullptr;
        if (depth_target.IsValid()) {
          dep_att.texture = ctx.Texture(depth_target);
          dep_att.layout = rhi::ImageLayout::DepthStencilAttachment;
          dep_att.load = rhi::LoadOp::LOAD;
          dep_att.store = rhi::StoreOp::STORE;
          dep_ptr = &dep_att;
        }
        const std::array<rhi::RenderingAttachment, 1> colors = {col_att};
        if (auto r = ctx.encoder.BeginRendering({.width = ctx.width,
                                                 .height = ctx.height,
                                                 .colors = colors,
                                                 .depth_stencil = dep_ptr});
            !r) {
          return r;
        }

        (void)ctx.encoder.SetViewport(
            {0.0f, 0.0f, static_cast<f32>(ctx.width), static_cast<f32>(ctx.height), 0.0f, 1.0f});
        (void)ctx.encoder.SetScissor({0, 0, ctx.width, ctx.height});
        if (frame_ubo_handle) {
          (void)ctx.encoder.UseResource(frame_ubo_handle);
        }
        (void)ctx.encoder.UseResource(particle_ring_.Buffer(ring_slot));

        Particle3DPush pc{};
        pc.frame_ubo_slot = frame_ubo_slot;
        pc.particle_ssbo_slot = particle_ring_.BindlessSlot(ring_slot);
        pc.depth_tex_slot = depth_snapshot.IsValid() ? ctx.BindlessSlot(depth_snapshot) : 0u;
        pc.default_sampler_slot = sampler_slot;
        pc.inv_resolution = glm::vec2(ctx.width > 0u ? 1.0f / static_cast<f32>(ctx.width) : 0.0f,
                                      ctx.height > 0u ? 1.0f / static_cast<f32>(ctx.height) : 0.0f);
        pc.particle_count = count;

        const rhi::PipelineHandle pipe = (blend_mode == Particle3DBlendMode::Additive)
                                             ? additive_pipeline_.Get()
                                             : alpha_pipeline_.Get();
        if (auto r = ctx.encoder.BindPipeline(pipe); !r) {
          (void)ctx.encoder.EndRendering();
          return r;
        }
        if (auto r = gfx::PushConstants(ctx.encoder, pc); !r) {
          (void)ctx.encoder.EndRendering();
          return r;
        }
        (void)ctx.encoder.Draw(6u * count, 1u, 0u, 0u);
        return ctx.encoder.EndRendering();
      });

  return color_target;
}

void Particle3DPass::Release(rhi::RhiDevice &device) noexcept {
  particle_ring_.Destroy(device);
  alpha_pipeline_.Destroy(device);
  additive_pipeline_.Destroy(device);
  fallback_sampler_.Destroy(device);
  vs_.Destroy(device);
  fs_.Destroy(device);
  fallback_sampler_slot_ = 0u;
  color_format_ = rhi::Format::UNKNOWN;
  depth_format_ = rhi::Format::UNKNOWN;
  scratch_.clear();
  device_ = nullptr;
}

void Particle3DPass::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

} // namespace mosaic::gfx_3d
