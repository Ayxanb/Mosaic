#pragma once

#include <mosaic/base/defines.hpp>
#include <mosaic/base/export.hpp>

namespace mosaic::rhi {

/// Zero-vendor-header dynamic RenderDoc 1.6.0 in-application capture hook. Attaches only when
/// RenderDoc is already loaded in the host process (RTLD_NOLOAD on POSIX, GetModuleHandleA on
/// Windows).
class RenderDocHook {
public:
  RenderDocHook() noexcept = default;

  /// Unattached, and every capture call a no-op, when RenderDoc is not loaded.
  [[nodiscard]] MOSAIC_RHI_API static RenderDocHook TryAttach() noexcept;
  /// Wraps a RENDERDOC_API_1_6_0 table, which must outlive the hook.
  [[nodiscard]] MOSAIC_RHI_API static RenderDocHook AttachRawApi(void *api_1_6) noexcept;

  [[nodiscard]] MOSAIC_RHI_API bool IsAttached() const noexcept;
  /// Null device and window capture whatever RenderDoc considers active. Begin returns false when
  /// unattached or a capture is already running; End returns true only when a capture was written.
  MOSAIC_RHI_API bool BeginFrameCapture(void *device = nullptr, void *window = nullptr) noexcept;
  MOSAIC_RHI_API bool EndFrameCapture(void *device = nullptr, void *window = nullptr) noexcept;
  [[nodiscard]] MOSAIC_RHI_API u64 CaptureCount() const noexcept;

private:
  explicit RenderDocHook(void *api) noexcept : api_(api) {}

  void *api_ = nullptr;
  u64 capture_count_ = 0u;
  bool capturing_ = false;
};

/// Brackets one frame capture: begins on construction (null or unattached hook is a no-op) and ends
/// on scope exit, so early returns still close the capture. Scope it around command recording,
/// submit, and present so the capture holds the GPU work.
class ScopedFrameCapture {
public:
  explicit ScopedFrameCapture(RenderDocHook *hook) noexcept
      : hook_((hook != nullptr && hook->BeginFrameCapture()) ? hook : nullptr) {}
  ~ScopedFrameCapture() noexcept {
    if (hook_ != nullptr) {
      (void)hook_->EndFrameCapture();
    }
  }
  ScopedFrameCapture(const ScopedFrameCapture &) = delete;
  ScopedFrameCapture &operator=(const ScopedFrameCapture &) = delete;

  [[nodiscard]] bool IsCapturing() const noexcept { return hook_ != nullptr; }

private:
  RenderDocHook *hook_ = nullptr;
};

} // namespace mosaic::rhi
