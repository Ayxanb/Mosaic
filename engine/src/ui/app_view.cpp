#include <mosaic/ui/app_view.hpp>

#include <limits>

#include <mosaic/platform/input.hpp>

namespace mosaic::ui {

namespace {

/* The platform counts the wheel in 1/120 of a notch. */
constexpr f32 kScrollPixelsPerNotch = 48.0f;
constexpr f32 kWheelNotch = 120.0f;
/* Where no widget is. */
constexpr f32 kNowhere = std::numeric_limits<f32>::lowest();

} /* namespace */

void StepAppView(ecs::World &world, AppView &view, const AppViewInput &input) {
  const bool was_held = view.mouse_held;
  view = {};
  if (input.size_px.x <= 0.0f || input.size_px.y <= 0.0f) {
    return;
  }
  view.size_px = input.size_px;
  view.mouse_px = input.mouse_px;
  view.mouse_inside = input.mouse && HitTestRect(input.mouse_px.x, input.mouse_px.y, 0.0f, 0.0f,
                                                 input.size_px.x, input.size_px.y);

  const bool down = input::IsButtonHeldRaw(input::Buttons::Left);
  view.mouse_held =
      down && (was_held || (view.mouse_inside && input::IsButtonPressedRaw(input::Buttons::Left)));

  const bool follows = view.mouse_inside || view.mouse_held;
  UIFrameInput frame{.viewport_px = input.size_px,
                     .mouse_px = follows ? input.mouse_px : glm::vec2(kNowhere),
                     .mouse_down = down,
                     .scroll_step_px = kScrollPixelsPerNotch / kWheelNotch};
  if (view.mouse_inside) {
    frame.wheel_delta = input::GetMouseWheelDeltaRaw();
    frame.hwheel_delta = input::GetMouseHWheelDeltaRaw();
  }
  if (input.keyboard) {
    frame.shift_held = input::IsKeyHeldRaw(input::Keys::Shift);
    frame.key_events = input::DrainRawKeyEvents();
    frame.text_codepoints = input::DrainTextInput();
    frame.composition = &input::GetTextComposition();
  }
  view.ui = StepUI(world, frame);
}

} /* namespace mosaic::ui */
