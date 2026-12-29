#include <doctest.h>

#include <mosaic/platform/events.hpp>
#include <mosaic/platform/input.hpp>

using namespace mosaic;

TEST_CASE("Platform IME composition and raw key/wheel accessors bypass capture") {
  input::internal::ResetState();
  input::ClearTextInput();
  input::ClearTextComposition();
  input::ClearRawKeyEvents();
  input::SetCaptureKeyboard(false);
  input::SetCaptureMouse(false);

  /* IME composition updates active state and clears cleanly. */
  CHECK_FALSE(input::GetTextComposition().active);
  input::internal::ProcessTextEditing("nihon", 0, 5);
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

  input::internal::ProcessKey(input::Keys::A, true);
  input::internal::ProcessRawKeyEvent(input::Keys::A, true, false);
  input::internal::ProcessRawKeyEvent(input::Keys::A, true, true);
  input::internal::ProcessButton(input::Buttons::Left, true);
  input::internal::ProcessMouseWheel(120);
  input::internal::ProcessMouseHWheel(-120);
  input::internal::ProcessTextInput(U'a');
  CHECK(input::DrainTextInput().size() == 1u);

  CHECK_FALSE(input::IsKeyDown(input::Keys::A));
  CHECK(input::IsKeyHeldRaw(input::Keys::A));
  CHECK(input::IsKeyPressedRaw(input::Keys::A));
  CHECK_FALSE(input::IsButtonDown(input::Buttons::Left));
  CHECK(input::IsButtonPressedRaw(input::Buttons::Left));
  CHECK(input::GetMouseWheelDelta() == 0);
  CHECK(input::GetMouseWheelDeltaRaw() == 120);
  CHECK(input::GetMouseHWheelDelta() == 0);
  CHECK(input::GetMouseHWheelDeltaRaw() == -120);

  const auto raw_events = input::DrainRawKeyEvents();
  REQUIRE(raw_events.size() == 2u);
  CHECK(raw_events[0].key == input::Keys::A);
  CHECK(raw_events[0].pressed);
  CHECK_FALSE(raw_events[0].repeat);
  CHECK(raw_events[1].repeat);

  /* Next frame Update rolls key state and clears raw key events, text + wheel deltas. */
  input::Update();
  CHECK(input::DrainTextInput().empty());
  CHECK(input::DrainRawKeyEvents().empty());
  CHECK(input::GetMouseWheelDeltaRaw() == 0);
  CHECK(input::GetMouseHWheelDeltaRaw() == 0);

  input::SetCaptureKeyboard(false);
  input::SetCaptureMouse(false);
  input::internal::ResetState();
}
