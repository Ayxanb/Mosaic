// Draws the shell passes, to look at them and to run them under GPU validation. The backdrop fills
// a 1600x900 picture, a sharp test pattern is drawn over its left half, and the right half shows
// the blurred copy of the left one. The window shows that picture scaled to fit, and --screenshot
// writes it at full size whatever the size of the display.
//
//   shell_render_check [--theme <id>] [--focus <0..1>] [--radius <px>] [--translucent]
//                      [--no-pattern] [--size-cycle] [--gpu-validation] [--no-vsync]
//                      [--screenshot <png>]
//
// --translucent writes the premultiplied tint instead of an opaque gradient. --no-pattern leaves
// the backdrop alone, over the whole picture, to look for banding. --size-cycle blurs a
// source of another small or odd size every frame and stretches the result over the picture.

#include <array>
#include <charconv>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/app/runtime_host.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/gfx/frame_capture.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>
#include <mosaic/gfx/shader_pipeline.hpp>
#include <mosaic/gfx/staging_uploader.hpp>
#include <mosaic/gfx/texture_utils.hpp>
#include <mosaic/platform/process.hpp>

#include "modules/editor_theme/shell_passes.hpp"
#include "modules/editor_theme/theme_service.hpp"

namespace mosaic::editor {
namespace {

struct Options {
  std::string theme = "twilight";
  f32 focus = 1.0f;
  f32 light_phase = 0.0f;
  std::optional<f32> radius{};
  bool translucent = false;
  bool pattern = true;
  bool size_cycle = false;
  bool gpu_validation = false;
  bool vsync = true;
};

constexpr u32 kWidth = 1600u;
constexpr u32 kHeight = 900u;

// Frame n blurs a source of size n modulo the count.
constexpr std::array<std::array<u32, 2>, 14> kCycleSizes = {{{1, 1},
                                                             {2, 2},
                                                             {3, 5},
                                                             {4, 4},
                                                             {5, 3},
                                                             {7, 7},
                                                             {8, 1},
                                                             {1, 9},
                                                             {16, 16},
                                                             {15, 13},
                                                             {17, 31},
                                                             {333, 187},
                                                             {641, 359},
                                                             {1599, 899}}};

// shell_copy.slang's push constants.
struct CopyPush {
  u32 source = 0u;
  u32 source_sampler = 0u;
};

[[nodiscard]] Result<Options> ParseOptions(int argc, const char *const *argv) {
  Options options;
  const auto number = [](std::string_view text) -> Result<f32> {
    f32 value = 0.0f;
    const auto [end, code] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (code != std::errc{} || end != text.data() + text.size())
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument, "not a number: " + std::string(text)});
    return value;
  };
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    const std::string_view next = i + 1 < argc ? argv[i + 1] : "";
    if (arg == "--translucent") {
      options.translucent = true;
    } else if (arg == "--no-pattern") {
      options.pattern = false;
    } else if (arg == "--size-cycle") {
      options.size_cycle = true;
    } else if (arg == "--gpu-validation") {
      options.gpu_validation = true;
    } else if (arg == "--no-vsync") {
      options.vsync = false;
    } else if (arg == "--theme") {
      options.theme = next;
      ++i;
    } else if (arg == "--focus") {
      MOSAIC_TRY_ASSIGN(options.focus, number(next));
      ++i;
    } else if (arg == "--light-phase") {
      MOSAIC_TRY_ASSIGN(options.light_phase, number(next));
      ++i;
    } else if (arg == "--radius") {
      MOSAIC_TRY_ASSIGN(options.radius, number(next));
      ++i;
    }
  }
  return options;
}

/// RGBA8 pixels of the picture's size: hard edges and thin lines in the left half, transparent
/// elsewhere. The white square and the white strip touch the picture's edges, where a blur that
/// samples outside its source would darken.
[[nodiscard]] std::vector<u8> Pattern() {
  std::vector<u8> pixels(std::size_t{kWidth} * kHeight * 4u, 0u);
  const auto rect = [&pixels](u32 x, u32 y, u32 width, u32 height, u32 rgb) {
    for (u32 row = y; row < y + height; ++row) {
      for (u32 column = x; column < x + width; ++column) {
        u8 *pixel = &pixels[(std::size_t{row} * kWidth + column) * 4u];
        pixel[0] = static_cast<u8>(rgb >> 16u);
        pixel[1] = static_cast<u8>(rgb >> 8u);
        pixel[2] = static_cast<u8>(rgb);
        pixel[3] = 255u;
      }
    }
  };
  constexpr u32 white = 0xFFFFFFu;
  rect(0u, 0u, 180u, 180u, white);
  rect(0u, kHeight - 24u, kWidth / 2u, 24u, white);

  // An F, which reads wrong when mirrored or upside down.
  rect(230u, 40u, 32u, 200u, 0x7AA2F7u);
  rect(230u, 40u, 130u, 32u, 0x7AA2F7u);
  rect(230u, 122u, 96u, 30u, 0x7AA2F7u);

  for (u32 y = 0u; y < 7u; ++y) {
    for (u32 x = 0u; x < 11u; ++x)
      rect(420u + 32u * x, 40u + 32u * y, 32u, 32u, (x + y) % 2u == 0u ? white : 0u);
  }
  for (u32 i = 0u; i < 80u; ++i)
    rect(40u + 4u * i, 300u, 1u, 160u, white);
  for (u32 i = 0u; i < 6u; ++i) {
    const u32 inset = 12u * i;
    const u32 x = 420u + inset;
    const u32 y = 300u + inset;
    const u32 width = 340u - 2u * inset;
    const u32 height = 170u - 2u * inset;
    rect(x, y, width, 2u, white);
    rect(x, y + height - 2u, width, 2u, white);
    rect(x, y, 2u, height, white);
    rect(x + width - 2u, y, 2u, height, white);
  }
  // Rows of strokes the size of text.
  for (u32 row = 0u; row < 4u; ++row) {
    for (u32 i = 0u; i < 70u; ++i) {
      if ((i * 7u + row * 3u) % 11u != 0u)
        rect(40u + 10u * i, 500u + 24u * row, 3u + (i + row) % 4u, 13u, 0xECEFF4u);
    }
  }
  const std::array<u32, 4> bars = {0xCC0000u, 0x009900u, 0x0022DDu, 0xE6B300u};
  for (u32 i = 0u; i < bars.size(); ++i)
    rect(40u + 180u * i, 640u, 160u, 160u, bars[i]);
  return pixels;
}

class Check {
public:
  explicit Check(Options options) : options_(std::move(options)) {}

  gfx::ScreenshotOption screenshot{};

  [[nodiscard]] VoidResult Init(RuntimeHost &host) {
    const auto content = [](std::string_view name) {
      const std::u8string text =
          (PathFromUtf8<std::filesystem::path>(platform::GetExecutablePath()).parent_path() /
           "content" / PathFromUtf8<std::filesystem::path>(name))
              .generic_u8string();
      return std::string(text.begin(), text.end());
    };
    const std::string engine = content("engine");
    const std::string base = content("editor_base");
    // The base pack depends on the engine pack.
    const std::array<std::string_view, 2> packs = {engine, base};
    MOSAIC_TRY(assets_.MountPackSet(packs));
    MOSAIC_TRY_ASSIGN(theme_, ThemeService::Create(assets_, options_.theme));

    MOSAIC_TRY_ASSIGN(device_, rhi::RhiDevice::Create({.presentation_window = host.GetWindow(),
                                                       .validation = options_.gpu_validation,
                                                       .app_name = "ShellRenderCheck"}));
    MOSAIC_TRY(render_.Initialize(*device_, {.width = host.FrameState().window_width,
                                             .height = host.FrameState().window_height,
                                             .vsync = options_.vsync}));
    const rhi::Format format = render_.SwapchainFormat();
    MOSAIC_TRY_ASSIGN(passes_, ShellPasses::Create(*device_, assets_, format));
    const auto copy_pipeline = [&](gfx::FullscreenBlendMode blend) {
      return gfx::ShaderPipeline::CreateFullscreen(
          *device_, assets_,
          {.vertex_spv = "shaders/shell_copy.vertex.spv",
           .fragment_spv = "shaders/shell_copy.fragment.spv",
           .color_format = format,
           .blend_mode = blend,
           .block_sizes = {.push_constants = sizeof(CopyPush)}});
    };
    MOSAIC_TRY_ASSIGN(composite_, copy_pipeline(gfx::FullscreenBlendMode::Replace));
    MOSAIC_TRY_ASSIGN(overlay_, copy_pipeline(gfx::FullscreenBlendMode::AlphaBlend));
    MOSAIC_TRY_ASSIGN(sampler_,
                      device_->CreateSampler({.filter = rhi::FilterMode::BILINEAR,
                                              .address_u = rhi::TextureAddressMode::CLAMP,
                                              .address_v = rhi::TextureAddressMode::CLAMP,
                                              .address_w = rhi::TextureAddressMode::CLAMP}));
    MOSAIC_TRY_ASSIGN(sampler_slot_, device_->GetBindlessIndex(sampler_));

    MOSAIC_TRY_ASSIGN(gfx::StagingUploader uploader, gfx::StagingUploader::Create(*device_));
    MOSAIC_TRY_ASSIGN(rhi::CommandEncoder encoder,
                      device_->BeginCommands(rhi::QueueType::Graphics));
    MOSAIC_TRY_ASSIGN(pattern_,
                      gfx::UploadTexture2D(*device_, uploader, encoder, kWidth, kHeight, Pattern(),
                                           rhi::Format::R8G8B8A8_UNORM, false));
    MOSAIC_TRY(uploader.Submit(*device_, std::move(encoder)));
    render_.WaitIdle(*device_);
    std::printf("swapchain format %u, window %ux%u\n", static_cast<u32>(format),
                host.FrameState().window_width, host.FrameState().window_height);
    return {};
  }

  void Resize(u32 width, u32 height) {
    if (render_.IsReady()) {
      if (auto resized = render_.Resize(*device_, width, height); !resized)
        std::fprintf(stderr, "resize failed: %s\n", resized.error().message.c_str());
    }
  }

  void Render(RuntimeHost &host, const RuntimeFrameState &state) {
    if (auto drawn = Draw(state); !drawn) {
      std::fprintf(stderr, "frame failed: %s\n", drawn.error().message.c_str());
      host.RequestExit(1);
    }
  }

  void Shutdown(RuntimeHost &host) {
    if (!device_)
      return;
    render_.WaitIdle(*device_);
    if (auto written = screenshot.Finish(); !written) {
      std::fprintf(stderr, "screenshot failed: %s\n", written.error().message.c_str());
      host.RequestExit(1);
    }
    std::printf("%llu frames drawn\n", static_cast<unsigned long long>(frames_));
    for (const auto &[name, timing] : timings_) {
      std::printf("gpu %-20s %.4f ms mean of %u\n", name.c_str(),
                  timing.total_ms / static_cast<f64>(timing.count), timing.count);
    }
    composite_.Destroy(*device_);
    overlay_.Destroy(*device_);
    gfx::DestroyTexture2D(*device_, pattern_);
    if (sampler_)
      (void)device_->Destroy(sampler_);
    passes_.Destroy();
    render_.Destroy(*device_);
    device_.reset();
  }

private:
  struct Timing {
    f64 total_ms = 0.0;
    u32 count = 0u;
  };

  [[nodiscard]] VoidResult Draw(const RuntimeFrameState &state) {
    MOSAIC_TRY_ASSIGN(gfx::FrameBuilder frame, render_.BeginFrame(*device_));
    if (frame.IsSkipped())
      return {};
    const ThemeTokens &theme = theme_->Current();
    const rhi::Format format = frame.SwapchainFormat();
    const std::array<u32, 2> size = options_.size_cycle
                                        ? kCycleSizes[state.frame_index % kCycleSizes.size()]
                                        : std::array<u32, 2>{kWidth, kHeight};
    const gfx::GraphHandle scene = frame.Target("CheckScene", format, size[0], size[1]);
    passes_.AddBackdrop(frame, {.target = scene,
                                .backdrop = &theme.backdrop,
                                .focus = options_.focus,
                                .light_phase = options_.light_phase,
                                .opaque_target = !options_.translucent});
    if (!options_.size_cycle && options_.pattern)
      AddDraw(frame, "CheckPattern", overlay_, {}, scene, 0u);
    const gfx::GraphHandle blurred = passes_.AddBlur(
        frame, scene, options_.radius.value_or(theme.glass_overlays.blur_radius_px));

    const gfx::GraphHandle picture =
        frame.Target("CheckPicture", format, kWidth, kHeight,
                     rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                         rhi::TextureUsage::TransferSource);
    // The blurred picture shifted right by half, so that the right half shows the blurred left one.
    u32 left = 0u;
    if (!options_.size_cycle) {
      passes_.AddCopy(frame, scene, picture);
      left = kWidth / 2u + 8u;
    }
    if (options_.pattern)
      AddDraw(frame, "CheckComposite", composite_, blurred, picture, left);
    const gfx::GraphHandle screen = frame.ImportSwapchain();
    AddDraw(frame, "CheckPresent", composite_, picture, screen, 0u);
    screenshot.AddToGraph(*device_, frame, picture, state.frame_index);
    MOSAIC_TRY(render_.EndFrame(*device_, frame));

    // The first frames create resources and pipelines.
    if (++frames_ > 30u) {
      for (const rhi::GpuPassTiming &timing : render_.LastGpuTimings()) {
        Timing &sum = timings_[timing.name];
        sum.total_ms += timing.gpu_ms;
        ++sum.count;
      }
    }
    return {};
  }

  /// Draws `source`, or the pattern when it is invalid, over `target` with the viewport shifted
  /// right by `left` pixels.
  void AddDraw(gfx::FrameBuilder &frame, std::string_view name, const gfx::ShaderPipeline &pipeline,
               gfx::GraphHandle source, gfx::GraphHandle target, u32 left) {
    const std::array<u32, 2> extent = frame.Extent(target);
    // What the draw does not cover, or blends over, has to be kept.
    const bool keep = !source || left != 0u;
    gfx::PassBuilder pass = frame.AddPass(name);
    if (source)
      pass.Read(source);
    pass.Write(target, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
        .Execute([this, &pipeline, source, target, extent, left,
                  keep](gfx::RenderPassCtx &ctx) -> VoidResult {
          const std::array colors = {rhi::RenderingAttachment{
              .texture = ctx.Texture(target),
              .load = keep ? rhi::LoadOp::LOAD : rhi::LoadOp::DONT_CARE,
              .store = rhi::StoreOp::STORE,
          }};
          MOSAIC_TRY_ASSIGN(
              auto rendering,
              rhi::RenderScope::Begin(ctx.encoder,
                                      {.width = extent[0], .height = extent[1], .colors = colors}));
          MOSAIC_TRY(
              ctx.encoder.SetViewport({static_cast<f32>(left), 0.0f, static_cast<f32>(extent[0]),
                                       static_cast<f32>(extent[1])}));
          MOSAIC_TRY(ctx.encoder.SetScissor({static_cast<i32>(left), 0, extent[0], extent[1]}));
          MOSAIC_TRY(ctx.encoder.BindPipeline(pipeline.Handle()));
          MOSAIC_TRY(gfx::PushConstants(
              ctx.encoder,
              CopyPush{.source = source ? ctx.BindlessSlot(source) : pattern_.bindless_slot,
                       .source_sampler = sampler_slot_}));
          MOSAIC_TRY(ctx.encoder.Draw(3u));
          return rendering.End();
        });
  }

  Options options_;
  Assets assets_{};
  std::unique_ptr<ThemeService> theme_{};
  std::unique_ptr<rhi::RhiDevice> device_{};
  gfx::RenderContext render_{};
  ShellPasses passes_{};
  gfx::ShaderPipeline composite_{};
  gfx::ShaderPipeline overlay_{};
  gfx::GpuTexture2D pattern_{};
  rhi::SamplerHandle sampler_{};
  u32 sampler_slot_ = 0u;
  u64 frames_ = 0u;
  std::map<std::string, Timing> timings_{};
};

int Run(int argc, const char *const *argv) {
  const auto fail = [](const Error &error) {
    std::fprintf(stderr, "%s\n", error.message.c_str());
    return 1;
  };
  auto options = ParseOptions(argc, argv);
  if (!options)
    return fail(options.error());
  Check check(std::move(*options));
  if (auto parsed = check.screenshot.ParseArgs(argc, argv); !parsed)
    return fail(parsed.error());

  RuntimeHostConfig config;
  config.title = "Shell render check";
  config.width = kWidth;
  config.height = kHeight;
  config.max_frames = 300u;
  config.fixed_frame_time = check.screenshot.Requested();
  config.app_config.app_name = "ShellRenderCheck";

  RuntimeHostCallbacks callbacks;
  callbacks.on_init = [&check](RuntimeHost &host) { return check.Init(host); };
  callbacks.on_resize = [&check](RuntimeHost &, u32 width, u32 height) {
    check.Resize(width, height);
  };
  callbacks.on_render = [&check](RuntimeHost &host, const RuntimeFrameState &state) {
    check.Render(host, state);
  };
  callbacks.on_shutdown = [&check](RuntimeHost &host) { check.Shutdown(host); };

  RuntimeHost host;
  if (auto run = host.Run(config, std::move(callbacks), argc, argv); !run)
    return fail(run.error());
  return host.ExitCode();
}

} // namespace
} // namespace mosaic::editor

int main(int argc, char **argv) { return mosaic::editor::Run(argc, argv); }
