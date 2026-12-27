#include <mosaic/gfx_3d/decal_pass.hpp>

#include <algorithm>
#include <array>
#include <utility>

#include <glm/vec2.hpp>

#include <mosaic/assets/assets.hpp>

namespace mosaic::gfx_3d {

namespace {

struct alignas(16) DecalPush {
  u32 frame_ubo_slot = 0u;
  u32 decal_ssbo_slot = 0u;
  u32 depth_tex_slot = 0u;
  u32 default_sampler_slot = 0u;
  glm::vec2 inv_resolution{0.0f, 0.0f};
  u32 decal_count = 0u;
  u32 reserved = 0u;
};
static_assert(sizeof(DecalPush) == 32u, "DecalPush must match 32-byte decal.slang push layout.");

} // namespace

DecalPass::DecalPass(DecalPass &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)), vs_(std::move(other.vs_)),
      fs_(std::move(other.fs_)), pipeline_(std::move(other.pipeline_)),
      fallback_sampler_(std::move(other.fallback_sampler_)),
      fallback_sampler_slot_(std::exchange(other.fallback_sampler_slot_, 0u)),
      color_format_(std::exchange(other.color_format_, rhi::Format::UNKNOWN)),
      decal_ring_(std::move(other.decal_ring_)), scratch_(std::move(other.scratch_)) {}

DecalPass &DecalPass::operator=(DecalPass &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    vs_ = std::move(other.vs_);
    fs_ = std::move(other.fs_);
    pipeline_ = std::move(other.pipeline_);
    fallback_sampler_ = std::move(other.fallback_sampler_);
    fallback_sampler_slot_ = std::exchange(other.fallback_sampler_slot_, 0u);
    color_format_ = std::exchange(other.color_format_, rhi::Format::UNKNOWN);
    decal_ring_ = std::move(other.decal_ring_);
    scratch_ = std::move(other.scratch_);
  }
  return *this;
}

DecalPass::~DecalPass() noexcept { Destroy(); }

Result<DecalPass> DecalPass::Create(rhi::RhiDevice &device, const Assets &assets,
                                    rhi::Format color_format) {
  DecalPass pass;
  if (auto r = pass.Init(device, assets, color_format); !r) {
    return std::unexpected(r.error());
  }
  return pass;
}

VoidResult DecalPass::Init(rhi::RhiDevice &device, const Assets &assets, rhi::Format color_format) {
  device_ = &device;

  auto vs_res = gfx::LoadShaderModule(device, assets, "assets/shaders/decal.vertex.spv",
                                      rhi::ShaderStage::Vertex, sizeof(DecalPush));
  if (!vs_res) {
    Release(device);
    return std::unexpected(vs_res.error());
  }
  vs_ = *vs_res;

  auto fs_res = gfx::LoadShaderModule(device, assets, "assets/shaders/decal.fragment.spv",
                                      rhi::ShaderStage::Fragment, sizeof(DecalPush));
  if (!fs_res) {
    Release(device);
    return std::unexpected(fs_res.error());
  }
  fs_ = *fs_res;

  rhi::SamplerDesc sdesc{};
  sdesc.debug_name = "DecalPassFallbackSampler";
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

  if (color_format != rhi::Format::UNKNOWN) {
    color_format_ = color_format;
  }
  return {};
}

VoidResult DecalPass::EnsureCapacity(rhi::RhiDevice &device, u32 required_count) {
  if (decal_ring_.IsValid() && decal_ring_.Capacity() >= required_count) {
    return {};
  }
  u32 cap = std::max(kInitialCapacity, decal_ring_.Capacity());
  while (cap < required_count) {
    cap *= 2u;
  }
  return decal_ring_.Create(device, cap, "DecalPassSSBO");
}

VoidResult DecalPass::EnsurePipeline(rhi::RhiDevice &device, rhi::Format color_format) {
  if (!vs_ || !fs_) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "DecalPass::EnsurePipeline: shaders are not initialized",
    });
  }
  if (color_format == rhi::Format::UNKNOWN) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "DecalPass::EnsurePipeline: color_format must be valid",
    });
  }
  if (pipeline_ && color_format_ == color_format) {
    return {};
  }

  const std::array<rhi::Format, 1> color_formats = {color_format};
  rhi::GraphicsPipelineDesc pdesc{};
  pdesc.vertex = vs_.Get();
  pdesc.fragment = fs_.Get();
  pdesc.vertex_entry = "vertexMain";
  pdesc.fragment_entry = "fragmentMain";
  pdesc.color_formats = color_formats;
  pdesc.depth_format = rhi::Format::UNKNOWN;
  pdesc.samples = 1u;
  // Cull front faces so back faces remain visible when the camera enters a decal box.
  pdesc.rasterizer.cull_mode = rhi::CullMode::FRONT;
  pdesc.front_face = rhi::FrontFace::CounterClockwise;
  pdesc.depth_stencil.depth_enable = false;
  pdesc.depth_stencil.depth_write_mask = false;
  auto &rt = pdesc.blend.render_target[0];
  rt.blend_enable = true;
  rt.src_blend = rhi::BlendFactor::SRC_ALPHA;
  rt.dst_blend = rhi::BlendFactor::INV_SRC_ALPHA;
  rt.blend_op = rhi::BlendOp::ADD;
  rt.src_blend_alpha = rhi::BlendFactor::ONE;
  rt.dst_blend_alpha = rhi::BlendFactor::INV_SRC_ALPHA;
  rt.blend_op_alpha = rhi::BlendOp::ADD;
  rt.render_target_write_mask = 0xFu;
  pdesc.debug_name = "DecalPass";

  auto pipe_res = device.CreateGraphicsPipeline(pdesc);
  if (!pipe_res) {
    return std::unexpected(pipe_res.error());
  }
  pipeline_.Destroy(device);
  pipeline_ = *pipe_res;
  color_format_ = color_format;
  return {};
}

gfx::GraphHandle DecalPass::AddToGraph(gfx::FrameBuilder &frame, const DecalInput &input) {
  if (frame.IsSkipped() || !IsValid() || input.decals.empty() || !input.color_target.IsValid() ||
      !input.depth_snapshot.IsValid()) {
    return input.color_target;
  }

  scratch_.assign(input.decals.begin(), input.decals.end());
  const u32 count = static_cast<u32>(scratch_.size());
  const gfx::GraphHandle color_target = input.color_target;
  const gfx::GraphHandle depth_snapshot = input.depth_snapshot;
  const u32 sampler_slot =
      input.default_sampler_slot != 0u ? input.default_sampler_slot : fallback_sampler_slot_;

  gfx::PassBuilder pass = frame.AddPass(input.pass_name, rhi::QueueType::Graphics);
  if (!input.after_pass.empty()) {
    pass.After(input.after_pass);
  }
  pass.Read(depth_snapshot, rhi::ImageLayout::ShaderReadOnly, rhi::PipelineStage::FragmentShader)
      .Write(color_target, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .Execute([this, color_target, depth_snapshot, count, sampler_slot,
                frame_ubo_slot = input.frame_ubo.slot,
                frame_ubo_handle = input.frame_ubo.handle](gfx::RenderPassCtx &ctx) -> VoidResult {
        const rhi::Format col_fmt = ctx.TextureFormat(color_target);
        if (auto r = EnsurePipeline(ctx.device,
                                    col_fmt != rhi::Format::UNKNOWN ? col_fmt : color_format_);
            !r) {
          return r;
        }
        if (auto r = EnsureCapacity(ctx.device, count); !r) {
          return r;
        }

        const u32 ring_slot = decal_ring_.AdvanceSlot();
        if (auto r = decal_ring_.WriteSlot(ctx.device, ring_slot,
                                           std::span<const GpuDecalData>(scratch_.data(), count));
            !r) {
          return r;
        }

        const rhi::RenderingAttachment col_att{
            .texture = ctx.Texture(color_target),
            .layout = rhi::ImageLayout::ColorAttachment,
            .load = rhi::LoadOp::LOAD,
            .store = rhi::StoreOp::STORE,
        };
        const std::array<rhi::RenderingAttachment, 1> colors = {col_att};
        if (auto r = ctx.encoder.BeginRendering({.width = ctx.width,
                                                 .height = ctx.height,
                                                 .colors = colors,
                                                 .depth_stencil = nullptr});
            !r) {
          return r;
        }

        (void)ctx.encoder.SetViewport(
            {0.0f, 0.0f, static_cast<f32>(ctx.width), static_cast<f32>(ctx.height), 0.0f, 1.0f});
        (void)ctx.encoder.SetScissor({0, 0, ctx.width, ctx.height});
        if (frame_ubo_handle) {
          (void)ctx.encoder.UseResource(frame_ubo_handle);
        }
        (void)ctx.encoder.UseResource(decal_ring_.Buffer(ring_slot));

        DecalPush pc{};
        pc.frame_ubo_slot = frame_ubo_slot;
        pc.decal_ssbo_slot = decal_ring_.BindlessSlot(ring_slot);
        pc.depth_tex_slot = ctx.BindlessSlot(depth_snapshot);
        pc.default_sampler_slot = sampler_slot;
        pc.inv_resolution = glm::vec2(ctx.width > 0u ? 1.0f / static_cast<f32>(ctx.width) : 0.0f,
                                      ctx.height > 0u ? 1.0f / static_cast<f32>(ctx.height) : 0.0f);
        pc.decal_count = count;

        if (auto r = ctx.encoder.BindPipeline(pipeline_.Get()); !r) {
          (void)ctx.encoder.EndRendering();
          return r;
        }
        if (auto r = gfx::PushConstants(ctx.encoder, pc); !r) {
          (void)ctx.encoder.EndRendering();
          return r;
        }
        (void)ctx.encoder.Draw(36u, count, 0u, 0u);
        return ctx.encoder.EndRendering();
      });

  return color_target;
}

void DecalPass::Release(rhi::RhiDevice &device) noexcept {
  decal_ring_.Destroy(device);
  pipeline_.Destroy(device);
  fallback_sampler_.Destroy(device);
  vs_.Destroy(device);
  fs_.Destroy(device);
  fallback_sampler_slot_ = 0u;
  color_format_ = rhi::Format::UNKNOWN;
  scratch_.clear();
  device_ = nullptr;
}

void DecalPass::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

} // namespace mosaic::gfx_3d
