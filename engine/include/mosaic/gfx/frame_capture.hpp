#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/base/path_arg.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::gfx {

/// A texture read back to the CPU: tightly packed rows of 4-byte texels, top row first, in the
/// channel order and encoding of format.
struct CapturedImage {
  rhi::Format format = rhi::Format::UNKNOWN;
  u32 width = 0u;
  u32 height = 0u;
  std::vector<u8> pixels{};
};

/// RGBA8 copy of an R8G8B8A8 or B8G8R8A8 image. The bytes keep their encoding: sRGB data (both
/// _SRGB formats and display-referred UNORM output) stays sRGB, which is what PNG stores.
[[nodiscard]] MOSAIC_GFX_API Result<std::vector<u8>> ToRgba8(const CapturedImage &image);

/// Writes image as an RGBA PNG, creating parent directories. opaque forces alpha to 255, since the
/// alpha of a presented image carries no meaning.
[[nodiscard]] MOSAIC_GFX_API VoidResult WritePng(PathArg path, const CapturedImage &image,
                                                 bool opaque = true);

/// Copies one color texture into a host-visible buffer as part of a frame and hands the pixels out
/// once the GPU is done, without stalling unless Read() is called. One capture is in flight at a
/// time. The source needs TextureUsage::TransferSource (swapchain images have it where the surface
/// allows), one sample and a 4-byte color format. Must not move while a capture is pending, and
/// must be destroyed before its device.
class MOSAIC_GFX_API FrameCapture {
public:
  FrameCapture() = default;
  FrameCapture(const FrameCapture &) = delete;
  FrameCapture &operator=(const FrameCapture &) = delete;
  FrameCapture(FrameCapture &&) = delete;
  FrameCapture &operator=(FrameCapture &&) = delete;
  ~FrameCapture() noexcept { Destroy(); }

  /// Adds a pass copying source as it is after every pass added so far. Call it last.
  [[nodiscard]] VoidResult AddToGraph(rhi::RhiDevice &device, FrameBuilder &frame,
                                      GraphHandle source);

  /// For code that records its own commands: copies texture, which is in layout and is returned to
  /// it. Follow the submission with Submitted().
  [[nodiscard]] VoidResult Record(rhi::RhiDevice &device, rhi::CommandEncoder &encoder,
                                  rhi::TextureHandle texture, rhi::ImageLayout layout,
                                  rhi::Format format, u32 width, u32 height);
  void Submitted(rhi::TimelinePoint point) noexcept { submitted_ = point; }

  /// True between the submission of a capture and its read back.
  [[nodiscard]] bool Pending() const noexcept { return submitted_.has_value(); }

  /// The pixels of a submitted capture, or nothing while the GPU still works on it. A successful
  /// read releases the buffer.
  [[nodiscard]] Result<std::optional<CapturedImage>> TryRead();
  /// Blocks until the submitted capture is done.
  [[nodiscard]] Result<CapturedImage> Read();

  void Destroy() noexcept;

private:
  [[nodiscard]] VoidResult Prepare(rhi::RhiDevice &device, rhi::Format format, u32 width,
                                   u32 height);
  [[nodiscard]] VoidResult Copy(rhi::CommandEncoder &encoder, rhi::TextureHandle texture) const;
  [[nodiscard]] Result<CapturedImage> Collect();

  rhi::RhiDevice *device_ = nullptr;
  rhi::BufferHandle buffer_{};
  rhi::Format format_ = rhi::Format::UNKNOWN;
  u32 width_ = 0u;
  u32 height_ = 0u;
  u64 row_pitch_ = 0u;
  std::optional<rhi::TimelinePoint> submitted_{};
};

/// The `--screenshot <path>` and `--screenshot-frame <n>` options of the graphical samples: one PNG
/// of the first frame whose index is at least n. Pair it with RuntimeHostConfig::fixed_frame_time
/// so that frame n always shows the same thing. Call Finish() before destroying the device.
class MOSAIC_GFX_API ScreenshotOption {
public:
  static constexpr u64 kDefaultFrame = 60u;

  /// Ignores unknown arguments. Fails on a missing or malformed value, and on --screenshot-frame
  /// without --screenshot.
  [[nodiscard]] VoidResult ParseArgs(int argc, const char *const *argv);

  [[nodiscard]] bool Requested() const noexcept { return !path_.empty(); }
  [[nodiscard]] const std::string &Path() const noexcept { return path_; }
  [[nodiscard]] u64 Frame() const noexcept { return frame_; }
  [[nodiscard]] bool Written() const noexcept { return written_; }

  /// Call once per frame, after the last pass. Captures source when the frame is due and writes the
  /// file once the GPU is done. A failure fails the frame.
  void AddToGraph(rhi::RhiDevice &device, FrameBuilder &frame, GraphHandle source, u64 frame_index);

  /// The same for code that records its own commands; see FrameCapture::Record. Call Submitted
  /// after submitting and Poll once per frame.
  [[nodiscard]] VoidResult Record(rhi::RhiDevice &device, rhi::CommandEncoder &encoder,
                                  rhi::TextureHandle texture, rhi::ImageLayout layout,
                                  rhi::Format format, u32 width, u32 height, u64 frame_index);
  void Submitted(rhi::TimelinePoint point) noexcept;

  /// Writes the file if a capture is ready.
  [[nodiscard]] VoidResult Poll();
  /// Waits for and writes a pending capture and releases GPU resources. Fails when a screenshot was
  /// requested but its frame was never rendered.
  [[nodiscard]] VoidResult Finish();

private:
  [[nodiscard]] bool Due(u64 frame_index) const noexcept {
    return Requested() && !written_ && !capture_.Pending() && frame_index >= frame_;
  }
  [[nodiscard]] VoidResult Write(const CapturedImage &image);

  std::string path_{};
  u64 frame_ = kDefaultFrame;
  bool written_ = false;
  bool recorded_ = false;
  FrameCapture capture_{};
};

} // namespace mosaic::gfx
