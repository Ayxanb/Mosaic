#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx_3d/post_process_pass.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>

#include <algorithm>
#include <bit>
#include <array>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <mosaic/platform/filesystem.hpp>

namespace mosaic::gfx_3d {

namespace {

constexpr u32 kTonemapFlagDstIsSrgb = 1u << 0u;
constexpr u32 kTonemapFlagBloomEnabled = 1u << 1u;
constexpr u32 kTonemapFlagAgx = 1u << 2u;
constexpr u32 kTonemapFlagLumaAlpha = 1u << 3u;

struct alignas(16) BloomDownsamplePush {
  u32 src_tex = 0u;
  u32 sampler_slot = 0u;
  u32 mip_index = 0u;
  u32 reserved = 0u;
  f32 inv_src_x = 0.0f;
  f32 inv_src_y = 0.0f;
  f32 threshold = 1.15f;
  f32 soft_knee = 0.5f;
};
static_assert(sizeof(BloomDownsamplePush) == 32u,
              "BloomDownsamplePush must match 32-byte shader push layout.");

struct alignas(16) BloomUpsamplePush {
  u32 src_tex = 0u;
  u32 sampler_slot = 0u;
  u32 reserved0 = 0u;
  u32 reserved1 = 0u;
  f32 inv_src_x = 0.0f;
  f32 inv_src_y = 0.0f;
  f32 filter_radius = 1.0f;
  f32 reserved2 = 0.0f;
};
static_assert(sizeof(BloomUpsamplePush) == 32u,
              "BloomUpsamplePush must match 32-byte shader push layout.");

struct alignas(16) TonemapPostPush {
  u32 hdr_tex = 0u;
  u32 bloom_tex = 0u;
  u32 sampler_slot = 0u;
  u32 flags = 0u;
  f32 exposure = 1.0f;
  f32 bloom_intensity = 0.08f;
  f32 vignette_strength = 0.12f;
  f32 grain_strength = 0.0f;
  f32 sharpen_strength = 0.0f;
  f32 inv_res_x = 0.0f;
  f32 inv_res_y = 0.0f;
  u32 frame_seed = 0u;
};
static_assert(sizeof(TonemapPostPush) == 48u, "TonemapPostPush must be 48 bytes.");
struct alignas(16) FxaaCasPush {
  u32 ldr_tex = 0u;
  u32 sampler_slot = 0u;
  u32 flags = 0u;
  u32 frame_seed = 0u;
  f32 inv_res_x = 0.0f;
  f32 inv_res_y = 0.0f;
  f32 sharpen_strength = 0.0f;
  f32 grain_strength = 0.0f;
};
static_assert(sizeof(FxaaCasPush) == 32u, "FxaaCasPush must be 32 bytes.");
static_assert(sizeof(TonemapPostPush) <= rhi::MaxPushConstants,
              "TonemapPostPush exceeds RHI push constant limit.");

constexpr u32 kTaaFlagHistoryValid = 1u << 0u;

struct alignas(16) TaaResolvePush {
  glm::mat4 reproj_matrix{1.0f};
  u32 hdr_tex = 0u;
  u32 history_tex = 0u;
  u32 depth_tex = 0u;
  u32 velocity_tex = 0u;
  u32 linear_sampler = 0u;
  u32 point_sampler = 0u;
  u32 flags = 0u;
  f32 res_x = 0.0f;
  f32 res_y = 0.0f;
  f32 jitter_x = 0.0f;
  f32 jitter_y = 0.0f;
  f32 feedback_min = 0.05f;
  f32 feedback_max = 0.25f;
  f32 variance_gamma = 1.1f;
  u32 pad0 = 0u;
  u32 pad1 = 0u;
};
static_assert(sizeof(TaaResolvePush) == 128u,
              "TaaResolvePush must match 128-byte shader push layout.");
static_assert(sizeof(TaaResolvePush) <= rhi::MaxPushConstants,
              "TaaResolvePush exceeds RHI push constant limit.");

[[nodiscard]] rhi::GraphicsPipelineDesc
MakeFullscreenPipelineDesc(rhi::ShaderHandle vs, rhi::ShaderHandle fs,
                           std::span<const rhi::Format> color_formats, bool additive_blend) {
  rhi::GraphicsPipelineDesc pdesc = gfx::MakeFullscreenPipelineDesc(vs, fs, color_formats);

  if (additive_blend) {
    auto &rt = pdesc.blend.render_target[0];
    rt.blend_enable = true;
    rt.src_blend = rhi::BlendFactor::ONE;
    rt.dst_blend = rhi::BlendFactor::ONE;
    rt.blend_op = rhi::BlendOp::ADD;
    rt.src_blend_alpha = rhi::BlendFactor::ONE;
    rt.dst_blend_alpha = rhi::BlendFactor::ONE;
    rt.blend_op_alpha = rhi::BlendOp::ADD;
    rt.render_target_write_mask = 0xFu;
  }

  return pdesc;
}

} /* namespace */

HdrPostProcessPass::HdrPostProcessPass(HdrPostProcessPass &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)),
      downsample_vs_(std::exchange(other.downsample_vs_, rhi::ShaderHandle{})),
      downsample_fs_(std::exchange(other.downsample_fs_, rhi::ShaderHandle{})),
      upsample_vs_(std::exchange(other.upsample_vs_, rhi::ShaderHandle{})),
      upsample_fs_(std::exchange(other.upsample_fs_, rhi::ShaderHandle{})),
      tonemap_vs_(std::exchange(other.tonemap_vs_, rhi::ShaderHandle{})),
      tonemap_fs_(std::exchange(other.tonemap_fs_, rhi::ShaderHandle{})),
      bloom_downsample_pipeline_(
          std::exchange(other.bloom_downsample_pipeline_, rhi::PipelineHandle{})),
      bloom_upsample_pipeline_(
          std::exchange(other.bloom_upsample_pipeline_, rhi::PipelineHandle{})),
      tonemap_pipeline_(std::exchange(other.tonemap_pipeline_, rhi::PipelineHandle{})),
      custom_tonemap_pipeline_(
          std::exchange(other.custom_tonemap_pipeline_, rhi::PipelineHandle{})),
      linear_sampler_(std::exchange(other.linear_sampler_, rhi::SamplerHandle{})),
      linear_sampler_slot_(std::exchange(other.linear_sampler_slot_, 0u)),
      bloom_(std::exchange(other.bloom_, rhi::TextureHandle{})),
      bloom_mips_(std::exchange(other.bloom_mips_, {})),
      bloom_levels_(std::exchange(other.bloom_levels_, 0u)),
      output_format_(std::exchange(other.output_format_, rhi::Format::UNKNOWN)),
      bloom_mip_count_(std::exchange(other.bloom_mip_count_, 0u)),
      width_(std::exchange(other.width_, 0u)), height_(std::exchange(other.height_, 0u)),
      taa_vs_(std::exchange(other.taa_vs_, rhi::ShaderHandle{})),
      taa_fs_(std::exchange(other.taa_fs_, rhi::ShaderHandle{})),
      taa_pipeline_(std::exchange(other.taa_pipeline_, rhi::PipelineHandle{})),
      point_sampler_(std::exchange(other.point_sampler_, rhi::SamplerHandle{})),
      point_sampler_slot_(std::exchange(other.point_sampler_slot_, 0u)),
      taa_history_(std::exchange(other.taa_history_, {})),
      taa_history_index_(std::exchange(other.taa_history_index_, 0u)),
      taa_history_valid_(std::exchange(other.taa_history_valid_, false)),
      fxaa_vs_(std::exchange(other.fxaa_vs_, rhi::ShaderHandle{})),
      fxaa_fs_(std::exchange(other.fxaa_fs_, rhi::ShaderHandle{})),
      fxaa_pipeline_(std::exchange(other.fxaa_pipeline_, rhi::PipelineHandle{})),
      tonemap_ldr_pipeline_(std::exchange(other.tonemap_ldr_pipeline_, rhi::PipelineHandle{})),
      ldr_interm_(std::exchange(other.ldr_interm_, rhi::TextureHandle{})),
      ldr_interm_slot_(std::exchange(other.ldr_interm_slot_, 0u)),
      grain_frame_(std::exchange(other.grain_frame_, 0u)) {}

HdrPostProcessPass &HdrPostProcessPass::operator=(HdrPostProcessPass &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    downsample_vs_ = std::exchange(other.downsample_vs_, rhi::ShaderHandle{});
    downsample_fs_ = std::exchange(other.downsample_fs_, rhi::ShaderHandle{});
    upsample_vs_ = std::exchange(other.upsample_vs_, rhi::ShaderHandle{});
    upsample_fs_ = std::exchange(other.upsample_fs_, rhi::ShaderHandle{});
    tonemap_vs_ = std::exchange(other.tonemap_vs_, rhi::ShaderHandle{});
    tonemap_fs_ = std::exchange(other.tonemap_fs_, rhi::ShaderHandle{});
    bloom_downsample_pipeline_ =
        std::exchange(other.bloom_downsample_pipeline_, rhi::PipelineHandle{});
    bloom_upsample_pipeline_ = std::exchange(other.bloom_upsample_pipeline_, rhi::PipelineHandle{});
    tonemap_pipeline_ = std::exchange(other.tonemap_pipeline_, rhi::PipelineHandle{});
    custom_tonemap_pipeline_ = std::exchange(other.custom_tonemap_pipeline_, rhi::PipelineHandle{});
    linear_sampler_ = std::exchange(other.linear_sampler_, rhi::SamplerHandle{});
    linear_sampler_slot_ = std::exchange(other.linear_sampler_slot_, 0u);
    bloom_ = std::exchange(other.bloom_, rhi::TextureHandle{});
    bloom_mips_ = std::exchange(other.bloom_mips_, {});
    bloom_levels_ = std::exchange(other.bloom_levels_, 0u);
    output_format_ = std::exchange(other.output_format_, rhi::Format::UNKNOWN);
    bloom_mip_count_ = std::exchange(other.bloom_mip_count_, 0u);
    width_ = std::exchange(other.width_, 0u);
    height_ = std::exchange(other.height_, 0u);
    taa_vs_ = std::exchange(other.taa_vs_, rhi::ShaderHandle{});
    taa_fs_ = std::exchange(other.taa_fs_, rhi::ShaderHandle{});
    taa_pipeline_ = std::exchange(other.taa_pipeline_, rhi::PipelineHandle{});
    point_sampler_ = std::exchange(other.point_sampler_, rhi::SamplerHandle{});
    point_sampler_slot_ = std::exchange(other.point_sampler_slot_, 0u);
    taa_history_ = std::exchange(other.taa_history_, {});
    taa_history_index_ = std::exchange(other.taa_history_index_, 0u);
    taa_history_valid_ = std::exchange(other.taa_history_valid_, false);
    fxaa_vs_ = std::exchange(other.fxaa_vs_, rhi::ShaderHandle{});
    fxaa_fs_ = std::exchange(other.fxaa_fs_, rhi::ShaderHandle{});
    fxaa_pipeline_ = std::exchange(other.fxaa_pipeline_, rhi::PipelineHandle{});
    tonemap_ldr_pipeline_ = std::exchange(other.tonemap_ldr_pipeline_, rhi::PipelineHandle{});
    ldr_interm_ = std::exchange(other.ldr_interm_, rhi::TextureHandle{});
    ldr_interm_slot_ = std::exchange(other.ldr_interm_slot_, 0u);
    grain_frame_ = std::exchange(other.grain_frame_, 0u);
  }
  return *this;
}

HdrPostProcessPass::~HdrPostProcessPass() noexcept { Destroy(); }

Result<HdrPostProcessPass> HdrPostProcessPass::Create(rhi::RhiDevice &device, const Assets &assets,
                                                      const HdrPostProcessDesc &desc) {
  HdrPostProcessPass pass;
  if (auto r = pass.Init(device, assets, desc); !r) {
    return std::unexpected(r.error());
  }
  return pass;
}

VoidResult HdrPostProcessPass::Init(rhi::RhiDevice &device, const Assets &assets,
                                    const HdrPostProcessDesc &desc) {
  if (desc.output_format == rhi::Format::UNKNOWN) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "HdrPostProcessPass::Create: output_format must be valid",
    });
  }

  device_ = &device;
  bloom_mip_count_ = std::min(desc.bloom_mip_count, kMaxBloomMips);

  auto ds_vs = gfx::LoadShaderModule(device, &assets, desc.bloom_downsample_vert_path,
                                     rhi::ShaderStage::Vertex, sizeof(BloomDownsamplePush));
  if (!ds_vs) {
    return std::unexpected(ds_vs.error());
  }
  downsample_vs_ = *ds_vs;

  auto ds_fs = gfx::LoadShaderModule(device, &assets, desc.bloom_downsample_frag_path,
                                     rhi::ShaderStage::Fragment, sizeof(BloomDownsamplePush));
  if (!ds_fs) {
    return std::unexpected(ds_fs.error());
  }
  downsample_fs_ = *ds_fs;

  auto us_vs = gfx::LoadShaderModule(device, &assets, desc.bloom_upsample_vert_path,
                                     rhi::ShaderStage::Vertex, sizeof(BloomUpsamplePush));
  if (!us_vs) {
    return std::unexpected(us_vs.error());
  }
  upsample_vs_ = *us_vs;

  auto us_fs = gfx::LoadShaderModule(device, &assets, desc.bloom_upsample_frag_path,
                                     rhi::ShaderStage::Fragment, sizeof(BloomUpsamplePush));
  if (!us_fs) {
    return std::unexpected(us_fs.error());
  }
  upsample_fs_ = *us_fs;

  auto tm_vs = gfx::LoadShaderModule(device, &assets, desc.tonemap_vert_path,
                                     rhi::ShaderStage::Vertex, sizeof(TonemapPostPush));
  if (!tm_vs) {
    return std::unexpected(tm_vs.error());
  }
  tonemap_vs_ = *tm_vs;

  auto tm_fs = gfx::LoadShaderModule(device, &assets, desc.tonemap_frag_path,
                                     rhi::ShaderStage::Fragment, sizeof(TonemapPostPush));
  if (!tm_fs) {
    return std::unexpected(tm_fs.error());
  }
  tonemap_fs_ = *tm_fs;

  rhi::SamplerDesc samp_desc{};
  samp_desc.filter = rhi::FilterMode::BILINEAR;
  samp_desc.address_u = rhi::TextureAddressMode::CLAMP;
  samp_desc.address_v = rhi::TextureAddressMode::CLAMP;
  samp_desc.address_w = rhi::TextureAddressMode::CLAMP;
  samp_desc.comparison = rhi::ComparisonFunc::NEVER;

  auto samp_res = device.CreateSampler(samp_desc);
  if (!samp_res) {
    return std::unexpected(samp_res.error());
  }
  linear_sampler_ = *samp_res;

  auto samp_slot_res = device.GetBindlessIndex(linear_sampler_, rhi::DescriptorTable::Sampler);
  if (!samp_slot_res) {
    return std::unexpected(samp_slot_res.error());
  }
  linear_sampler_slot_ = *samp_slot_res;

  const std::array<rhi::Format, 1> hdr_formats = {kHdrFormat};
  const std::array<rhi::Format, 1> out_formats = {desc.output_format};

  auto ds_pipe = device.CreateGraphicsPipeline(
      MakeFullscreenPipelineDesc(downsample_vs_, downsample_fs_, hdr_formats, false));
  if (!ds_pipe) {
    return std::unexpected(ds_pipe.error());
  }
  bloom_downsample_pipeline_ = *ds_pipe;

  auto us_pipe = device.CreateGraphicsPipeline(
      MakeFullscreenPipelineDesc(upsample_vs_, upsample_fs_, hdr_formats, true));
  if (!us_pipe) {
    return std::unexpected(us_pipe.error());
  }
  bloom_upsample_pipeline_ = *us_pipe;

  auto tm_pipe = device.CreateGraphicsPipeline(
      MakeFullscreenPipelineDesc(tonemap_vs_, tonemap_fs_, out_formats, false));
  if (!tm_pipe) {
    return std::unexpected(tm_pipe.error());
  }
  tonemap_pipeline_ = *tm_pipe;
  output_format_ = desc.output_format;

  /* Optional TAA resolve pass: degrades gracefully if taa_resolve SPIR-V is absent. */
  if (!desc.taa_vert_path.empty() && !desc.taa_frag_path.empty()) {
    auto taa_vs = gfx::LoadShaderModule(device, &assets, desc.taa_vert_path,
                                        rhi::ShaderStage::Vertex, sizeof(TaaResolvePush));
    auto taa_fs = gfx::LoadShaderModule(device, &assets, desc.taa_frag_path,
                                        rhi::ShaderStage::Fragment, sizeof(TaaResolvePush));
    if (taa_vs && taa_fs) {
      taa_vs_ = *taa_vs;
      taa_fs_ = *taa_fs;

      rhi::SamplerDesc pt_desc{};
      pt_desc.filter = rhi::FilterMode::POINT_MIN_MAG_MIP;
      pt_desc.address_u = rhi::TextureAddressMode::CLAMP;
      pt_desc.address_v = rhi::TextureAddressMode::CLAMP;
      pt_desc.address_w = rhi::TextureAddressMode::CLAMP;
      pt_desc.comparison = rhi::ComparisonFunc::NEVER;
      if (auto pt_res = device.CreateSampler(pt_desc); pt_res) {
        point_sampler_ = *pt_res;
        if (auto pt_slot = device.GetBindlessIndex(point_sampler_, rhi::DescriptorTable::Sampler);
            pt_slot) {
          point_sampler_slot_ = *pt_slot;
          if (auto taa_pipe = device.CreateGraphicsPipeline(
                  MakeFullscreenPipelineDesc(taa_vs_, taa_fs_, hdr_formats, false));
              taa_pipe) {
            taa_pipeline_ = *taa_pipe;
          }
        }
      }
    } else {
      if (taa_vs) {
        (void)device.Destroy(*taa_vs);
      }
      if (taa_fs) {
        (void)device.Destroy(*taa_fs);
      }
    }
  }

  /* Optional FXAA 3.11 + CAS pass: degrades gracefully if SPIR-V is absent. */
  if (!desc.fxaa_vert_path.empty() && !desc.fxaa_frag_path.empty()) {
    auto fvs = gfx::LoadShaderModule(device, &assets, desc.fxaa_vert_path, rhi::ShaderStage::Vertex,
                                     sizeof(FxaaCasPush));
    auto ffs = gfx::LoadShaderModule(device, &assets, desc.fxaa_frag_path,
                                     rhi::ShaderStage::Fragment, sizeof(FxaaCasPush));
    if (fvs && ffs) {
      fxaa_vs_ = *fvs;
      fxaa_fs_ = *ffs;
      const std::array<rhi::Format, 1> ldr_fmts = {rhi::Format::R8G8B8A8_UNORM};
      if (auto fp = device.CreateGraphicsPipeline(
              MakeFullscreenPipelineDesc(*fvs, *ffs, out_formats, false));
          fp) {
        fxaa_pipeline_ = *fp;
      }
      if (auto lp = device.CreateGraphicsPipeline(
              MakeFullscreenPipelineDesc(tonemap_vs_, tonemap_fs_, ldr_fmts, false));
          lp) {
        tonemap_ldr_pipeline_ = *lp;
      }
    } else {
      if (fvs) {
        (void)device.Destroy(*fvs);
      }
      if (ffs) {
        (void)device.Destroy(*ffs);
      }
    }
  }
  return {};
}

void HdrPostProcessPass::DestroyTargets(rhi::RhiDevice &device) noexcept {
  gfx::DestroyHandle(device, bloom_); /* destroys the level views with it */
  bloom_mips_ = {};
  bloom_levels_ = 0u;
  for (auto &hist : taa_history_) {
    gfx::DestroyHandle(device, hist.texture);
    hist.slot = 0u;
  }
  gfx::DestroyHandle(device, ldr_interm_);
  ldr_interm_slot_ = 0u;
  taa_history_index_ = 0u;
  taa_history_valid_ = false;
  width_ = 0u;
  height_ = 0u;
}

void HdrPostProcessPass::Release(rhi::RhiDevice &device) noexcept {
  DestroyTargets(device);
  gfx::DestroyHandle(device, tonemap_pipeline_);
  gfx::DestroyHandle(device, bloom_upsample_pipeline_);
  gfx::DestroyHandle(device, bloom_downsample_pipeline_);
  gfx::DestroyHandle(device, linear_sampler_);
  gfx::DestroyHandle(device, tonemap_fs_);
  gfx::DestroyHandle(device, tonemap_vs_);
  gfx::DestroyHandle(device, upsample_fs_);
  gfx::DestroyHandle(device, upsample_vs_);
  gfx::DestroyHandle(device, downsample_fs_);
  gfx::DestroyHandle(device, downsample_vs_);
  gfx::DestroyHandle(device, taa_pipeline_);
  gfx::DestroyHandle(device, point_sampler_);
  gfx::DestroyHandle(device, taa_fs_);
  gfx::DestroyHandle(device, taa_vs_);
  gfx::DestroyHandle(device, fxaa_pipeline_);
  gfx::DestroyHandle(device, tonemap_ldr_pipeline_);
  gfx::DestroyHandle(device, fxaa_fs_);
  gfx::DestroyHandle(device, fxaa_vs_);
  custom_tonemap_pipeline_ = rhi::PipelineHandle{};
  linear_sampler_slot_ = 0u;
  point_sampler_slot_ = 0u;
  output_format_ = rhi::Format::UNKNOWN;
  bloom_mip_count_ = 0u;
  device_ = nullptr;
}

void HdrPostProcessPass::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

VoidResult HdrPostProcessPass::EnsureSize(rhi::RhiDevice &device, u32 width, u32 height,
                                          const HdrPostProcessSettings &settings) {
  if (width == 0u || height == 0u) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "HdrPostProcessPass: frame width and height must be non-zero",
    });
  }
  if (width_ != width || height_ != height) {
    DestroyTargets(device);
    width_ = width;
    height_ = height;
  }

  rhi::TextureDesc target{};
  target.format = kHdrFormat;
  target.width = width;
  target.height = height;
  target.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;

  const auto create = [&device](const rhi::TextureDesc &desc, rhi::TextureHandle &texture,
                                u32 &slot) -> VoidResult {
    auto tex = device.CreateTexture(desc);
    if (!tex) {
      return std::unexpected(tex.error());
    }
    auto bindless = device.GetBindlessIndex(*tex, rhi::DescriptorTable::SampledImage);
    if (!bindless) {
      (void)device.Destroy(*tex);
      return std::unexpected(bindless.error());
    }
    texture = *tex;
    slot = *bindless;
    return {};
  };

  if (settings.taa_enabled && taa_pipeline_) {
    for (HistoryTarget &history : taa_history_) {
      if (!history.texture) {
        taa_history_index_ = 0u;
        taa_history_valid_ = false;
        MOSAIC_TRY(create(target, history.texture, history.slot));
      }
    }
  }

  if (settings.bloom_enabled && bloom_mip_count_ > 0u && !bloom_) {
    rhi::TextureDesc desc = target;
    desc.width = std::max(width / 2u, 1u);
    desc.height = std::max(height / 2u, 1u);
    desc.mip_levels = std::min(bloom_mip_count_,
                               static_cast<u32>(std::bit_width(std::max(desc.width, desc.height))));
    auto tex = device.CreateTexture(desc);
    if (!tex) {
      return std::unexpected(tex.error());
    }
    bloom_ = *tex;
    for (u32 i = 0u; i < desc.mip_levels; ++i) {
      auto view = device.CreateTextureView({.texture = bloom_, .first_mip = i});
      if (!view) {
        return std::unexpected(view.error());
      }
      auto slot = device.GetBindlessIndex(*view, rhi::DescriptorTable::SampledImage);
      if (!slot) {
        return std::unexpected(slot.error());
      }
      bloom_mips_[i] = {.slot = *slot,
                        .width = std::max(desc.width >> i, 1u),
                        .height = std::max(desc.height >> i, 1u)};
      bloom_levels_ = i + 1u;
    }
  }

  if (settings.fxaa_enabled && HasFxaa() && !ldr_interm_) {
    rhi::TextureDesc ldr = target;
    ldr.format = rhi::Format::R8G8B8A8_UNORM;
    MOSAIC_TRY(create(ldr, ldr_interm_, ldr_interm_slot_));
  }
  return {};
}

VoidResult HdrPostProcessPass::SetOutputFormat(rhi::RhiDevice &device, rhi::Format output_format) {
  if (output_format == rhi::Format::UNKNOWN) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "HdrPostProcessPass::SetOutputFormat: output_format must be valid",
    });
  }
  if (tonemap_pipeline_ && output_format_ == output_format) {
    return {};
  }
  if (!tonemap_vs_ || !tonemap_fs_) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "HdrPostProcessPass::SetOutputFormat: tonemap shaders are not loaded",
    });
  }
  if (tonemap_pipeline_) {
    (void)device.Destroy(tonemap_pipeline_);
    tonemap_pipeline_ = rhi::PipelineHandle{};
  }
  output_format_ = rhi::Format::UNKNOWN;
  const std::array<rhi::Format, 1> out_formats = {output_format};
  auto tm_pipe = device.CreateGraphicsPipeline(
      MakeFullscreenPipelineDesc(tonemap_vs_, tonemap_fs_, out_formats, false));
  if (!tm_pipe) {
    return std::unexpected(tm_pipe.error());
  }
  tonemap_pipeline_ = *tm_pipe;
  if (fxaa_vs_ && fxaa_fs_) {
    if (fxaa_pipeline_) {
      (void)device.Destroy(fxaa_pipeline_);
      fxaa_pipeline_ = rhi::PipelineHandle{};
    }
    if (auto fp = device.CreateGraphicsPipeline(
            MakeFullscreenPipelineDesc(fxaa_vs_, fxaa_fs_, out_formats, false));
        fp) {
      fxaa_pipeline_ = *fp;
    }
  }
  output_format_ = output_format;
  return {};
}

void HdrPostProcessPass::SetCustomTonemapPipeline(rhi::PipelineHandle custom_pipeline) noexcept {
  custom_tonemap_pipeline_ = custom_pipeline;
}

VoidResult HdrPostProcessPass::Record(rhi::CommandEncoder &enc, rhi::TextureHandle src_hdr,
                                      u32 src_hdr_slot, rhi::TextureHandle dst_target,
                                      u32 dst_width, u32 dst_height, bool dst_is_srgb,
                                      const SceneInputs &scene,
                                      const HdrPostProcessSettings &settings) {
  const rhi::PipelineHandle active_tonemap = TonemapPipeline();
  if (!src_hdr || src_hdr_slot == 0u || width_ == 0u || height_ == 0u || !dst_target ||
      dst_width == 0u || dst_height == 0u || !active_tonemap || !linear_sampler_) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "HdrPostProcessPass: pass targets or destination are not ready",
    });
  }

  u32 resolved_hdr_slot = src_hdr_slot;
  rhi::TextureHandle resolved_hdr_tex = src_hdr;

  const bool run_taa = settings.taa_enabled && static_cast<bool>(taa_pipeline_) &&
                       static_cast<bool>(point_sampler_) &&
                       static_cast<bool>(taa_history_[0].texture) &&
                       static_cast<bool>(taa_history_[1].texture) && scene.depth_slot != 0u;

  if (run_taa) {
    gfx::ScopedGpuTimestamp taa_ts(enc, "TaaResolve", settings.record_timestamps);

    const u32 read_idx = taa_history_index_;
    const u32 write_idx = read_idx ^ 1u;
    const bool history_valid = taa_history_valid_ && !settings.taa_reset_history;

    if (auto res = gfx::TransitionColorTexture(
            enc, taa_history_[write_idx].texture,
            {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::ShaderRead},
            {rhi::PipelineStage::ColorOutput, rhi::AccessFlags::ColorWrite},
            rhi::ImageLayout::Undefined, rhi::ImageLayout::ColorAttachment);
        !res) {
      return res;
    }

    rhi::RenderingAttachment taa_att{};
    taa_att.texture = taa_history_[write_idx].texture;
    taa_att.layout = rhi::ImageLayout::ColorAttachment;
    taa_att.load = rhi::LoadOp::DONT_CARE;
    taa_att.store = rhi::StoreOp::STORE;
    const std::array<rhi::RenderingAttachment, 1> taa_colors = {taa_att};

    if (auto res = enc.BeginRendering({.width = width_, .height = height_, .colors = taa_colors});
        !res) {
      return res;
    }

    (void)enc.SetViewport(
        {0.0f, 0.0f, static_cast<f32>(width_), static_cast<f32>(height_), 0.0f, 1.0f});
    (void)enc.SetScissor({0, 0, width_, height_});
    (void)enc.UseResource(src_hdr);
    if (history_valid) {
      (void)enc.UseResource(taa_history_[read_idx].texture);
    }
    if (scene.depth) {
      (void)enc.UseResource(scene.depth);
    }
    if (scene.velocity) {
      (void)enc.UseResource(scene.velocity);
    }

    if (enc.BindPipeline(taa_pipeline_)) {
      const TaaResolvePush pc{
          .reproj_matrix = settings.taa_reproj_matrix,
          .hdr_tex = src_hdr_slot,
          .history_tex = history_valid ? taa_history_[read_idx].slot : src_hdr_slot,
          .depth_tex = scene.depth_slot,
          .velocity_tex = scene.velocity_slot,
          .linear_sampler = linear_sampler_slot_,
          .point_sampler = point_sampler_slot_,
          .flags = history_valid ? kTaaFlagHistoryValid : 0u,
          .res_x = static_cast<f32>(width_),
          .res_y = static_cast<f32>(height_),
          .jitter_x = settings.taa_jitter_current.x,
          .jitter_y = settings.taa_jitter_current.y,
          .feedback_min = std::clamp(settings.taa_feedback_min, 0.01f, 0.5f),
          .feedback_max = std::clamp(settings.taa_feedback_max, 0.05f, 0.9f),
          .variance_gamma = std::clamp(settings.taa_variance_gamma, 0.5f, 3.0f),
          .pad0 = 0u,
      };
      if (gfx::PushConstants(enc, pc)) {
        (void)enc.Draw(3u, 1u, 0u, 0u);
      }
    }

    (void)enc.EndRendering();

    if (auto res = gfx::TransitionColorTexture(
            enc, taa_history_[write_idx].texture,
            {rhi::PipelineStage::ColorOutput, rhi::AccessFlags::ColorWrite},
            {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::ShaderRead},
            rhi::ImageLayout::ColorAttachment, rhi::ImageLayout::ShaderReadOnly);
        !res) {
      return res;
    }

    resolved_hdr_slot = taa_history_[write_idx].slot;
    resolved_hdr_tex = taa_history_[write_idx].texture;
    taa_history_index_ = write_idx;
    taa_history_valid_ = true;
  } else {
    taa_history_valid_ = false;
  }

  (void)enc.UseResource(resolved_hdr_tex);

  const bool run_bloom = settings.bloom_enabled && bloom_levels_ > 0u &&
                         static_cast<bool>(bloom_downsample_pipeline_) &&
                         static_cast<bool>(bloom_upsample_pipeline_);

  if (run_bloom) {
    {
      gfx::ScopedGpuTimestamp bloom_ts(enc, "Bloom", settings.record_timestamps);

      /* Every level is discarded at once; each then moves between layouts on its own. */
      if (auto res = gfx::TransitionColorTexture(
              enc, bloom_, {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::None},
              {rhi::PipelineStage::ColorOutput, rhi::AccessFlags::ColorWrite},
              rhi::ImageLayout::Undefined, rhi::ImageLayout::ColorAttachment);
          !res) {
        return res;
      }

      /* Downsample chain: resolved HDR -> mip[0] -> mip[1] -> ... -> mip[N-1]. */
      u32 src_slot = resolved_hdr_slot;
      u32 src_w = width_;
      u32 src_h = height_;

      for (u32 i = 0u; i < bloom_levels_; ++i) {
        const BloomMip &dst = bloom_mips_[i];

        rhi::RenderingAttachment att{};
        att.texture = bloom_;
        att.mip = i;
        att.layout = rhi::ImageLayout::ColorAttachment;
        att.load = rhi::LoadOp::DONT_CARE;
        att.store = rhi::StoreOp::STORE;
        const std::array<rhi::RenderingAttachment, 1> colors = {att};

        if (auto res =
                enc.BeginRendering({.width = dst.width, .height = dst.height, .colors = colors});
            !res) {
          return res;
        }

        (void)enc.SetViewport(
            {0.0f, 0.0f, static_cast<f32>(dst.width), static_cast<f32>(dst.height), 0.0f, 1.0f});
        (void)enc.SetScissor({0, 0, dst.width, dst.height});

        if (enc.BindPipeline(bloom_downsample_pipeline_)) {
          const BloomDownsamplePush pc{
              .src_tex = src_slot,
              .sampler_slot = linear_sampler_slot_,
              .mip_index = i,
              .reserved = 0u,
              .inv_src_x = 1.0f / static_cast<f32>(src_w),
              .inv_src_y = 1.0f / static_cast<f32>(src_h),
              .threshold = settings.bloom_threshold,
              .soft_knee = settings.bloom_soft_knee,
          };
          if (gfx::PushConstants(enc, pc)) {
            (void)enc.Draw(3u, 1u, 0u, 0u);
          }
        }

        if (auto res = enc.EndRendering(); !res) {
          return res;
        }

        if (auto res = gfx::TransitionColorTexture(
                enc, bloom_, {rhi::PipelineStage::ColorOutput, rhi::AccessFlags::ColorWrite},
                {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::ShaderRead},
                rhi::ImageLayout::ColorAttachment, rhi::ImageLayout::ShaderReadOnly, i, 1u);
            !res) {
          return res;
        }

        src_slot = dst.slot;
        src_w = dst.width;
        src_h = dst.height;
      }

      /* Additive upsample chain: mip[N-1] -> mip[N-2] -> ... -> mip[0]. */
      for (u32 i = bloom_levels_ - 1u; i > 0u; --i) {
        const BloomMip &src = bloom_mips_[i];
        const BloomMip &dst = bloom_mips_[i - 1u];

        if (auto res = gfx::TransitionColorTexture(
                enc, bloom_, {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::ShaderRead},
                {rhi::PipelineStage::ColorOutput,
                 rhi::AccessFlags::ColorRead | rhi::AccessFlags::ColorWrite},
                rhi::ImageLayout::ShaderReadOnly, rhi::ImageLayout::ColorAttachment, i - 1u, 1u);
            !res) {
          return res;
        }

        rhi::RenderingAttachment att{};
        att.texture = bloom_;
        att.mip = i - 1u;
        att.layout = rhi::ImageLayout::ColorAttachment;
        att.load = rhi::LoadOp::LOAD;
        att.store = rhi::StoreOp::STORE;
        const std::array<rhi::RenderingAttachment, 1> colors = {att};

        if (auto res =
                enc.BeginRendering({.width = dst.width, .height = dst.height, .colors = colors});
            !res) {
          return res;
        }

        (void)enc.SetViewport(
            {0.0f, 0.0f, static_cast<f32>(dst.width), static_cast<f32>(dst.height), 0.0f, 1.0f});
        (void)enc.SetScissor({0, 0, dst.width, dst.height});

        if (enc.BindPipeline(bloom_upsample_pipeline_)) {
          const BloomUpsamplePush pc{
              .src_tex = src.slot,
              .sampler_slot = linear_sampler_slot_,
              .reserved0 = 0u,
              .reserved1 = 0u,
              .inv_src_x = 1.0f / static_cast<f32>(src.width),
              .inv_src_y = 1.0f / static_cast<f32>(src.height),
              .filter_radius = settings.bloom_filter_radius,
              .reserved2 = 0.0f,
          };
          if (gfx::PushConstants(enc, pc)) {
            (void)enc.Draw(3u, 1u, 0u, 0u);
          }
        }

        if (auto res = enc.EndRendering(); !res) {
          return res;
        }

        if (auto res = gfx::TransitionColorTexture(
                enc, bloom_, {rhi::PipelineStage::ColorOutput, rhi::AccessFlags::ColorWrite},
                {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::ShaderRead},
                rhi::ImageLayout::ColorAttachment, rhi::ImageLayout::ShaderReadOnly, i - 1u, 1u);
            !res) {
          return res;
        }
      }
    }

    (void)enc.UseResource(bloom_);
  }

  /* Tone-map + optional FXAA 3.11 + AMD FidelityFX CAS into dst_target. */
  {
    gfx::ScopedGpuTimestamp postfx_ts(enc, "PostFX", settings.record_timestamps);
    const bool run_fxaa = settings.fxaa_enabled && !custom_tonemap_pipeline_ && HasFxaa() &&
                          static_cast<bool>(ldr_interm_) && ldr_interm_slot_ != 0u;
    const f32 inv_w = 1.0f / static_cast<f32>(width_);
    const f32 inv_h = 1.0f / static_cast<f32>(height_);
    const f32 sharpen = std::clamp(settings.sharpen_strength, 0.0f, 1.0f);
    const u32 frame_seed = ++grain_frame_;
    u32 flags = (run_bloom ? kTonemapFlagBloomEnabled : 0u) |
                (settings.tonemap_mode == ToneMapMode::Agx ? kTonemapFlagAgx : 0u);
    if (run_fxaa) {
      if (auto r = gfx::TransitionColorTexture(
              enc, ldr_interm_, {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::None},
              {rhi::PipelineStage::ColorOutput, rhi::AccessFlags::ColorWrite},
              rhi::ImageLayout::Undefined, rhi::ImageLayout::ColorAttachment);
          !r) {
        return r;
      }
      const rhi::RenderingAttachment la{.texture = ldr_interm_,
                                        .layout = rhi::ImageLayout::ColorAttachment,
                                        .load = rhi::LoadOp::DONT_CARE,
                                        .store = rhi::StoreOp::STORE};
      const std::array<rhi::RenderingAttachment, 1> lc = {la};
      if (auto r = enc.BeginRendering({.width = width_, .height = height_, .colors = lc}); !r) {
        return r;
      }
      (void)enc.SetViewport(
          {0.0f, 0.0f, static_cast<f32>(width_), static_cast<f32>(height_), 0.0f, 1.0f});
      (void)enc.SetScissor({0, 0, width_, height_});
      if (enc.BindPipeline(tonemap_ldr_pipeline_)) {
        const TonemapPostPush pc{resolved_hdr_slot,
                                 run_bloom ? bloom_mips_[0].slot : 0u,
                                 linear_sampler_slot_,
                                 flags | kTonemapFlagLumaAlpha,
                                 settings.exposure,
                                 settings.bloom_intensity,
                                 settings.vignette_strength,
                                 0.0f,
                                 0.0f,
                                 inv_w,
                                 inv_h,
                                 0u};
        if (gfx::PushConstants(enc, pc)) {
          (void)enc.Draw(3u, 1u, 0u, 0u);
        }
      }
      if (auto r = enc.EndRendering(); !r) {
        return r;
      }
      if (auto r = gfx::TransitionColorTexture(
              enc, ldr_interm_, {rhi::PipelineStage::ColorOutput, rhi::AccessFlags::ColorWrite},
              {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::ShaderRead},
              rhi::ImageLayout::ColorAttachment, rhi::ImageLayout::ShaderReadOnly);
          !r) {
        return r;
      }
      (void)enc.UseResource(ldr_interm_);
    }
    const rhi::RenderingAttachment da{.texture = dst_target,
                                      .layout = rhi::ImageLayout::ColorAttachment,
                                      .load = rhi::LoadOp::DONT_CARE,
                                      .store = rhi::StoreOp::STORE};
    const std::array<rhi::RenderingAttachment, 1> dc = {da};
    if (auto r = enc.BeginRendering({.width = dst_width, .height = dst_height, .colors = dc}); !r) {
      return r;
    }
    (void)enc.SetViewport(
        {0.0f, 0.0f, static_cast<f32>(dst_width), static_cast<f32>(dst_height), 0.0f, 1.0f});
    (void)enc.SetScissor({0, 0, dst_width, dst_height});
    if (run_fxaa) {
      if (enc.BindPipeline(fxaa_pipeline_)) {
        const FxaaCasPush pc{ldr_interm_slot_,
                             linear_sampler_slot_,
                             dst_is_srgb ? 1u : 0u,
                             frame_seed,
                             inv_w,
                             inv_h,
                             sharpen,
                             std::clamp(settings.grain_strength, 0.0f, 0.25f)};
        if (gfx::PushConstants(enc, pc)) {
          (void)enc.Draw(3u, 1u, 0u, 0u);
        }
      }
    } else if (enc.BindPipeline(active_tonemap)) {
      const TonemapPostPush pc{resolved_hdr_slot,
                               run_bloom ? bloom_mips_[0].slot : 0u,
                               linear_sampler_slot_,
                               flags | (dst_is_srgb ? kTonemapFlagDstIsSrgb : 0u),
                               settings.exposure,
                               settings.bloom_intensity,
                               settings.vignette_strength,
                               std::clamp(settings.grain_strength, 0.0f, 0.25f),
                               sharpen,
                               inv_w,
                               inv_h,
                               frame_seed};
      if (gfx::PushConstants(enc, pc)) {
        (void)enc.Draw(3u, 1u, 0u, 0u);
      }
    }
    if (auto r = enc.EndRendering(); !r) {
      return r;
    }
  }

  (void)enc.UseResource(src_hdr);
  (void)enc.UseResource(linear_sampler_);
  return {};
}

gfx::GraphHandle HdrPostProcessPass::AddToGraph(gfx::FrameBuilder &frame,
                                                const HdrPostProcessInput &input) {
  if (frame.IsSkipped() || !IsValid() || !input.hdr_color.IsValid() ||
      !input.destination.IsValid()) {
    return {};
  }
  if (auto r = EnsureSize(*device_, frame.Width(), frame.Height(), input.settings); !r) {
    frame.Fail(r.error());
    return {};
  }
  gfx::PassBuilder pass = frame.AddPass(input.pass_name, rhi::QueueType::Graphics);
  for (const gfx::GraphHandle source : {input.hdr_color, input.depth, input.velocity}) {
    if (source.IsValid()) {
      pass.Read(source, rhi::ImageLayout::ShaderReadOnly, rhi::PipelineStage::FragmentShader);
    }
  }
  pass.Write(input.destination, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .Execute([this, input](gfx::RenderPassCtx &ctx) -> VoidResult {
        const rhi::TextureHandle src_tex = ctx.Texture(input.hdr_color);
        const u32 src_slot = ctx.BindlessSlot(input.hdr_color);
        const rhi::TextureHandle dst_tex = ctx.Texture(input.destination);
        const rhi::Format dst_fmt = ctx.TextureFormat(input.destination);
        if (dst_fmt != rhi::Format::UNKNOWN) {
          MOSAIC_TRY(SetOutputFormat(ctx.device, dst_fmt));
        }
        HdrPostProcessSettings resolved = input.settings;
        resolved.record_timestamps = ctx.gpu_profiler_enabled && input.settings.record_timestamps;
        SceneInputs scene{};
        if (input.depth.IsValid()) {
          scene.depth = ctx.Texture(input.depth);
          scene.depth_slot = ctx.BindlessSlot(input.depth);
        }
        if (input.velocity.IsValid()) {
          scene.velocity = ctx.Texture(input.velocity);
          scene.velocity_slot = ctx.BindlessSlot(input.velocity);
          if (scene.velocity) {
            (void)ctx.encoder.UseResource(scene.velocity);
          }
        }
        const bool dst_is_srgb = (dst_fmt == rhi::Format::R8G8B8A8_UNORM_SRGB ||
                                  dst_fmt == rhi::Format::B8G8R8A8_UNORM_SRGB);
        return Record(ctx.encoder, src_tex, src_slot, dst_tex, ctx.width, ctx.height, dst_is_srgb,
                      scene, resolved);
      });
  return input.destination;
}

} /* namespace mosaic::gfx_3d */