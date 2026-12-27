#pragma once

#include <memory>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/platform/window.hpp>

namespace mosaic::editor {

/// Feeds the current ImGui context from mosaic::window, mosaic::events and mosaic::input: size,
/// time, mouse, keys, text, clipboard, cursor shape and focus. Main thread only.
class ImGuiPlatform {
public:
  ImGuiPlatform() noexcept;
  ImGuiPlatform(ImGuiPlatform &&) noexcept;
  ImGuiPlatform &operator=(ImGuiPlatform &&) noexcept;
  ~ImGuiPlatform();

  /// Needs a current ImGui context and an initialized event bus.
  [[nodiscard]] static Result<ImGuiPlatform> Create(window::WindowHandle window);
  void Destroy() noexcept;
  [[nodiscard]] bool IsValid() const noexcept { return impl_ != nullptr; }

  /// Call right before ImGui::NewFrame. `width` and `height` are the frame's size in pixels, which
  /// is also ImGui's coordinate space; scaling happens through the style, not
  /// DisplayFramebufferScale.
  void NewFrame(u32 width, u32 height, f32 delta_seconds);
  /// Call after ImGui::Render. Applies the cursor shape and passes ImGui's capture wishes on to
  /// mosaic::input, so that editor cameras and game input do not react to clicks on UI.
  void EndFrame();

  /// Lets input through to mosaic::input although the mouse is over a window, for a viewport that
  /// is itself an ImGui window. Holds until the next EndFrame.
  void AllowInputThrough(bool mouse, bool keyboard) noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace mosaic::editor
