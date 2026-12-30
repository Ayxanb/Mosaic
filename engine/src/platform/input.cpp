#include <mosaic/platform/input.hpp>

#include <cstring>
#include <vector>

#include "platform_state.hpp"

namespace mosaic::platform {

PlatformState g_platform_state{};

MOSAIC_ALLOW_DEPRECATED_BEGIN
PlatformState &detail::State() noexcept { return g_platform_state; }
MOSAIC_ALLOW_DEPRECATED_END

} /* namespace mosaic::platform */

namespace mosaic::input {

namespace {
bool g_capture_keyboard = false;
bool g_capture_mouse = false;
bool g_capture_gamepad = false;
std::vector<u32> g_text_queue;
TextComposition g_text_composition{};
std::vector<RawKeyEvent> g_raw_key_events;

platform::InputState &State() noexcept { return platform::detail::State().input; }

bool IsSet(const bool (&keys)[platform::KEY_COUNT], Keys key) noexcept {
  const u32 index = static_cast<u32>(key);
  return index < platform::KEY_COUNT && keys[index];
}

bool IsSet(const bool (&buttons)[platform::BUTTON_COUNT], Buttons button) noexcept {
  const u32 index = static_cast<u32>(button);
  return index < platform::BUTTON_COUNT && buttons[index];
}
} /* namespace */

void SetCaptureKeyboard(bool capture) { g_capture_keyboard = capture; }
void SetCaptureMouse(bool capture) { g_capture_mouse = capture; }
bool IsKeyboardCaptured() { return g_capture_keyboard; }
bool IsMouseCaptured() { return g_capture_mouse; }
void SetCaptureGamepad(bool capture) { g_capture_gamepad = capture; }
bool IsGamepadCaptured() { return g_capture_gamepad; }

std::span<const u32> GetTextInput() { return g_text_queue; }
void ClearTextInput() { g_text_queue.clear(); }
const TextComposition &GetTextComposition() { return g_text_composition; }
void ClearTextComposition() { g_text_composition = {}; }
std::span<const RawKeyEvent> GetRawKeyEvents() { return g_raw_key_events; }
void ClearRawKeyEvents() { g_raw_key_events.clear(); }

void Update() {
  platform::InputState &in = State();
  std::memcpy(in.keys_prev, in.keys_cur, sizeof(in.keys_cur));
  std::memcpy(in.btns_prev, in.btns_cur, sizeof(in.btns_cur));
  in.prev_mouse_x = in.mouse_x;
  in.prev_mouse_y = in.mouse_y;
  in.mouse_dx = 0.0f;
  in.mouse_dy = 0.0f;
  in.wheel_delta = 0;
  in.hwheel_delta = 0;
  g_raw_key_events.clear();
  g_text_queue.clear();
}

bool IsKeyHeldRaw(Keys key) { return IsSet(State().keys_cur, key); }
bool IsKeyPressedRaw(Keys key) {
  return IsSet(State().keys_cur, key) && !IsSet(State().keys_prev, key);
}
bool IsKeyReleasedRaw(Keys key) {
  return !IsSet(State().keys_cur, key) && IsSet(State().keys_prev, key);
}
bool IsButtonHeldRaw(Buttons b) { return IsSet(State().btns_cur, b); }
bool IsButtonPressedRaw(Buttons b) {
  return IsSet(State().btns_cur, b) && !IsSet(State().btns_prev, b);
}
bool IsButtonReleasedRaw(Buttons b) {
  return !IsSet(State().btns_cur, b) && IsSet(State().btns_prev, b);
}
i32 GetMouseWheelDeltaRaw() { return State().wheel_delta; }
i32 GetMouseHWheelDeltaRaw() { return State().hwheel_delta; }

bool IsKeyDown(Keys key) { return !g_capture_keyboard && IsSet(State().keys_cur, key); }
bool WasKeyDown(Keys key) { return !g_capture_keyboard && IsSet(State().keys_prev, key); }
bool IsButtonDown(Buttons b) { return !g_capture_mouse && IsSet(State().btns_cur, b); }
bool WasButtonDown(Buttons b) { return !g_capture_mouse && IsSet(State().btns_prev, b); }

void GetMousePosition(i32 *x, i32 *y) {
  if (!MOSAIC_VERIFY(x && y, "GetMousePosition: parameters must not be null."))
    return;
  *x = State().mouse_x;
  *y = State().mouse_y;
}

void GetPreviousMousePosition(i32 *x, i32 *y) {
  if (!MOSAIC_VERIFY(x && y, "GetPreviousMousePosition: parameters must not be null."))
    return;
  *x = State().prev_mouse_x;
  *y = State().prev_mouse_y;
}

void GetMouseDelta(i32 *dx, i32 *dy) {
  if (!MOSAIC_VERIFY(dx && dy, "GetMouseDelta: parameters must not be null."))
    return;
  *dx = State().mouse_x - State().prev_mouse_x;
  *dy = State().mouse_y - State().prev_mouse_y;
}

void GetMouseDeltaF(f32 *dx, f32 *dy) {
  if (!MOSAIC_VERIFY(dx && dy, "GetMouseDeltaF: parameters must not be null."))
    return;
  const bool hidden = IsMouseCaptured() && !IsCursorLocked();
  *dx = hidden ? 0.0f : State().mouse_dx;
  *dy = hidden ? 0.0f : State().mouse_dy;
}

i32 GetMouseWheelDelta() { return g_capture_mouse ? 0 : State().wheel_delta; }
i32 GetMouseHWheelDelta() { return g_capture_mouse ? 0 : State().hwheel_delta; }

namespace detail {

void ProcessKey(Keys key, bool pressed) {
  const u32 k = static_cast<u32>(key);
  if (k < platform::KEY_COUNT)
    State().keys_cur[k] = pressed;
}

void ProcessButton(Buttons btn, bool pressed) {
  const u32 b = static_cast<u32>(btn);
  if (b < platform::BUTTON_COUNT)
    State().btns_cur[b] = pressed;
}

void ProcessMouseMove(i32 x, i32 y) {
  State().mouse_x = x;
  State().mouse_y = y;
}

void ProcessMouseDeltaF(f32 dx, f32 dy) {
  SetMouseDeltaF(State().mouse_dx + dx, State().mouse_dy + dy);
}

void SetMouseDeltaF(f32 dx, f32 dy) {
  State().mouse_dx = dx;
  State().mouse_dy = dy;
}

void ProcessMouseWheel(i32 delta) { State().wheel_delta += delta; }
void ProcessMouseHWheel(i32 delta) { State().hwheel_delta += delta; }
void ProcessTextInput(u32 codepoint) { g_text_queue.push_back(codepoint); }

void ProcessTextEditing(std::string_view text, i32 start, i32 length) {
  g_text_composition.text.assign(text.data(), text.size());
  g_text_composition.start = start;
  g_text_composition.length = length;
  g_text_composition.active = !g_text_composition.text.empty();
}

void ProcessRawKeyEvent(Keys key, bool pressed, bool repeat) {
  g_raw_key_events.push_back(RawKeyEvent{.key = key, .pressed = pressed, .repeat = repeat});
}

void ResetState() {
  platform::InputState &in = State();
  std::memset(in.keys_cur, 0, sizeof(in.keys_cur));
  std::memset(in.btns_cur, 0, sizeof(in.btns_cur));
  in.mouse_dx = 0.0f;
  in.mouse_dy = 0.0f;
  in.wheel_delta = 0;
  in.hwheel_delta = 0;
}

} /* namespace detail */

} /* namespace mosaic::input */
