#pragma once

#include <span>
#include <string>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/platform/keycodes.hpp>
#include <mosaic/platform/platform.hpp>

namespace mosaic::input {

enum class Buttons : u8 {
  Left,
  Right,
  Middle,
  X1, // side button 1 (back)
  X2, // side button 2 (forward)
  MAX_BUTTONS,
};

static_assert((u32)Buttons::MAX_BUTTONS == platform::BUTTON_COUNT,
              "Buttons::MAX_BUTTONS must match platform::BUTTON_COUNT.");

/// While captured, the Is/Was key and button queries report nothing to callers but state is still
/// tracked. Lets a UI layer claim input.
MOSAIC_PLATFORM_API void SetCaptureKeyboard(bool capture);
MOSAIC_PLATFORM_API void SetCaptureMouse(bool capture);
MOSAIC_PLATFORM_API bool IsKeyboardCaptured();
MOSAIC_PLATFORM_API bool IsMouseCaptured();
/// ActionMap reads no gamepad while this is set. The Gamepad* functions keep reporting the devices,
/// so the capturing layer can navigate with them.
MOSAIC_PLATFORM_API void SetCaptureGamepad(bool capture);
MOSAIC_PLATFORM_API bool IsGamepadCaptured();

/// UTF-32 codepoints typed since the last Update or ClearTextInput. The view is valid until the
/// next event pump, Update or clear.
[[nodiscard]] MOSAIC_PLATFORM_API std::span<const u32> GetTextInput();
[[deprecated("use GetTextInput")]] inline std::span<const u32> DrainTextInput() {
  return GetTextInput();
}
MOSAIC_PLATFORM_API void ClearTextInput();

/// Active IME pre-edit composition state (empty and inactive when not composing).
struct TextComposition {
  std::string text;
  i32 start = 0;
  i32 length = 0;
  bool active = false;
};
MOSAIC_PLATFORM_API const TextComposition &GetTextComposition();
MOSAIC_PLATFORM_API void ClearTextComposition();

/// Capture-bypassing discrete key event (including OS key repeats) for UI navigation/editing.
struct RawKeyEvent {
  Keys key = Keys::MAX_KEYS;
  bool pressed = false;
  bool repeat = false;
};
/// Key events since the last Update or ClearRawKeyEvents. The view is valid as for GetTextInput.
[[nodiscard]] MOSAIC_PLATFORM_API std::span<const RawKeyEvent> GetRawKeyEvents();
[[deprecated("use GetRawKeyEvents")]] inline std::span<const RawKeyEvent> DrainRawKeyEvents() {
  return GetRawKeyEvents();
}
MOSAIC_PLATFORM_API void ClearRawKeyEvents();

enum class CursorShape : u8 {
  Arrow,
  IBeam,
  Hand,
  Crosshair,
  ResizeNS,
  ResizeEW,
  ResizeNESW,
  ResizeNWSE,
  ResizeAll,
  NotAllowed,
};
MOSAIC_PLATFORM_API void SetCursorVisible(bool visible);
MOSAIC_PLATFORM_API void SetCursorShape(CursorShape);

/// Relative mouse mode with a hidden cursor, for mouse-look; suspended while the window is
/// unfocused.
MOSAIC_PLATFORM_API void SetCursorLocked(bool locked);
MOSAIC_PLATFORM_API bool IsCursorLocked();

MOSAIC_PLATFORM_API std::string GetClipboardText();
MOSAIC_PLATFORM_API void SetClipboardText(std::string_view);

/// Rolls current state into previous and zeroes per-frame deltas. Call once per frame before
/// polling events; the runtime host does.
MOSAIC_PLATFORM_API void Update();

/// Raw, capture-bypassing accessors. UI code that needs to peek "is the key actually down right
/// now, regardless of capture?" can call IsKeyHeldRaw.
MOSAIC_INLINE bool IsKeyHeldRaw(Keys key) {
  const u32 idx = static_cast<u32>(key);
  return idx < platform::KEY_COUNT && platform::g_platform_state.input.keys_cur[idx];
}
MOSAIC_INLINE bool IsKeyPressedRaw(Keys key) {
  const u32 idx = static_cast<u32>(key);
  return idx < platform::KEY_COUNT && platform::g_platform_state.input.keys_cur[idx] &&
         !platform::g_platform_state.input.keys_prev[idx];
}
MOSAIC_INLINE bool IsKeyReleasedRaw(Keys key) {
  const u32 idx = static_cast<u32>(key);
  return idx < platform::KEY_COUNT && !platform::g_platform_state.input.keys_cur[idx] &&
         platform::g_platform_state.input.keys_prev[idx];
}
MOSAIC_INLINE bool IsButtonHeldRaw(Buttons b) {
  const u32 idx = static_cast<u32>(b);
  return idx < platform::BUTTON_COUNT && platform::g_platform_state.input.btns_cur[idx];
}
MOSAIC_INLINE bool IsButtonPressedRaw(Buttons b) {
  const u32 idx = static_cast<u32>(b);
  return idx < platform::BUTTON_COUNT && platform::g_platform_state.input.btns_cur[idx] &&
         !platform::g_platform_state.input.btns_prev[idx];
}
MOSAIC_INLINE bool IsButtonReleasedRaw(Buttons b) {
  const u32 idx = static_cast<u32>(b);
  return idx < platform::BUTTON_COUNT && !platform::g_platform_state.input.btns_cur[idx] &&
         platform::g_platform_state.input.btns_prev[idx];
}
MOSAIC_INLINE i32 GetMouseWheelDeltaRaw() { return platform::g_platform_state.input.wheel_delta; }
MOSAIC_INLINE i32 GetMouseHWheelDeltaRaw() { return platform::g_platform_state.input.hwheel_delta; }

/// Capture-aware accessors. Return false when keyboard/mouse is captured.
MOSAIC_INLINE bool IsKeyDown(Keys key) {
  const u32 idx = static_cast<u32>(key);
  return idx < platform::KEY_COUNT && !IsKeyboardCaptured() &&
         platform::g_platform_state.input.keys_cur[idx];
}
MOSAIC_INLINE bool IsKeyUp(Keys key) {
  const u32 idx = static_cast<u32>(key);
  return idx >= platform::KEY_COUNT || IsKeyboardCaptured() ||
         !platform::g_platform_state.input.keys_cur[idx];
}
MOSAIC_INLINE bool WasKeyDown(Keys key) {
  const u32 idx = static_cast<u32>(key);
  return idx < platform::KEY_COUNT && !IsKeyboardCaptured() &&
         platform::g_platform_state.input.keys_prev[idx];
}
MOSAIC_INLINE bool WasKeyUp(Keys key) {
  const u32 idx = static_cast<u32>(key);
  return idx >= platform::KEY_COUNT || IsKeyboardCaptured() ||
         !platform::g_platform_state.input.keys_prev[idx];
}
MOSAIC_INLINE bool IsKeyPressed(Keys key) { return IsKeyDown(key) && !WasKeyDown(key); }
MOSAIC_INLINE bool IsKeyReleased(Keys key) { return !IsKeyDown(key) && WasKeyDown(key); }

MOSAIC_INLINE bool IsButtonDown(Buttons b) {
  const u32 idx = static_cast<u32>(b);
  return idx < platform::BUTTON_COUNT && !IsMouseCaptured() &&
         platform::g_platform_state.input.btns_cur[idx];
}
MOSAIC_INLINE bool IsButtonUp(Buttons b) {
  const u32 idx = static_cast<u32>(b);
  return idx >= platform::BUTTON_COUNT || IsMouseCaptured() ||
         !platform::g_platform_state.input.btns_cur[idx];
}
MOSAIC_INLINE bool WasButtonDown(Buttons b) {
  const u32 idx = static_cast<u32>(b);
  return idx < platform::BUTTON_COUNT && !IsMouseCaptured() &&
         platform::g_platform_state.input.btns_prev[idx];
}
MOSAIC_INLINE bool WasButtonUp(Buttons b) {
  const u32 idx = static_cast<u32>(b);
  return idx >= platform::BUTTON_COUNT || IsMouseCaptured() ||
         !platform::g_platform_state.input.btns_prev[idx];
}
MOSAIC_INLINE bool IsButtonPressed(Buttons b) { return IsButtonDown(b) && !WasButtonDown(b); }
MOSAIC_INLINE bool IsButtonReleased(Buttons b) { return !IsButtonDown(b) && WasButtonDown(b); }

MOSAIC_INLINE void GetMousePosition(i32 *x, i32 *y) {
  if (!MOSAIC_VERIFY(x && y, "GetMousePosition: parameters must not be null."))
    return;
  *x = platform::g_platform_state.input.mouse_x;
  *y = platform::g_platform_state.input.mouse_y;
}

[[deprecated("keep the result of GetMousePosition from the frame before")]] MOSAIC_INLINE void
GetPreviousMousePosition(i32 *x, i32 *y) {
  if (!MOSAIC_VERIFY(x && y, "GetPreviousMousePosition: parameters must not be null."))
    return;
  *x = platform::g_platform_state.input.prev_mouse_x;
  *y = platform::g_platform_state.input.prev_mouse_y;
}

/// Movement delta since the previous frame (current - previous position). Capture-agnostic -
/// callers checking capture should do so themselves.
[[deprecated("use GetMouseDeltaF, which follows mouse capture")]] MOSAIC_INLINE void
GetMouseDelta(i32 *dx, i32 *dy) {
  if (!MOSAIC_VERIFY(dx && dy, "GetMouseDelta: parameters must not be null."))
    return;
  *dx = platform::g_platform_state.input.mouse_x - platform::g_platform_state.input.prev_mouse_x;
  *dy = platform::g_platform_state.input.mouse_y - platform::g_platform_state.input.prev_mouse_y;
}

/// Sub-pixel relative mouse delta accumulated since the previous Update(). Returns (0, 0) when the
/// mouse is captured by UI and the cursor is not locked; returns full float deltas when the cursor
/// is locked or uncaptured.
MOSAIC_INLINE void GetMouseDeltaF(f32 *dx, f32 *dy) {
  if (!MOSAIC_VERIFY(dx && dy, "GetMouseDeltaF: parameters must not be null."))
    return;
  if (IsMouseCaptured() && !IsCursorLocked()) {
    *dx = 0.0f;
    *dy = 0.0f;
    return;
  }
  *dx = platform::g_platform_state.input.mouse_dx;
  *dy = platform::g_platform_state.input.mouse_dy;
}

/// Scroll delta accumulated since last Update() - positive = up, negative = down. Returns 0 when
/// the mouse is captured by the UI layer.
MOSAIC_INLINE i32 GetMouseWheelDelta() {
  return IsMouseCaptured() ? 0 : platform::g_platform_state.input.wheel_delta;
}

/// Horizontal scroll delta (tilted wheel or touchpad side-scroll). Positive = right, negative =
/// left. Returns 0 when mouse is captured.
MOSAIC_INLINE i32 GetMouseHWheelDelta() {
  return IsMouseCaptured() ? 0 : platform::g_platform_state.input.hwheel_delta;
}

/// How the window backend, RuntimeHost and tests feed input.
namespace detail {
MOSAIC_PLATFORM_API void ProcessKey(Keys key, bool pressed);
MOSAIC_PLATFORM_API void ProcessButton(Buttons btn, bool pressed);
MOSAIC_PLATFORM_API void ProcessMouseMove(i32 x, i32 y);
MOSAIC_PLATFORM_API void ProcessMouseDeltaF(f32 dx, f32 dy);
MOSAIC_PLATFORM_API void ProcessMouseWheel(i32 delta);
MOSAIC_PLATFORM_API void ProcessMouseHWheel(i32 delta);
MOSAIC_PLATFORM_API void ProcessTextInput(u32 codepoint);
MOSAIC_PLATFORM_API void ProcessTextEditing(std::string_view text, i32 start, i32 length);
MOSAIC_PLATFORM_API void ProcessRawKeyEvent(Keys key, bool pressed, bool repeat);
/// Zeroes all key and button state - call on focus loss so held keys don't stay "down" while the
/// engine window is inactive.
MOSAIC_PLATFORM_API void ResetState();
} // namespace detail

} // namespace mosaic::input
