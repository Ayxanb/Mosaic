#pragma once

#include <span>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/export.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/math/math.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/ui/components.hpp>

namespace mosaic::ui {

/// One step of moving through widgets without a mouse, usually from a gamepad.
enum class UINavigation : u8 {
  None,
  Up,
  Down,
  Left,
  Right,
  Activate, ///< Clicks the focused button or toggles the focused checkbox.
};

/// Headless-safe per-frame input snapshot consumed by StepUI.
struct UIFrameInput {
  glm::vec2 viewport_px = {0.0f, 0.0f};
  glm::vec2 mouse_px = {0.0f, 0.0f};
  bool mouse_down = false;
  i32 wheel_delta = 0;
  i32 hwheel_delta = 0;
  f32 scroll_step_px = 0.0f;
  bool shift_held = false;
  std::span<const input::RawKeyEvent> key_events;
  std::span<const u32> text_codepoints;
  /// Set it for one frame per press. The arrow keys, Enter and Space in key_events do the same.
  UINavigation navigate = UINavigation::None;
  const input::TextComposition *composition = nullptr;
};

/// Summary of interactions processed during one StepUI call.
struct UIFrameResult {
  u32 clicked_count = 0u;
  ecs::Entity last_clicked = ecs::InvalidEntity;
  u32 toggled_count = 0u;
  ecs::Entity last_toggled = ecs::InvalidEntity;
  u32 slider_changed_count = 0u;
  ecs::Entity last_slider_changed = ecs::InvalidEntity;
  u32 text_changed_count = 0u;
  ecs::Entity last_text_changed = ecs::InvalidEntity;
  u32 text_submitted_count = 0u;
  ecs::Entity last_text_submitted = ecs::InvalidEntity;
  ecs::Entity focused_entity = ecs::InvalidEntity;
  bool want_capture_mouse = false;
  bool want_capture_keyboard = false;
};

/// True if (mx, my) lies inside [x, x + w) x [y, y + h).
[[nodiscard]] constexpr bool HitTestRect(f32 mx, f32 my, f32 x, f32 y, f32 w, f32 h) noexcept {
  return w > 0.0f && h > 0.0f && mx >= x && mx < (x + w) && my >= y && my < (y + h);
}

/// Computes an anchored and pivoted rectangle origin inside parent_pos/parent_size.
[[nodiscard]] constexpr glm::vec2 AnchoredPos(glm::vec2 anchor, glm::vec2 pivot, glm::vec2 offset,
                                              glm::vec2 size, glm::vec2 parent_pos,
                                              glm::vec2 parent_size) noexcept {
  return parent_pos + anchor * parent_size + offset - pivot * size;
}

/// Resolves an entity's screen-space position and size from its UILayoutBoxComponent or authored
/// widget component.
[[nodiscard]] MOSAIC_UI_API bool ResolveRect(const ecs::World &world, ecs::Entity e, glm::vec2 vp,
                                             glm::vec2 &pos, glm::vec2 &sz) noexcept;

/// Pass 1 (bottom-up): measures intrinsic/desired sizes for leaf widgets and containers
/// (VBox, HBox, Grid, Scroll, Canvas) and writes UILayoutBoxComponent::measured_size.
MOSAIC_UI_API void MeasureUI(ecs::World &world, glm::vec2 viewport_px);

/// Pass 2 (top-down): arranges Canvas, root nodes, VBox, HBox, Grid, and Scroll containers into
/// UILayoutBoxComponent::computed_pos and computed_size.
MOSAIC_UI_API void ArrangeUI(ecs::World &world, glm::vec2 viewport_px);

/// Runs 2-pass MeasureUI + ArrangeUI, wheel scrolling, focus navigation, and retained controls
/// (Button, Checkbox, Slider, UTF-8 + IME TextInput). Focus moves by click, in tab order with Tab,
/// and to the nearest focusable widget in a direction with the arrow keys or
/// UIFrameInput::navigate. A focused slider or text input keeps left and right for itself.
MOSAIC_UI_API UIFrameResult StepUI(ecs::World &world, const UIFrameInput &input);

} // namespace mosaic::ui
