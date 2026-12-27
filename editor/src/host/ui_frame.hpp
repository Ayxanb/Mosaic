#pragma once

#include <span>
#include <vector>

#include <imgui.h>

#include <mosaic/base/defines.hpp>
#include <mosaic/gfx/render_context.hpp>

namespace mosaic {
class App;
} // namespace mosaic

namespace mosaic::editor {

/// Passed to everything that draws UI. Lives for one frame, between BeginFrame and EndFrame of the
/// window's RenderContext, so callers may add passes to Graph() while they lay out.
class UiFrame {
public:
  UiFrame(App &app, gfx::FrameBuilder &graph, f32 delta_seconds) noexcept
      : app_(app), graph_(graph), delta_seconds_(delta_seconds) {}
  UiFrame(const UiFrame &) = delete;
  UiFrame &operator=(const UiFrame &) = delete;

  [[nodiscard]] App &GetApp() const noexcept { return app_; }
  [[nodiscard]] gfx::FrameBuilder &Graph() const noexcept { return graph_; }
  /// Wall-clock seconds since the previous frame.
  [[nodiscard]] f32 DeltaSeconds() const noexcept { return delta_seconds_; }

  /// The id to draw a graph texture with this frame. The UI pass declares a read of every texture
  /// passed here, so its writers run first. Returns ImTextureID_Invalid for an invalid handle.
  [[nodiscard]] ImTextureID Texture(gfx::GraphHandle handle);
  /// The graph textures the UI samples this frame, each once.
  [[nodiscard]] std::span<const gfx::GraphHandle> Sampled() const noexcept { return sampled_; }

  /// Lets game input pass through ImGui for the rest of this frame (e.g. while playing in the
  /// viewport).
  void AllowGameInput(bool mouse, bool keyboard) noexcept {
    allow_game_mouse_ = allow_game_mouse_ || mouse;
    allow_game_keyboard_ = allow_game_keyboard_ || keyboard;
  }
  [[nodiscard]] bool AllowGameMouse() const noexcept { return allow_game_mouse_; }
  [[nodiscard]] bool AllowGameKeyboard() const noexcept { return allow_game_keyboard_; }

private:
  App &app_;
  gfx::FrameBuilder &graph_;
  f32 delta_seconds_ = 0.0f;
  std::vector<gfx::GraphHandle> sampled_{};
  bool allow_game_mouse_ = false;
  bool allow_game_keyboard_ = false;
};

} // namespace mosaic::editor
