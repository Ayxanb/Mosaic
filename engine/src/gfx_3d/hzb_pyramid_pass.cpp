#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx_3d/gpu_cull_pass.hpp>
#include <mosaic/gfx_3d/render_passes.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <utility>

namespace mosaic::gfx_3d {

namespace {

struct HzbBuildPush {
  u32 src_tex_slot = 0u;
  u32 dst_uav_slot0 = 0u;
  u32 dst_uav_slot1 = 0u;
  u32 dst_uav_slot2 = 0u;
  u32 dst_uav_slot3 = 0u;
  u32 src_width = 0u;
  u32 src_height = 0u;
  u32 dst0_width = 0u;
  u32 dst0_height = 0u;
  u32 batch_mips = 1u;
};
static_assert(sizeof(HzbBuildPush) == 40u);

} /* namespace */

/* HzbPyramidPass */

HzbPyramidPass::HzbPyramidPass(HzbPyramidPass &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)),
      cs_(std::exchange(other.cs_, rhi::ShaderHandle{})),
      pipeline_(std::exchange(other.pipeline_, rhi::PipelineHandle{})),
      sampler_(std::exchange(other.sampler_, rhi::SamplerHandle{})),
      sampler_slot_(std::exchange(other.sampler_slot_, 0u)),
      texture_(std::exchange(other.texture_, rhi::TextureHandle{})),
      mips_(std::exchange(other.mips_, {})), mip_count_(std::exchange(other.mip_count_, 0u)),
      base_width_(std::exchange(other.base_width_, 0u)),
      base_height_(std::exchange(other.base_height_, 0u)) {}

HzbPyramidPass &HzbPyramidPass::operator=(HzbPyramidPass &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    cs_ = std::exchange(other.cs_, rhi::ShaderHandle{});
    pipeline_ = std::exchange(other.pipeline_, rhi::PipelineHandle{});
    sampler_ = std::exchange(other.sampler_, rhi::SamplerHandle{});
    sampler_slot_ = std::exchange(other.sampler_slot_, 0u);
    texture_ = std::exchange(other.texture_, rhi::TextureHandle{});
    mips_ = std::exchange(other.mips_, {});
    mip_count_ = std::exchange(other.mip_count_, 0u);
    base_width_ = std::exchange(other.base_width_, 0u);
    base_height_ = std::exchange(other.base_height_, 0u);
  }
  return *this;
}

HzbPyramidPass::~HzbPyramidPass() noexcept { Destroy(); }

Result<HzbPyramidPass> HzbPyramidPass::Create(rhi::RhiDevice &device, const Assets &assets,
                                              const HzbPyramidDesc &) {
  HzbPyramidPass pass;
  if (auto r = pass.Init(device, assets); !r) {
    return std::unexpected(r.error());
  }
  return pass;
}

VoidResult HzbPyramidPass::Init(rhi::RhiDevice &device, const Assets &assets) {
  device_ = &device;

  auto cs_res = gfx::LoadShaderModule(device, assets, "assets/shaders/hzb_build.compute.spv",
                                      rhi::ShaderStage::Compute, sizeof(HzbBuildPush));
  if (!cs_res) {
    return std::unexpected(cs_res.error());
  }
  cs_ = *cs_res;

  rhi::ComputePipelineDesc cdesc{};
  cdesc.shader = cs_;
  cdesc.entry = "computeMain";
  cdesc.debug_name = "HzbPyramidBuild";
  auto pres = device.CreateComputePipeline(cdesc);
  if (!pres) {
    return std::unexpected(pres.error());
  }
  pipeline_ = *pres;

  rhi::SamplerDesc sdesc{};
  sdesc.filter = rhi::FilterMode::POINT_MIN_MAG_MIP;
  sdesc.address_u = rhi::TextureAddressMode::CLAMP;
  sdesc.address_v = rhi::TextureAddressMode::CLAMP;
  sdesc.address_w = rhi::TextureAddressMode::CLAMP;
  auto samp_res = device.CreateSampler(sdesc);
  if (!samp_res) {
    return std::unexpected(samp_res.error());
  }
  sampler_ = *samp_res;

  auto slot_res = device.GetBindlessIndex(sampler_, rhi::DescriptorTable::Sampler);
  if (!slot_res) {
    return std::unexpected(slot_res.error());
  }
  sampler_slot_ = *slot_res;
  return {};
}

void HzbPyramidPass::DestroyMips(rhi::RhiDevice &device) noexcept {
  if (texture_) {
    (void)device.Destroy(texture_); /* destroys the mip views with it */
    texture_ = rhi::TextureHandle{};
  }
  mips_ = {};
  mip_count_ = 0u;
  base_width_ = 0u;
  base_height_ = 0u;
}

VoidResult HzbPyramidPass::EnsureSize(rhi::RhiDevice &device, u32 depth_width, u32 depth_height) {
  if (depth_width == 0u || depth_height == 0u) {
    return {};
  }
  const u32 target_w = std::max(depth_width / 2u, 1u);
  const u32 target_h = std::max(depth_height / 2u, 1u);
  if (mip_count_ > 0u && base_width_ == target_w && base_height_ == target_h) {
    return {};
  }

  DestroyMips(device);

  const u32 count =
      std::min(kMaxMips, static_cast<u32>(std::bit_width(std::max(target_w, target_h))));
  auto texture = device.CreateTexture({
      .format = rhi::Format::R32_FLOAT,
      .width = target_w,
      .height = target_h,
      .mip_levels = count,
      .usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled,
      .debug_name = "HzbPyramid",
  });
  if (!texture) {
    return std::unexpected(texture.error());
  }
  texture_ = *texture;
  for (u32 m = 0u; m < count; ++m) {
    auto view = device.CreateTextureView({.texture = texture_, .first_mip = m, .storage = true});
    if (!view) {
      DestroyMips(device);
      return std::unexpected(view.error());
    }
    auto srv_res = device.GetBindlessIndex(*view, rhi::DescriptorTable::SampledImage);
    auto uav_res = device.GetBindlessIndex(*view, rhi::DescriptorTable::StorageImage);
    if (!srv_res || !uav_res) {
      DestroyMips(device);
      return std::unexpected(!srv_res ? srv_res.error() : uav_res.error());
    }
    mips_[m] = MipLevel{
        .view = *view,
        .srv_slot = *srv_res,
        .uav_slot = *uav_res,
        .width = std::max(target_w >> m, 1u),
        .height = std::max(target_h >> m, 1u),
    };
  }

  mip_count_ = count;
  base_width_ = target_w;
  base_height_ = target_h;
  return {};
}

VoidResult HzbPyramidPass::Record(rhi::CommandEncoder &enc, rhi::TextureHandle depth_tex,
                                  u32 depth_slot, u32 depth_width, u32 depth_height,
                                  bool record_timestamp) {
  if (!IsValid() || mip_count_ == 0u || !depth_tex || depth_slot == 0u) {
    return {};
  }

  gfx::ScopedGpuTimestamp ts(enc, "HzbBuild", record_timestamp);

  if (auto br = enc.BindPipeline(pipeline_); !br) {
    return std::unexpected(br.error());
  }
  (void)enc.UseResource(depth_tex);

  u32 src_slot = depth_slot;
  u32 src_w = depth_width;
  u32 src_h = depth_height;

  for (u32 m = 0u; m < mip_count_;) {
    u32 batch = 1u;
    u32 w = src_w;
    u32 h = src_h;
    while (batch < 4u && (m + batch) < mip_count_) {
      if ((w > 1u && (w & 1u) != 0u) || (h > 1u && (h & 1u) != 0u)) {
        break;
      }
      w = std::max(w >> 1u, 1u);
      h = std::max(h >> 1u, 1u);
      if ((w > 1u && (w & 1u) != 0u) || (h > 1u && (h & 1u) != 0u)) {
        break;
      }
      ++batch;
    }

    for (u32 b = 0u; b < batch; ++b) {
      (void)enc.UseResource(mips_[m + b].view);
    }
    const rhi::SubresourceRange range{.first_mip = m, .mip_count = batch};
    MOSAIC_TRY(enc.Barrier(rhi::TextureBarrier{
        .texture = texture_,
        .before = {rhi::PipelineStage::Compute, rhi::AccessFlags::None},
        .after = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite},
        .old_layout = rhi::ImageLayout::Undefined,
        .new_layout = rhi::ImageLayout::General,
        .range = range,
    }));

    const MipLevel &dst0 = mips_[m];
    const HzbBuildPush pc{
        .src_tex_slot = src_slot,
        .dst_uav_slot0 = dst0.uav_slot,
        .dst_uav_slot1 = (batch >= 2u) ? mips_[m + 1u].uav_slot : 0u,
        .dst_uav_slot2 = (batch >= 3u) ? mips_[m + 2u].uav_slot : 0u,
        .dst_uav_slot3 = (batch >= 4u) ? mips_[m + 3u].uav_slot : 0u,
        .src_width = src_w,
        .src_height = src_h,
        .dst0_width = dst0.width,
        .dst0_height = dst0.height,
        .batch_mips = batch,
    };
    MOSAIC_TRY(gfx::PushConstants(enc, pc));
    MOSAIC_TRY(enc.Dispatch((dst0.width + 15u) / 16u, (dst0.height + 15u) / 16u, 1u));

    MOSAIC_TRY(enc.Barrier(rhi::TextureBarrier{
        .texture = texture_,
        .before = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderWrite},
        .after = {rhi::PipelineStage::Compute, rhi::AccessFlags::ShaderRead},
        .old_layout = rhi::ImageLayout::General,
        .new_layout = rhi::ImageLayout::ShaderReadOnly,
        .range = range,
    }));

    const MipLevel &last = mips_[m + batch - 1u];
    src_slot = last.srv_slot;
    src_w = last.width;
    src_h = last.height;
    m += batch;
  }

  return {};
}

GpuHzbInput HzbPyramidPass::BuildCullInput(const gfx::FrameBuilder &frame,
                                           const glm::mat4 &prev_view_proj,
                                           bool valid) const noexcept {
  GpuHzbInput out{};
  out.prev_view_proj = prev_view_proj;
  out.base_size = glm::vec2(static_cast<f32>(base_width_), static_cast<f32>(base_height_));
  out.mip_count = std::min(mip_count_, kMaxHzbPyramidMips);
  for (u32 i = 0u; i < out.mip_count; ++i) {
    out.mip_slots[i] = mips_[i].srv_slot;
  }
  out.sampler_slot = sampler_slot_;
  out.valid = valid && IsValid() && out.mip_count > 0u &&
              base_width_ == std::max(frame.Width() / 2u, 1u) &&
              base_height_ == std::max(frame.Height() / 2u, 1u);
  return out;
}

void HzbPyramidPass::Release(rhi::RhiDevice &device) noexcept {
  DestroyMips(device);
  gfx::DestroyHandle(device, sampler_);
  gfx::DestroyHandle(device, pipeline_);
  gfx::DestroyHandle(device, cs_);
  sampler_slot_ = 0u;
  device_ = nullptr;
}

void HzbPyramidPass::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

gfx::GraphHandle HzbPyramidPass::AddToGraph(gfx::FrameBuilder &frame,
                                            const HzbPyramidInput &input) {
  const gfx::GraphHandle depth_res = input.depth;
  if (frame.IsSkipped() || !IsValid() || !depth_res.IsValid()) {
    return {};
  }
  if (auto r = EnsureSize(*device_, frame.Width(), frame.Height()); !r) {
    frame.Fail(r.error());
    return {};
  }
  const gfx::GraphHandle hzb_res = frame.ImportTexture(
      "SceneHzbPyramid", texture_, rhi::Format::R32_FLOAT, std::max(base_width_, 1u),
      std::max(base_height_, 1u), mips_[0].srv_slot, mips_[0].uav_slot, true);
  gfx::PassBuilder pass = frame.AddPass("HzbBuild", rhi::QueueType::Graphics);
  if (!input.after_pass.empty()) {
    pass.After(input.after_pass);
  }
  pass.Read(depth_res, rhi::ImageLayout::ShaderReadOnly, rhi::PipelineStage::Compute)
      .Write(hzb_res, rhi::ImageLayout::General, rhi::PipelineStage::Compute,
             rhi::AccessFlags::ShaderWrite)
      .SideEffect(true)
      .Execute([this, depth_res](gfx::RenderPassCtx &ctx) -> VoidResult {
        const rhi::TextureHandle depth_tex = ctx.Texture(depth_res);
        const u32 depth_slot = ctx.BindlessSlot(depth_res);
        if (!depth_tex || depth_slot == 0u) {
          return {};
        }
        return Record(ctx.encoder, depth_tex, depth_slot, ctx.width, ctx.height,
                      ctx.gpu_profiler_enabled);
      });
  return hzb_res;
}

} /* namespace mosaic::gfx_3d */
