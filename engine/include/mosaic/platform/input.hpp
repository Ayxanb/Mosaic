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
[[nodiscard]] MOSAIC_PLATFORM_API bool IsKeyHeldRaw(Keys key);
[[nodiscard]] MOSAIC_PLATFORM_API bool IsKeyPressedRaw(Keys key);
[[nodiscard]] MOSAIC_PLATFORM_API bool IsKeyReleasedRaw(Keys key);
[[nodiscard]] MOSAIC_PLATFORM_API bool IsButtonHeldRaw(Buttons b);
[[nodiscard]] MOSAIC_PLATFORM_API bool IsButtonPressedRaw(Buttons b);
[[nodiscard]] MOSAIC_PLATFORM_API bool IsButtonReleasedRaw(Buttons b);
[[nodiscard]] MOSAIC_PLATFORM_API i32 GetMouseWheelDeltaRaw();
[[nodiscard]] MOSAIC_PLATFORM_API i32 GetMouseHWheelDeltaRaw();

/// Capture-aware accessors: while the keyboard or mouse is captured, everything is up.
[[nodiscard]] MOSAIC_PLATFORM_API bool IsKeyDown(Keys key);
[[nodiscard]] MOSAIC_PLATFORM_API bool WasKeyDown(Keys key);
[[nodiscard]] inline bool IsKeyUp(Keys key) { return !IsKeyDown(key); }
[[nodiscard]] inline bool WasKeyUp(Keys key) { return !WasKeyDown(key); }
[[nodiscard]] inline bool IsKeyPressed(Keys key) { return IsKeyDown(key) && !WasKeyDown(key); }
[[nodiscard]] inline bool IsKeyReleased(Keys key) { return !IsKeyDown(key) && WasKeyDown(key); }

[[nodiscard]] MOSAIC_PLATFORM_API bool IsButtonDown(Buttons b);
[[nodiscard]] MOSAIC_PLATFORM_API bool WasButtonDown(Buttons b);
[[nodiscard]] inline bool IsButtonUp(Buttons b) { return !IsButtonDown(b); }
[[nodiscard]] inline bool WasButtonUp(Buttons b) { return !WasButtonDown(b); }
[[nodiscard]] inline bool IsButtonPressed(Buttons b) {
  return IsButtonDown(b) && !WasButtonDown(b);
}
[[nodiscard]] inline bool IsButtonReleased(Buttons b) {
  return !IsButtonDown(b) && WasButtonDown(b);
}

/// Pointer position in window pixels, whether or not the mouse is captured.
MOSAIC_PLATFORM_API void GetMousePosition(i32 *x, i32 *y);

[[deprecated("keep the result of GetMousePosition from the frame before")]] MOSAIC_PLATFORM_API void
GetPreviousMousePosition(i32 *x, i32 *y);

/// Movement since the previous frame, whether or not the mouse is captured.
[[deprecated("use GetMouseDeltaF, which follows mouse capture")]] MOSAIC_PLATFORM_API void
GetMouseDelta(i32 *dx, i32 *dy);

/// Sub-pixel relative mouse delta accumulated since the previous Update(). Returns (0, 0) when the
/// mouse is captured by UI and the cursor is not locked; returns full float deltas when the cursor
/// is locked or uncaptured.
MOSAIC_PLATFORM_API void GetMouseDeltaF(f32 *dx, f32 *dy);

/// Scroll delta accumulated since last Update() - positive = up, negative = down. Returns 0 when
/// the mouse is captured by the UI layer.
[[nodiscard]] MOSAIC_PLATFORM_API i32 GetMouseWheelDelta();

/// Horizontal scroll delta (tilted wheel or touchpad side-scroll). Positive = right, negative =
/// left. Returns 0 when mouse is captured.
[[nodiscard]] MOSAIC_PLATFORM_API i32 GetMouseHWheelDelta();

/// How the window backend, RuntimeHost and tests feed input.
namespace detail {
MOSAIC_PLATFORM_API void ProcessKey(Keys key, bool pressed);
MOSAIC_PLATFORM_API void ProcessButton(Buttons btn, bool pressed);
MOSAIC_PLATFORM_API void ProcessMouseMove(i32 x, i32 y);
MOSAIC_PLATFORM_API void ProcessMouseDeltaF(f32 dx, f32 dy);
MOSAIC_PLATFORM_API void SetMouseDeltaF(f32 dx, f32 dy);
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
