#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx_3d/ssao_pass.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>

#include <algorithm>
#include <array>
#include <cmath>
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

glm::vec3 ReconstructViewPosReverseZ(glm::vec2 uv, f32 depth, const glm::mat4 &inv_proj) noexcept {
  const f32 ndc_x = uv.x * 2.0f - 1.0f;
  const f32 ndc_y = 1.0f - uv.y * 2.0f;
  const glm::vec4 clip(ndc_x, ndc_y, depth, 1.0f);
  const glm::vec4 view_h = inv_proj * clip;
  if (std::abs(view_h.w) <= 1e-8f) {
    return glm::vec3(0.0f);
  }
  return glm::vec3(view_h) / view_h.w;
}

SsaoPass::SsaoPass(SsaoPass &&other) noexcept
    : device_(std::exchange(other.device_, nullptr)),
      ssao_vs_(std::exchange(other.ssao_vs_, rhi::ShaderHandle{})),
      ssao_fs_(std::exchange(other.ssao_fs_, rhi::ShaderHandle{})),
      blur_vs_(std::exchange(other.blur_vs_, rhi::ShaderHandle{})),
      blur_fs_(std::exchange(other.blur_fs_, rhi::ShaderHandle{})),
      ssao_pipeline_(std::exchange(other.ssao_pipeline_, rhi::PipelineHandle{})),
      blur_pipeline_(std::exchange(other.blur_pipeline_, rhi::PipelineHandle{})),
      custom_ssao_pipeline_(std::exchange(other.custom_ssao_pipeline_, rhi::PipelineHandle{})),
      custom_blur_pipeline_(std::exchange(other.custom_blur_pipeline_, rhi::PipelineHandle{})),
      point_sampler_(std::exchange(other.point_sampler_, rhi::SamplerHandle{})),
      point_sampler_slot_(std::exchange(other.point_sampler_slot_, 0u)),
      raw_ao_(std::exchange(other.raw_ao_, rhi::TextureHandle{})),
      raw_ao_slot_(std::exchange(other.raw_ao_slot_, 0u)),
      blurred_ao_(std::exchange(other.blurred_ao_, rhi::TextureHandle{})),
      blurred_ao_slot_(std::exchange(other.blurred_ao_slot_, 0u)),
      upsampled_ao_(std::exchange(other.upsampled_ao_, rhi::TextureHandle{})),
      upsampled_ao_slot_(std::exchange(other.upsampled_ao_slot_, 0u)),
      width_(std::exchange(other.width_, 0u)), height_(std::exchange(other.height_, 0u)),
      full_width_(std::exchange(other.full_width_, 0u)),
      full_height_(std::exchange(other.full_height_, 0u)) {
  linear_sampler_ = std::exchange(other.linear_sampler_, rhi::SamplerHandle{});
  linear_sampler_slot_ = std::exchange(other.linear_sampler_slot_, 0u);
}

SsaoPass &SsaoPass::operator=(SsaoPass &&other) noexcept {
  if (this != &other) {
    Destroy();
    device_ = std::exchange(other.device_, nullptr);
    ssao_vs_ = std::exchange(other.ssao_vs_, rhi::ShaderHandle{});
    ssao_fs_ = std::exchange(other.ssao_fs_, rhi::ShaderHandle{});
    blur_vs_ = std::exchange(other.blur_vs_, rhi::ShaderHandle{});
    blur_fs_ = std::exchange(other.blur_fs_, rhi::ShaderHandle{});
    ssao_pipeline_ = std::exchange(other.ssao_pipeline_, rhi::PipelineHandle{});
    blur_pipeline_ = std::exchange(other.blur_pipeline_, rhi::PipelineHandle{});
    custom_ssao_pipeline_ = std::exchange(other.custom_ssao_pipeline_, rhi::PipelineHandle{});
    custom_blur_pipeline_ = std::exchange(other.custom_blur_pipeline_, rhi::PipelineHandle{});
    point_sampler_ = std::exchange(other.point_sampler_, rhi::SamplerHandle{});
    point_sampler_slot_ = std::exchange(other.point_sampler_slot_, 0u);
    raw_ao_ = std::exchange(other.raw_ao_, rhi::TextureHandle{});
    raw_ao_slot_ = std::exchange(other.raw_ao_slot_, 0u);
    blurred_ao_ = std::exchange(other.blurred_ao_, rhi::TextureHandle{});
    blurred_ao_slot_ = std::exchange(other.blurred_ao_slot_, 0u);
    upsampled_ao_ = std::exchange(other.upsampled_ao_, rhi::TextureHandle{});
    upsampled_ao_slot_ = std::exchange(other.upsampled_ao_slot_, 0u);
    width_ = std::exchange(other.width_, 0u);
    height_ = std::exchange(other.height_, 0u);
    full_width_ = std::exchange(other.full_width_, 0u);
    full_height_ = std::exchange(other.full_height_, 0u);
    linear_sampler_ = std::exchange(other.linear_sampler_, rhi::SamplerHandle{});
    linear_sampler_slot_ = std::exchange(other.linear_sampler_slot_, 0u);
  }
  return *this;
}

SsaoPass::~SsaoPass() noexcept { Destroy(); }

Result<SsaoPass> SsaoPass::Create(rhi::RhiDevice &device, const Assets &assets,
                                  const SsaoDesc &desc) {
  SsaoPass pass;
  if (auto r = pass.Init(device, assets, desc); !r) {
    return std::unexpected(r.error());
  }
  return pass;
}

VoidResult SsaoPass::Init(rhi::RhiDevice &device, const Assets &assets, const SsaoDesc &desc) {
  device_ = &device;

  auto ssao_vs = gfx::LoadShaderModule(device, &assets, desc.ssao_vert_path,
                                       rhi::ShaderStage::Vertex, sizeof(SsaoPush));
  if (!ssao_vs) {
    return std::unexpected(ssao_vs.error());
  }
  ssao_vs_ = *ssao_vs;

  auto ssao_fs = gfx::LoadShaderModule(device, &assets, desc.ssao_frag_path,
                                       rhi::ShaderStage::Fragment, sizeof(SsaoPush));
  if (!ssao_fs) {
    return std::unexpected(ssao_fs.error());
  }
  ssao_fs_ = *ssao_fs;

  auto blur_vs = gfx::LoadShaderModule(device, &assets, desc.blur_vert_path,
                                       rhi::ShaderStage::Vertex, sizeof(SsaoBlurPush));
  if (!blur_vs) {
    return std::unexpected(blur_vs.error());
  }
  blur_vs_ = *blur_vs;

  auto blur_fs = gfx::LoadShaderModule(device, &assets, desc.blur_frag_path,
                                       rhi::ShaderStage::Fragment, sizeof(SsaoBlurPush));
  if (!blur_fs) {
    return std::unexpected(blur_fs.error());
  }
  blur_fs_ = *blur_fs;

  rhi::SamplerDesc samp_desc{};
  samp_desc.filter = rhi::FilterMode::POINT_MIN_MAG_MIP;
  samp_desc.address_u = rhi::TextureAddressMode::CLAMP;
  samp_desc.address_v = rhi::TextureAddressMode::CLAMP;
  samp_desc.address_w = rhi::TextureAddressMode::CLAMP;
  samp_desc.comparison = rhi::ComparisonFunc::NEVER;

  auto samp_res = device.CreateSampler(samp_desc);
  if (!samp_res) {
    return std::unexpected(samp_res.error());
  }
  point_sampler_ = *samp_res;

  auto samp_slot_res = device.GetBindlessIndex(point_sampler_, rhi::DescriptorTable::Sampler);
  if (!samp_slot_res) {
    return std::unexpected(samp_slot_res.error());
  }
  point_sampler_slot_ = *samp_slot_res;

  const std::array<rhi::Format, 1> ao_formats = {kAoFormat};

  auto ssao_pipe = device.CreateGraphicsPipeline(
      gfx::MakeFullscreenPipelineDesc(ssao_vs_, ssao_fs_, ao_formats));
  if (!ssao_pipe) {
    return std::unexpected(ssao_pipe.error());
  }
  ssao_pipeline_ = *ssao_pipe;

  auto blur_pipe = device.CreateGraphicsPipeline(
      gfx::MakeFullscreenPipelineDesc(blur_vs_, blur_fs_, ao_formats));
  if (!blur_pipe) {
    return std::unexpected(blur_pipe.error());
  }
  blur_pipeline_ = *blur_pipe;

  samp_desc.filter = rhi::FilterMode::BILINEAR;
  auto linear_res = device.CreateSampler(samp_desc);
  if (!linear_res) {
    return std::unexpected(linear_res.error());
  }
  linear_sampler_ = *linear_res;
  auto linear_slot = device.GetBindlessIndex(linear_sampler_, rhi::DescriptorTable::Sampler);
  if (!linear_slot) {
    return std::unexpected(linear_slot.error());
  }
  linear_sampler_slot_ = *linear_slot;
  return {};
}

void SsaoPass::DestroyTargets(rhi::RhiDevice &device) noexcept {
  gfx::DestroyHandle(device, upsampled_ao_);
  upsampled_ao_slot_ = 0u;
  gfx::DestroyHandle(device, blurred_ao_);
  blurred_ao_slot_ = 0u;
  gfx::DestroyHandle(device, raw_ao_);
  raw_ao_slot_ = 0u;
  width_ = 0u;
  height_ = 0u;
  full_width_ = 0u;
  full_height_ = 0u;
}

void SsaoPass::Release(rhi::RhiDevice &device) noexcept {
  DestroyTargets(device);
  gfx::DestroyHandle(device, blur_pipeline_);
  gfx::DestroyHandle(device, ssao_pipeline_);
  gfx::DestroyHandle(device, point_sampler_);
  gfx::DestroyHandle(device, linear_sampler_);
  gfx::DestroyHandle(device, blur_fs_);
  gfx::DestroyHandle(device, blur_vs_);
  gfx::DestroyHandle(device, ssao_fs_);
  gfx::DestroyHandle(device, ssao_vs_);
  linear_sampler_slot_ = 0u;
  custom_ssao_pipeline_ = rhi::PipelineHandle{};
  custom_blur_pipeline_ = rhi::PipelineHandle{};
  point_sampler_slot_ = 0u;
  device_ = nullptr;
}

void SsaoPass::Destroy() noexcept {
  if (device_ != nullptr) {
    Release(*device_);
  }
}

VoidResult SsaoPass::EnsureSize(rhi::RhiDevice &device, u32 width, u32 height, bool half_res) {
  if (width == 0u || height == 0u) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "SsaoPass::EnsureSize: width and height must be non-zero",
    });
  }

  const u32 target_w = half_res ? std::max(width / 2u, 1u) : width;
  const u32 target_h = half_res ? std::max(height / 2u, 1u) : height;
  const bool need_upsample = half_res && (target_w != width || target_h != height);
  if (raw_ao_ && blurred_ao_ && width_ == target_w && height_ == target_h && full_width_ == width &&
      full_height_ == height && static_cast<bool>(upsampled_ao_) == need_upsample) {
    return {};
  }

  DestroyTargets(device);

  rhi::TextureDesc ao_desc{};
  ao_desc.format = kAoFormat;
  ao_desc.width = target_w;
  ao_desc.height = target_h;
  ao_desc.mip_levels = 1u;
  ao_desc.array_layers = 1u;
  ao_desc.samples = 1u;
  ao_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;

  auto raw_res = device.CreateTexture(ao_desc);
  if (!raw_res) {
    return std::unexpected(raw_res.error());
  }
  raw_ao_ = *raw_res;

  auto raw_slot = device.GetBindlessIndex(raw_ao_, rhi::DescriptorTable::SampledImage);
  if (!raw_slot) {
    DestroyTargets(device);
    return std::unexpected(raw_slot.error());
  }
  raw_ao_slot_ = *raw_slot;

  auto blur_res = device.CreateTexture(ao_desc);
  if (!blur_res) {
    DestroyTargets(device);
    return std::unexpected(blur_res.error());
  }
  blurred_ao_ = *blur_res;

  auto blur_slot = device.GetBindlessIndex(blurred_ao_, rhi::DescriptorTable::SampledImage);
  if (!blur_slot) {
    DestroyTargets(device);
    return std::unexpected(blur_slot.error());
  }
  blurred_ao_slot_ = *blur_slot;

  if (need_upsample) {
    ao_desc.width = width;
    ao_desc.height = height;
    auto up_res = device.CreateTexture(ao_desc);
    if (!up_res) {
      DestroyTargets(device);
      return std::unexpected(up_res.error());
    }
    upsampled_ao_ = *up_res;
    auto up_slot = device.GetBindlessIndex(upsampled_ao_, rhi::DescriptorTable::SampledImage);
    if (!up_slot) {
      DestroyTargets(device);
      return std::unexpected(up_slot.error());
    }
    upsampled_ao_slot_ = *up_slot;
  }

  width_ = target_w;
  height_ = target_h;
  full_width_ = width;
  full_height_ = height;
  return {};
}

void SsaoPass::SetCustomSsaoPipeline(rhi::PipelineHandle custom_pipeline) noexcept {
  custom_ssao_pipeline_ = custom_pipeline;
}

void SsaoPass::SetCustomBlurPipeline(rhi::PipelineHandle custom_pipeline) noexcept {
  custom_blur_pipeline_ = custom_pipeline;
}

VoidResult SsaoPass::Record(rhi::CommandEncoder &enc, rhi::TextureHandle depth_tex,
                            u32 depth_bindless_slot, const glm::mat4 &proj,
                            const SsaoSettings &settings) const {
  if (!settings.enabled) {
    return {};
  }

  const rhi::PipelineHandle active_ssao = SsaoPipeline();
  const rhi::PipelineHandle active_blur = BlurPipeline();
  if (!raw_ao_ || !blurred_ao_ || width_ == 0u || height_ == 0u || !depth_tex || !active_ssao ||
      !active_blur || !point_sampler_) {
    return std::unexpected(Error{
        ErrorCategory::InvalidArgument,
        "SsaoPass::Record: pass targets, pipelines, or depth input are not "
        "ready",
    });
  }

  const glm::vec2 inv_res(1.0f / static_cast<f32>(width_), 1.0f / static_cast<f32>(height_));

  gfx::ScopedGpuTimestamp ssao_ts(enc, "SSAO", settings.record_timestamps);

  /* Pass 1: Evaluate raw SSAO into blurred_ao_ (ping-pong target A). */
  if (auto res = gfx::TransitionColorTexture(
          enc, blurred_ao_, {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::None},
          {rhi::PipelineStage::ColorOutput, rhi::AccessFlags::ColorWrite},
          rhi::ImageLayout::Undefined, rhi::ImageLayout::ColorAttachment);
      !res) {
    return res;
  }

  rhi::RenderingAttachment raw_att{};
  raw_att.texture = blurred_ao_;
  raw_att.layout = rhi::ImageLayout::ColorAttachment;
  raw_att.load = rhi::LoadOp::DONT_CARE;
  raw_att.store = rhi::StoreOp::STORE;
  const std::array<rhi::RenderingAttachment, 1> raw_colors = {raw_att};

  if (auto res = enc.BeginRendering({.width = width_, .height = height_, .colors = raw_colors});
      !res) {
    return res;
  }

  (void)enc.SetViewport(
      {0.0f, 0.0f, static_cast<f32>(width_), static_cast<f32>(height_), 0.0f, 1.0f});
  (void)enc.SetScissor({0, 0, width_, height_});

  if (enc.BindPipeline(active_ssao)) {
    const SsaoPush pc{
        .inv_proj = glm::inverse(proj),
        .proj_params = glm::vec4(proj[0][0], proj[1][1], 0.0f, 0.0f),
        .ao_params = glm::vec4(settings.radius, settings.bias, settings.intensity, settings.power),
        .inv_resolution = inv_res,
        .depth_tex_slot = depth_bindless_slot,
        .sampler_slot = point_sampler_slot_,
    };
    if (gfx::PushConstants(enc, pc)) {
      (void)enc.Draw(3u, 1u, 0u, 0u);
    }
  }

  if (auto res = enc.EndRendering(); !res) {
    return res;
  }

  if (auto res = gfx::TransitionColorTexture(
          enc, blurred_ao_, {rhi::PipelineStage::ColorOutput, rhi::AccessFlags::ColorWrite},
          {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::ShaderRead},
          rhi::ImageLayout::ColorAttachment, rhi::ImageLayout::ShaderReadOnly);
      !res) {
    return res;
  }

  auto run_blur_pass = [&](rhi::TextureHandle dst_tex, u32 src_ao_slot, u32 blur_direction,
                           bool transition_to_read, u32 out_w, u32 out_h) -> VoidResult {
    if (auto res = gfx::TransitionColorTexture(
            enc, dst_tex, {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::None},
            {rhi::PipelineStage::ColorOutput, rhi::AccessFlags::ColorWrite},
            rhi::ImageLayout::Undefined, rhi::ImageLayout::ColorAttachment);
        !res) {
      return res;
    }

    rhi::RenderingAttachment blur_att{};
    blur_att.texture = dst_tex;
    blur_att.layout = rhi::ImageLayout::ColorAttachment;
    blur_att.load = rhi::LoadOp::DONT_CARE;
    blur_att.store = rhi::StoreOp::STORE;
    const std::array<rhi::RenderingAttachment, 1> blur_colors = {blur_att};

    if (auto res = enc.BeginRendering({.width = out_w, .height = out_h, .colors = blur_colors});
        !res) {
      return res;
    }

    (void)enc.SetViewport(
        {0.0f, 0.0f, static_cast<f32>(out_w), static_cast<f32>(out_h), 0.0f, 1.0f});
    (void)enc.SetScissor({0, 0, out_w, out_h});

    if (enc.BindPipeline(active_blur)) {
      const SsaoBlurPush pc{
          .inv_resolution = inv_res,
          .depth_sigma = settings.depth_sigma,
          .pad = 0.0f,
          .raw_ao_slot = src_ao_slot,
          .depth_tex_slot = depth_bindless_slot,
          .sampler_slot = point_sampler_slot_,
          .blur_direction = blur_direction,
      };
      if (gfx::PushConstants(enc, pc)) {
        (void)enc.Draw(3u, 1u, 0u, 0u);
      }
    }

    if (auto res = enc.EndRendering(); !res) {
      return res;
    }

    if (!transition_to_read) {
      return {};
    }
    return gfx::TransitionColorTexture(
        enc, dst_tex, {rhi::PipelineStage::ColorOutput, rhi::AccessFlags::ColorWrite},
        {rhi::PipelineStage::FragmentShader, rhi::AccessFlags::ShaderRead},
        rhi::ImageLayout::ColorAttachment, rhi::ImageLayout::ShaderReadOnly);
  };

  /* Pass 2: Horizontal 1D depth-aware bilateral blur (blurred_ao_ -> raw_ao_). */
  if (auto res =
          run_blur_pass(raw_ao_, blurred_ao_slot_, kBlurDirHorizontal, true, width_, height_);
      !res) {
    return res;
  }

  /* Pass 3: Vertical 1D depth-aware bilateral blur (raw_ao_ -> blurred_ao_). */
  if (auto res = run_blur_pass(blurred_ao_, raw_ao_slot_, kBlurDirVertical,
                               static_cast<bool>(upsampled_ao_), width_, height_);
      !res) {
    return res;
  }

  /* Pass 4: Full-res depth-aware bilateral upsample when half-res is active. */
  if (upsampled_ao_) {
    if (auto res = run_blur_pass(upsampled_ao_, blurred_ao_slot_, kBlurDirUpsample, false,
                                 full_width_, full_height_);
        !res) {
      return res;
    }
    (void)enc.UseResource(upsampled_ao_);
  }

  ssao_ts.End();

  (void)enc.UseResource(raw_ao_);
  (void)enc.UseResource(blurred_ao_);
  (void)enc.UseResource(depth_tex);
  (void)enc.UseResource(point_sampler_);
  return {};
}

gfx::GraphHandle SsaoPass::AddToGraph(gfx::FrameBuilder &frame, const SsaoInput &input) {
  if (frame.IsSkipped() || !IsValid() || !input.settings.enabled || !input.depth.IsValid()) {
    return {};
  }
  if (auto r = EnsureSize(*device_, frame.Width(), frame.Height(), input.settings.half_res); !r) {
    frame.Fail(r.error());
    return {};
  }
  const gfx::GraphHandle depth_res = input.depth;
  const u32 out_w = upsampled_ao_ ? full_width_ : width_;
  const u32 out_h = upsampled_ao_ ? full_height_ : height_;
  const gfx::GraphHandle ao_res =
      frame.ImportTexture("SceneSsaoOcclusion", OutputTexture(), kAoFormat, out_w, out_h,
                          OutputBindlessSlot(), 0u, false);
  gfx::PassBuilder pass = frame.AddPass(input.pass_name, rhi::QueueType::Graphics);
  if (!input.after_pass.empty()) {
    pass.After(input.after_pass);
  }
  pass.Read(depth_res, rhi::ImageLayout::ShaderReadOnly, rhi::PipelineStage::FragmentShader)
      .Write(ao_res, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .Execute([this, depth_res, proj = input.proj,
                settings = input.settings](gfx::RenderPassCtx &ctx) -> VoidResult {
        const rhi::TextureHandle depth_tex = ctx.Texture(depth_res);
        const u32 depth_slot = ctx.BindlessSlot(depth_res);
        if (!depth_tex || depth_slot == 0u) {
          return {};
        }
        SsaoSettings resolved = settings;
        resolved.record_timestamps = ctx.gpu_profiler_enabled && settings.record_timestamps;
        return Record(ctx.encoder, depth_tex, depth_slot, proj, resolved);
      });
  return ao_res;
}

} /* namespace mosaic::gfx_3d */
