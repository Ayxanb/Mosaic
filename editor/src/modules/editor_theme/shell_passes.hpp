#pragma once

#include <memory>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/rhi/rhi_device.hpp>

#include "modules/editor_theme/theme_tokens.hpp"

namespace mosaic {
class Assets;
} // namespace mosaic

namespace mosaic::gfx {
class ShaderHotReloader;
} // namespace mosaic::gfx

namespace mosaic::editor {

struct ShellBackdropInput {
  gfx::GraphHandle target{};
  const ThemeTokens::Backdrop *backdrop = nullptr;
  /// 1 while the window has focus, 0 when it does not; values between blend the desaturation.
  f32 focus = 1.0f;
  /// Where the lights are on their way, 0 to 1. Their ways are closed, so 1 is 0 again.
  f32 light_phase = 0.0f;
  /// The target's alpha is not shown, as with an opaque swapchain: write alpha 1 and the full
  /// gradient instead of the premultiplied tint.
  bool opaque_target = false;
};

/// The passes under and between the UI layers: the gradient behind everything, the blur that glass
/// samples, and the copy that brings the lower layer to the screen. Follows the engine's pass
/// contract. Pass names are unique per call within a frame as long as each method is called once.
class ShellPasses {
public:
  ShellPasses() noexcept;
  ShellPasses(ShellPasses &&) noexcept;
  ShellPasses &operator=(ShellPasses &&) noexcept;
  ~ShellPasses();

  /// Loads its shaders from `assets`. Targets passed later must have `target_format`.
  [[nodiscard]] static Result<ShellPasses> Create(rhi::RhiDevice &device, const Assets &assets,
                                                  rhi::Format target_format);
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return impl_ != nullptr; }
  void AttachHotReload(gfx::ShaderHotReloader &reloader);

  /// Overwrites the whole target.
  void AddBackdrop(gfx::FrameBuilder &frame, const ShellBackdropInput &input);
  /// Blurs `source` at reduced resolution with a dual Kawase filter and returns the result, which
  /// covers the same area. `radius_px` is the approximate blur radius in source pixels; at 0 the
  /// result is a copy at full resolution.
  [[nodiscard]] gfx::GraphHandle AddBlur(gfx::FrameBuilder &frame, gfx::GraphHandle source,
                                         f32 radius_px, u32 layer_index = 0u);
  /// Overwrites `target` with `source`, which has the same size.
  void AddCopy(gfx::FrameBuilder &frame, gfx::GraphHandle source, gfx::GraphHandle target);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace mosaic::editor
