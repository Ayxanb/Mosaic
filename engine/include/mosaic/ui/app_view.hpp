#pragma once

#include <mosaic/base/defines.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/ui/layout.hpp>

namespace mosaic::ui {

/// What the user sees of the App's world and does in it, in the same terms whether it fills a
/// window of its own or is shown in an editor's viewport. The module "mosaic.ui" puts one on the
/// App, and whoever shows the world steps it once a frame. Main thread only.
struct AppView {
  /// Of the picture, in pixels; zero while the world is not shown.
  glm::vec2 size_px = {0.0f, 0.0f};
  /// The pointer, from the top left corner of the picture. It goes on outside of it.
  glm::vec2 mouse_px = {0.0f, 0.0f};
  /// Whether the pointer is over the picture with nothing in front.
  bool mouse_inside = false;
  /// Whether the left button went down over the picture and is still held. The UI then follows the
  /// pointer anywhere, so that a slider can be dragged past the edge.
  bool mouse_held = false;
  /// What the UI of the world did this frame. Leave a click or a key alone when
  /// want_capture_mouse or want_capture_keyboard says that the UI took it.
  UIFrameResult ui{};
};

/// Where the world is shown this frame and which input reaches it.
struct AppViewInput {
  glm::vec2 size_px = {0.0f, 0.0f};
  glm::vec2 mouse_px = {0.0f, 0.0f}; ///< From the top left corner of the picture.
  bool mouse = true;                 ///< Nothing in front of the picture takes the pointer.
  bool keyboard = true;
};

/// Updates `view` and steps the UI of `world` with the keys, buttons, wheel and text of the
/// platform, whether or not another layer has captured them: `input` says what reaches the world.
/// Call it once a frame after events were polled. An empty size only clears `view`.
MOSAIC_UI_API void StepAppView(ecs::World &world, AppView &view, const AppViewInput &input);

} // namespace mosaic::ui
