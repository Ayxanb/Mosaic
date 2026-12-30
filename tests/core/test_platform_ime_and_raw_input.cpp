#include <doctest.h>

#include <mosaic/platform/events.hpp>
#include <mosaic/platform/input.hpp>

using namespace mosaic;

TEST_CASE("Platform IME composition and raw key/wheel accessors bypass capture") {
  input::detail::ResetState();
  input::ClearTextInput();
  input::ClearTextComposition();
  input::ClearRawKeyEvents();
  input::SetCaptureKeyboard(false);
  input::SetCaptureMouse(false);

  /* IME composition updates active state and clears cleanly. */
  CHECK_FALSE(input::GetTextComposition().active);
  input::detail::ProcessTextEditing("nihon", 0, 5);
  CHECK(input::GetTextComposition().active);
  CHECK(input::GetTextComposition().text == "nihon");
  CHECK(input::GetTextComposition().start == 0);
  CHECK(input::GetTextComposition().length == 5);
  input::ClearTextComposition();
  CHECK_FALSE(input::GetTextComposition().active);
  CHECK(input::GetTextComposition().text.empty());

  /* Capture blocks normal queries while raw accessors and discrete key queue stay visible. */
  input::Update();
  input::SetCaptureKeyboard(true);
  input::SetCaptureMouse(true);

  input::detail::ProcessKey(input::Keys::A, true);
  input::detail::ProcessRawKeyEvent(input::Keys::A, true, false);
  input::detail::ProcessRawKeyEvent(input::Keys::A, true, true);
  input::detail::ProcessButton(input::Buttons::Left, true);
  input::detail::ProcessMouseWheel(120);
  input::detail::ProcessMouseHWheel(-120);
  input::detail::ProcessTextInput(U'a');
  CHECK(input::GetTextInput().size() == 1u);

  CHECK_FALSE(input::IsKeyDown(input::Keys::A));
  CHECK(input::IsKeyHeldRaw(input::Keys::A));
  CHECK(input::IsKeyPressedRaw(input::Keys::A));
  CHECK_FALSE(input::IsButtonDown(input::Buttons::Left));
  CHECK(input::IsButtonPressedRaw(input::Buttons::Left));
  CHECK(input::GetMouseWheelDelta() == 0);
  CHECK(input::GetMouseWheelDeltaRaw() == 120);
  CHECK(input::GetMouseHWheelDelta() == 0);
  CHECK(input::GetMouseHWheelDeltaRaw() == -120);

  const auto raw_events = input::GetRawKeyEvents();
  REQUIRE(raw_events.size() == 2u);
  CHECK(raw_events[0].key == input::Keys::A);
  CHECK(raw_events[0].pressed);
  CHECK_FALSE(raw_events[0].repeat);
  CHECK(raw_events[1].repeat);

  /* Next frame Update rolls key state and clears raw key events, text + wheel deltas. */
  input::Update();
  CHECK(input::GetTextInput().empty());
  CHECK(input::GetRawKeyEvents().empty());
  CHECK(input::GetMouseWheelDeltaRaw() == 0);
  CHECK(input::GetMouseHWheelDeltaRaw() == 0);

  input::SetCaptureKeyboard(false);
  input::SetCaptureMouse(false);
  input::detail::ResetState();
}

TEST_CASE("Mouse accessors follow the state that the backend feeds") {
  input::detail::ResetState();
  input::Update();
  input::detail::ProcessMouseMove(12, 34);
  input::detail::ProcessMouseDeltaF(1.5f, -2.0f);
  input::detail::ProcessMouseDeltaF(0.5f, 0.0f);
  i32 x = 0;
  i32 y = 0;
  input::GetMousePosition(&x, &y);
  CHECK(x == 12);
  CHECK(y == 34);
  f32 dx = 0.0f;
  f32 dy = 0.0f;
  input::GetMouseDeltaF(&dx, &dy);
  CHECK(dx == doctest::Approx(2.0f));
  CHECK(dy == doctest::Approx(-2.0f));

  /* Captured, the mouse reports no movement and its buttons are up. */
  input::detail::ProcessButton(input::Buttons::Left, true);
  input::SetCaptureMouse(true);
  input::GetMouseDeltaF(&dx, &dy);
  CHECK(dx == 0.0f);
  CHECK(input::IsButtonUp(input::Buttons::Left));
  CHECK(input::IsButtonHeldRaw(input::Buttons::Left));
  input::SetCaptureMouse(false);
  CHECK(input::IsButtonPressed(input::Buttons::Left));

  MOSAIC_ALLOW_DEPRECATED_BEGIN
  CHECK(platform::g_platform_state.input.mouse_x == 12);
  MOSAIC_ALLOW_DEPRECATED_END
  input::detail::ResetState();
  input::Update();
  CHECK_FALSE(input::IsButtonHeldRaw(input::Buttons::Left));
}
