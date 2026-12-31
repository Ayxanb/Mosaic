#include "modules/editor_theme/shell_passes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <numbers>
#include <string_view>
#include <utility>

#include <glm/common.hpp>

#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx/shader_pipeline.hpp>

namespace mosaic::editor {

namespace {

constexpr f32 kInactiveSaturation = 0.18f;

struct BackdropPush {
  std::array<std::array<f32, 4>, 3> stops{};
  std::array<std::array<f32, 4>, 3> lights{};
  std::array<f32, 2> size{};
  std::array<f32, 2> direction{};
  f32 saturation = 1.0f;
  f32 grain = 0.0f;
  f32 alpha = 1.0f;
  u32 linear_output = 0u;
};

static_assert(sizeof(BackdropPush) <= 128u); // what every device has

struct BlurPush {
  u32 source = 0u;
  u32 source_sampler = 0u;
  std::array<f32, 2> step{};
  u32 upsample = 0u;
  f32 dither = 0.0f;
  u32 linear_values = 0u;
};

struct CopyPush {
  u32 source = 0u;
  u32 source_sampler = 0u;
};

[[nodiscard]] bool IsSrgb(rhi::Format format) {
  return format == rhi::Format::R8G8B8A8_UNORM_SRGB || format == rhi::Format::B8G8R8A8_UNORM_SRGB;
}

// The tap distance of the blur, in source texels of each step. With three levels down the variance
// of the whole chain is about 21 + 37 offset^2 source pixels squared, and a radius is taken as two
// standard deviations. Outside the clamp the taps leave blocks or ghosts.
[[nodiscard]] f32 KawaseOffset(f32 radius_px) {
  const f32 variance = 0.25f * radius_px * radius_px;
  return std::clamp(std::sqrt(std::max(variance - 21.0f, 0.0f) / 37.0f), 0.5f, 3.5f);
}

/// `label` names the GPU timing of the draw and must be a literal: the encoder keeps the view.
template <typename Push>
[[nodiscard]] VoidResult DrawFullscreen(gfx::RenderPassCtx &ctx, gfx::GraphHandle target,
                                        std::array<u32, 2> extent, rhi::PipelineHandle pipeline,
                                        const Push &push, std::string_view label) {
  if (ctx.gpu_profiler_enabled)
    MOSAIC_TRY(ctx.encoder.BeginTimestamp(label));
  const std::array colors = {rhi::RenderingAttachment{
      .texture = ctx.Texture(target),
      .load = rhi::LoadOp::DONT_CARE,
      .store = rhi::StoreOp::STORE,
  }};
  MOSAIC_TRY_ASSIGN(auto rendering,
                    rhi::RenderScope::Begin(
                        ctx.encoder, {.width = extent[0], .height = extent[1], .colors = colors}));
  MOSAIC_TRY(ctx.encoder.SetViewport(
      {0.0f, 0.0f, static_cast<f32>(extent[0]), static_cast<f32>(extent[1])}));
  MOSAIC_TRY(ctx.encoder.SetScissor({0, 0, extent[0], extent[1]}));
  MOSAIC_TRY(ctx.encoder.BindPipeline(pipeline));
  MOSAIC_TRY(gfx::PushConstants(ctx.encoder, push));
  MOSAIC_TRY(ctx.encoder.Draw(3u));
  MOSAIC_TRY(rendering.End());
  return ctx.gpu_profiler_enabled ? ctx.encoder.EndTimestamp() : VoidResult{};
}

} // namespace

struct ShellPasses::Impl {
  rhi::RhiDevice &device;
  rhi::Format format;
  gfx::ShaderPipeline backdrop{};
  gfx::ShaderPipeline blur{};
  gfx::ShaderPipeline copy{};
  rhi::SamplerHandle sampler{};
  u32 sampler_slot = 0u;

  ~Impl() {
    if (sampler)
      (void)device.Destroy(sampler);
  }

  [[nodiscard]] bool Accepts(gfx::FrameBuilder &frame, gfx::GraphHandle target,
                             std::string_view what) const {
    if (frame.TextureFormat(target) == format)
      return true;
    frame.Fail(
        {ErrorCategory::InvalidArgument,
         std::format("ShellPasses::{}: the target does not have the format of Create", what)});
    return false;
  }
};

ShellPasses::ShellPasses() noexcept = default;
ShellPasses::ShellPasses(ShellPasses &&) noexcept = default;
ShellPasses &ShellPasses::operator=(ShellPasses &&) noexcept = default;
ShellPasses::~ShellPasses() = default;

Result<ShellPasses> ShellPasses::Create(rhi::RhiDevice &device, const Assets &assets,
                                        rhi::Format target_format) {
  auto impl = std::unique_ptr<Impl>(new Impl{.device = device, .format = target_format});

  const auto create = [&](std::string_view name, u32 push_bytes) {
    return gfx::ShaderPipeline::CreateFullscreen(
        device, assets,
        {.vertex_shader = std::format("shaders/{}.vertex", name),
         .fragment_shader = std::format("shaders/{}.fragment", name),
         .color_format = target_format,
         .debug_name = std::string(name),
         .block_sizes = {.push_constants = push_bytes}});
  };
  MOSAIC_TRY_ASSIGN(impl->backdrop, create("shell_backdrop", sizeof(BackdropPush)));
  MOSAIC_TRY_ASSIGN(impl->blur, create("kawase_blur", sizeof(BlurPush)));
  MOSAIC_TRY_ASSIGN(impl->copy, create("shell_copy", sizeof(CopyPush)));

  MOSAIC_TRY_ASSIGN(impl->sampler,
                    device.CreateSampler({.debug_name = "ShellLinearClamp",
                                          .filter = rhi::FilterMode::BILINEAR,
                                          .address_u = rhi::TextureAddressMode::CLAMP,
                                          .address_v = rhi::TextureAddressMode::CLAMP,
                                          .address_w = rhi::TextureAddressMode::CLAMP}));
  MOSAIC_TRY_ASSIGN(impl->sampler_slot, device.GetBindlessIndex(impl->sampler));

  ShellPasses passes;
  passes.impl_ = std::move(impl);
  return passes;
}

void ShellPasses::Destroy() noexcept { impl_.reset(); }

void ShellPasses::AttachHotReload(gfx::ShaderHotReloader &reloader) {
  if (!IsValid())
    return;
  for (gfx::ShaderPipeline *pipeline : {&impl_->backdrop, &impl_->blur, &impl_->copy})
    pipeline->AttachHotReload(reloader, impl_->device);
}

void ShellPasses::AddBackdrop(gfx::FrameBuilder &frame, const ShellBackdropInput &input) {
  if (frame.IsSkipped() || !IsValid() || !input.target || input.backdrop == nullptr ||
      !impl_->Accepts(frame, input.target, "AddBackdrop"))
    return;

  const ThemeTokens::Backdrop &backdrop = *input.backdrop;
  const ThemeGradient &gradient = backdrop.gradient;
  const glm::vec4 first = gradient.stops[0];
  const glm::vec4 last = gradient.stops[gradient.count == 3u ? 2u : 1u];
  const glm::vec4 middle = gradient.count == 3u ? gradient.stops[1] : glm::mix(first, last, 0.5f);

  const std::array<u32, 2> extent = frame.Extent(input.target);
  const f32 angle = backdrop.gradient_angle_deg * std::numbers::pi_v<f32> / 180.0f;
  BackdropPush push{
      .size = {static_cast<f32>(extent[0]), static_cast<f32>(extent[1])},
      // As in CSS: 0 degrees points up and 90 to the right.
      .direction = {std::sin(angle), -std::cos(angle)},
      .grain = backdrop.noise_grain,
      .linear_output = IsSrgb(impl_->format) ? 1u : 0u,
  };
  for (u32 i = 0u; const glm::vec4 &stop : {first, middle, last})
    push.stops[i++] = {stop.r, stop.g, stop.b, stop.a};
  const ThemeGradient &lights = backdrop.lights;
  const f32 strength = lights.count == 0u ? 0.0f : kLightStrength * backdrop.light_intensity;
  const f32 phase = 2.0f * std::numbers::pi_v<f32> * input.light_phase;
  for (u32 i = 0u; i < 3u; ++i) {
    // With two colors the third light is one of the first.
    const glm::vec4 &light = lights.stops[lights.count == 0u ? 0u : i % lights.count];
    push.lights[i] = {light.r, light.g, light.b, i == 0u ? strength : phase};
  }
  if (backdrop.grey_out_inactive)
    push.saturation = std::lerp(kInactiveSaturation, 1.0f, std::clamp(input.focus, 0.0f, 1.0f));
  if (!input.opaque_target && backdrop.os_effect != OsBackdrop::None)
    push.alpha = backdrop.tint_opacity;

  frame.AddPass("ShellBackdrop")
      .Write(input.target, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .Execute([impl = impl_.get(), target = input.target, extent,
                push](gfx::RenderPassCtx &ctx) -> VoidResult {
        return DrawFullscreen(ctx, target, extent, impl->backdrop.Handle(), push, "ShellBackdrop");
      });
}

gfx::GraphHandle ShellPasses::AddBlur(gfx::FrameBuilder &frame, gfx::GraphHandle source,
                                      f32 radius_px, u32 layer_index) {
  if (frame.IsSkipped() || !IsValid() || !source || !impl_->Accepts(frame, source, "AddBlur"))
    return {};

  constexpr std::array<std::array<const char *, 5>, 6> kNames = {{
      {"ShellBlurDown1", "ShellBlurDown2", "ShellBlurDown3", "ShellBlurUp2", "ShellBlurUp1"},
      {"ShellBlurDown1_1", "ShellBlurDown2_1", "ShellBlurDown3_1", "ShellBlurUp2_1",
       "ShellBlurUp1_1"},
      {"ShellBlurDown1_2", "ShellBlurDown2_2", "ShellBlurDown3_2", "ShellBlurUp2_2",
       "ShellBlurUp1_2"},
      {"ShellBlurDown1_3", "ShellBlurDown2_3", "ShellBlurDown3_3", "ShellBlurUp2_3",
       "ShellBlurUp1_3"},
      {"ShellBlurDown1_4", "ShellBlurDown2_4", "ShellBlurDown3_4", "ShellBlurUp2_4",
       "ShellBlurUp1_4"},
      {"ShellBlurDown1_5", "ShellBlurDown2_5", "ShellBlurDown3_5", "ShellBlurUp2_5",
       "ShellBlurUp1_5"},
  }};
  const auto &names = kNames[std::min<size_t>(layer_index, kNames.size() - 1u)];
  const std::array<u32, 2> full = frame.Extent(source);
  if (radius_px <= 0.0f) {
    // Glass still samples another image than the one it draws into.
    const gfx::GraphHandle sharp = frame.Target(names[4], impl_->format, full[0], full[1]);
    AddCopy(frame, source, sharp);
    return sharp;
  }

  const auto halve = [](std::array<u32, 2> size) {
    return std::array<u32, 2>{std::max((size[0] + 1u) / 2u, 1u), std::max((size[1] + 1u) / 2u, 1u)};
  };
  const std::array<u32, 2> half = halve(full);
  const std::array<u32, 2> quarter = halve(half);
  const std::array<u32, 2> eighth = halve(quarter);
  const f32 offset = KawaseOffset(radius_px);

  const auto step = [&](std::string_view name, gfx::GraphHandle from, std::array<u32, 2> from_size,
                        std::array<u32, 2> to_size, bool upsample, f32 dither) {
    const gfx::GraphHandle to = frame.Target(name, impl_->format, to_size[0], to_size[1]);
    const BlurPush push{
        .source_sampler = impl_->sampler_slot,
        .step = {offset / static_cast<f32>(from_size[0]), offset / static_cast<f32>(from_size[1])},
        .upsample = upsample ? 1u : 0u,
        .dither = dither,
        .linear_values = IsSrgb(impl_->format) ? 1u : 0u,
    };
    frame.AddPass(name)
        .Read(from)
        .Write(to, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
        .Execute([impl = impl_.get(), name, from, to, to_size,
                  push](gfx::RenderPassCtx &ctx) -> VoidResult {
          BlurPush bound = push;
          bound.source = ctx.BindlessSlot(from);
          return DrawFullscreen(ctx, to, to_size, impl->blur.Handle(), bound, name);
        });
    return to;
  };

  const gfx::GraphHandle down1 = step(names[0], source, full, half, false, 0.0f);
  const gfx::GraphHandle down2 = step(names[1], down1, half, quarter, false, 0.0f);
  const gfx::GraphHandle down3 = step(names[2], down2, quarter, eighth, false, 0.0f);
  const gfx::GraphHandle up2 = step(names[3], down3, eighth, quarter, true, 0.0f);
  // Only the result is dithered, against the bands an 8-bit blur leaves in dark gradients.
  return step(names[4], up2, quarter, half, true, 1.0f / 255.0f);
}

void ShellPasses::AddCopy(gfx::FrameBuilder &frame, gfx::GraphHandle source,
                          gfx::GraphHandle target) {
  if (frame.IsSkipped() || !IsValid() || !source || !target ||
      !impl_->Accepts(frame, target, "AddCopy"))
    return;

  const std::array<u32, 2> extent = frame.Extent(target);
  frame.AddPass("ShellCopy")
      .Read(source)
      .Write(target, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .Execute([impl = impl_.get(), source, target, extent](gfx::RenderPassCtx &ctx) -> VoidResult {
        const CopyPush push{.source = ctx.BindlessSlot(source),
                            .source_sampler = impl->sampler_slot};
        return DrawFullscreen(ctx, target, extent, impl->copy.Handle(), push, "ShellCopy");
      });
}

} // namespace mosaic::editor
