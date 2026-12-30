#include <mosaic/gfx/frame_capture.hpp>

#include <charconv>
#include <cstddef>
#include <cstring>
#include <span>
#include <system_error>
#include <utility>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <mosaic/platform/filesystem.hpp>

#include "gfx_log.hpp"

namespace mosaic::gfx {

namespace {

/* Wider than Vulkan needs; it matches the strictest buffer row alignment of other APIs, so the
 * unpacking below is always exercised. */
constexpr u64 kRowAlignment = 256u;
constexpr u32 kBytesPerTexel = 4u;

[[nodiscard]] bool IsBgra(rhi::Format format) noexcept {
  return format == rhi::Format::B8G8R8A8_UNORM || format == rhi::Format::B8G8R8A8_UNORM_SRGB;
}

[[nodiscard]] bool IsCapturable(rhi::Format format) noexcept {
  return IsBgra(format) || format == rhi::Format::R8G8B8A8_UNORM ||
         format == rhi::Format::R8G8B8A8_UNORM_SRGB;
}

void AppendBytes(void *context, void *data, int size) {
  auto &out = *static_cast<std::vector<std::byte> *>(context);
  const auto *bytes = static_cast<const std::byte *>(data);
  out.insert(out.end(), bytes, bytes + size);
}

[[nodiscard]] Error BadArgument(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

} /* namespace */

Result<std::vector<u8>> ToRgba8(const CapturedImage &image) {
  const u64 size = u64{image.width} * image.height * kBytesPerTexel;
  if (!IsCapturable(image.format) || size == 0u || image.pixels.size() != size) {
    return std::unexpected(BadArgument("Captured image is empty or not an 8-bit RGBA/BGRA image"));
  }
  std::vector<u8> out = image.pixels;
  if (IsBgra(image.format)) {
    for (size_t i = 0u; i < out.size(); i += kBytesPerTexel) {
      std::swap(out[i], out[i + 2u]);
    }
  }
  return out;
}

VoidResult WritePng(PathArg path, const CapturedImage &image, bool opaque) {
  auto rgba = ToRgba8(image);
  if (!rgba) {
    return std::unexpected(rgba.error());
  }
  if (opaque) {
    for (size_t i = 3u; i < rgba->size(); i += kBytesPerTexel) {
      (*rgba)[i] = 255u;
    }
  }
  std::vector<std::byte> encoded;
  const int width = static_cast<int>(image.width);
  if (stbi_write_png_to_func(AppendBytes, &encoded, width, static_cast<int>(image.height),
                             static_cast<int>(kBytesPerTexel), rgba->data(),
                             width * static_cast<int>(kBytesPerTexel)) == 0) {
    return std::unexpected(Error{ErrorCategory::IoFailure, "PNG encoding failed"});
  }
  return platform::fs::WriteFile(path, encoded);
}

VoidResult FrameCapture::Prepare(rhi::RhiDevice &device, rhi::Format format, u32 width,
                                 u32 height) {
  if (Pending()) {
    return std::unexpected(BadArgument("FrameCapture: the previous capture has not been read"));
  }
  if (!IsCapturable(format) || width == 0u || height == 0u) {
    return std::unexpected(
        BadArgument("FrameCapture: the source must be a non-empty 8-bit RGBA/BGRA texture"));
  }
  Destroy();
  row_pitch_ = (u64{width} * kBytesPerTexel + kRowAlignment - 1u) / kRowAlignment * kRowAlignment;
  auto buffer = device.CreateBuffer({.size = row_pitch_ * height,
                                     .usage = rhi::BufferUsage::TransferDestination,
                                     .memory = rhi::MemoryAccess::Readback,
                                     .debug_name = "FrameCaptureReadback"});
  if (!buffer) {
    return std::unexpected(buffer.error());
  }
  device_ = &device;
  buffer_ = *buffer;
  format_ = format;
  width_ = width;
  height_ = height;
  return {};
}

VoidResult FrameCapture::Copy(rhi::CommandEncoder &encoder, rhi::TextureHandle texture) const {
  MOSAIC_TRY(encoder.CopyTextureToBuffer(
      texture, rhi::ImageLayout::TransferSource, buffer_,
      {.texture = {.width = width_, .height = height_}, .row_pitch = row_pitch_}));
  return encoder.Barrier(rhi::BufferBarrier{
      .buffer = buffer_,
      .before = {rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite},
      .after = {rhi::PipelineStage::Host, rhi::AccessFlags::HostRead},
  });
}

VoidResult FrameCapture::AddToGraph(rhi::RhiDevice &device, FrameBuilder &frame,
                                    GraphHandle source) {
  const auto extent = frame.Extent(source);
  if (frame.SampleCount(source) != 1u) {
    return std::unexpected(BadArgument("FrameCapture: resolve a multisampled source first"));
  }
  MOSAIC_TRY(Prepare(device, frame.TextureFormat(source), extent[0], extent[1]));
  const GraphHandle readback =
      frame.ImportBuffer("FrameCaptureReadback", buffer_, row_pitch_ * height_);
  frame.AddPass("FrameCapture")
      .Read(source, rhi::ImageLayout::TransferSource, rhi::PipelineStage::Transfer,
            rhi::AccessFlags::TransferRead)
      .WriteBuffer(readback, rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferWrite)
      .SideEffect()
      .Execute([this, source](RenderPassCtx &ctx) -> VoidResult {
        return Copy(ctx.encoder, ctx.Texture(source));
      });
  frame.OnSubmitted([this](rhi::TimelinePoint point) { Submitted(point); });
  return {};
}

VoidResult FrameCapture::Record(rhi::RhiDevice &device, rhi::CommandEncoder &encoder,
                                rhi::TextureHandle texture, rhi::ImageLayout layout,
                                rhi::Format format, u32 width, u32 height) {
  MOSAIC_TRY(Prepare(device, format, width, height));
  const rhi::BarrierScope any{rhi::PipelineStage::AllCommands,
                              rhi::AccessFlags::MemoryRead | rhi::AccessFlags::MemoryWrite};
  const rhi::BarrierScope copy{rhi::PipelineStage::Transfer, rhi::AccessFlags::TransferRead};
  MOSAIC_TRY(encoder.Barrier(rhi::TextureBarrier{.texture = texture,
                                                 .before = any,
                                                 .after = copy,
                                                 .old_layout = layout,
                                                 .new_layout = rhi::ImageLayout::TransferSource}));
  MOSAIC_TRY(Copy(encoder, texture));
  return encoder.Barrier(rhi::TextureBarrier{.texture = texture,
                                             .before = copy,
                                             .after = any,
                                             .old_layout = rhi::ImageLayout::TransferSource,
                                             .new_layout = layout});
}

Result<CapturedImage> FrameCapture::Collect() {
  MOSAIC_TRY(device_->InvalidateMappedBuffer(buffer_));
  const auto mapped = device_->MapBuffer(buffer_);
  if (!mapped) {
    return std::unexpected(mapped.error());
  }
  CapturedImage image{.format = format_, .width = width_, .height = height_};
  const size_t row = size_t{width_} * kBytesPerTexel;
  image.pixels.resize(row * height_);
  for (u32 y = 0u; y < height_; ++y) {
    std::memcpy(image.pixels.data() + y * row, mapped->data() + y * row_pitch_, row);
  }
  Destroy();
  return image;
}

Result<std::optional<CapturedImage>> FrameCapture::TryRead() {
  if (!Pending()) {
    return std::optional<CapturedImage>{};
  }
  const auto done = device_->Wait(*submitted_, 0u);
  if (!done) {
    return std::unexpected(done.error());
  }
  if (!*done) {
    return std::optional<CapturedImage>{};
  }
  auto image = Collect();
  if (!image) {
    return std::unexpected(image.error());
  }
  return std::optional<CapturedImage>{std::move(*image)};
}

Result<CapturedImage> FrameCapture::Read() {
  if (!Pending()) {
    return std::unexpected(BadArgument("FrameCapture: no capture was submitted"));
  }
  const auto done = device_->Wait(*submitted_);
  if (!done) {
    return std::unexpected(done.error());
  }
  if (!*done) {
    return std::unexpected(Error{ErrorCategory::DeviceFailure, "FrameCapture: GPU wait timed out"});
  }
  return Collect();
}

void FrameCapture::Destroy() noexcept {
  if (device_ != nullptr && buffer_) {
    (void)device_->Destroy(buffer_);
  }
  device_ = nullptr;
  buffer_ = {};
  submitted_.reset();
}

VoidResult ScreenshotOption::ParseArgs(int argc, const char *const *argv) {
  constexpr std::string_view kPath = "--screenshot";
  constexpr std::string_view kFrame = "--screenshot-frame";
  bool frame_given = false;
  for (int i = 0; i < argc; ++i) {
    if (argv == nullptr || argv[i] == nullptr) {
      continue;
    }
    const std::string_view arg(argv[i]);
    const size_t equals = arg.find('=');
    const std::string_view flag = arg.substr(0u, equals);
    if (flag != kPath && flag != kFrame) {
      continue;
    }
    std::string_view value;
    if (equals != std::string_view::npos) {
      value = arg.substr(equals + 1u);
    } else if (i + 1 < argc && argv[i + 1] != nullptr &&
               !std::string_view(argv[i + 1]).starts_with("--")) {
      value = argv[++i];
    }
    if (value.empty()) {
      return std::unexpected(BadArgument(std::string(flag) + " requires a value"));
    }
    if (flag == kPath) {
      path_ = value;
      continue;
    }
    u64 frame = 0u;
    const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), frame);
    if (ec != std::errc{} || end != value.data() + value.size()) {
      return std::unexpected(BadArgument("--screenshot-frame expects a non-negative integer"));
    }
    frame_ = frame;
    frame_given = true;
  }
  if (frame_given && path_.empty()) {
    return std::unexpected(BadArgument("--screenshot-frame needs --screenshot <path>"));
  }
  return {};
}

void ScreenshotOption::AddToGraph(rhi::RhiDevice &device, FrameBuilder &frame, GraphHandle source,
                                  u64 frame_index) {
  if (auto written = Poll(); !written) {
    frame.Fail(written.error());
    return;
  }
  if (Due(frame_index)) {
    if (auto added = capture_.AddToGraph(device, frame, source); !added) {
      frame.Fail(added.error());
    }
  }
}

VoidResult ScreenshotOption::Record(rhi::RhiDevice &device, rhi::CommandEncoder &encoder,
                                    rhi::TextureHandle texture, rhi::ImageLayout layout,
                                    rhi::Format format, u32 width, u32 height, u64 frame_index) {
  if (!Due(frame_index)) {
    return {};
  }
  MOSAIC_TRY(capture_.Record(device, encoder, texture, layout, format, width, height));
  recorded_ = true;
  return {};
}

void ScreenshotOption::Submitted(rhi::TimelinePoint point) noexcept {
  if (recorded_) {
    recorded_ = false;
    capture_.Submitted(point);
  }
}

VoidResult ScreenshotOption::Write(const CapturedImage &image) {
  MOSAIC_TRY(WritePng(path_, image));
  written_ = true;
  MOSAIC_LOG_INFO(logcat::LogRender, "Screenshot written to '{}' ({}x{})", path_, image.width,
                  image.height);
  return {};
}

VoidResult ScreenshotOption::Poll() {
  auto image = capture_.TryRead();
  if (!image) {
    return std::unexpected(image.error());
  }
  return image->has_value() ? Write(**image) : VoidResult{};
}

VoidResult ScreenshotOption::Finish() {
  VoidResult result{};
  if (capture_.Pending()) {
    auto image = capture_.Read();
    result = image ? Write(*image) : VoidResult{std::unexpected(image.error())};
  } else if (Requested() && !written_) {
    result = std::unexpected(Error{ErrorCategory::InvalidArgument,
                                   "Screenshot frame " + std::to_string(frame_) +
                                       " was never rendered; run more frames than that"});
  }
  capture_.Destroy();
  return result;
}

} /* namespace mosaic::gfx */
