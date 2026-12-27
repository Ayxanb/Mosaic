#include <mosaic/platform/gamepad.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/platform/platform.hpp>
#include <mosaic/platform/window.hpp>

#include <cstring>
#include <vector>

/* Zero-GUI headless stubs for window, input, and gamepad when
   MOSAIC_ENABLE_GFX=OFF. Keeps headless binaries 100% free of SDL3/Win32 GUI. */

namespace mosaic::window {

WindowHandle Open(const Desc &) { return {}; }
void Close(WindowHandle) {}
bool IsAlive(WindowHandle) { return false; }

void *GetNativeHandle(WindowHandle) { return nullptr; }
bool IsTransparent(WindowHandle) { return false; }
f32 GetContentScale(WindowHandle) { return 1.0f; }
u32 GetWidth(WindowHandle) { return 0; }
u32 GetHeight(WindowHandle) { return 0; }
bool IsFocused(WindowHandle) { return false; }
bool IsMinimized(WindowHandle) { return false; }
bool IsFullscreen(WindowHandle) { return false; }

void GetSize(WindowHandle, u32 *w, u32 *h) {
  if (w)
    *w = 0;
  if (h)
    *h = 0;
}
void GetPosition(WindowHandle, i32 *x, i32 *y) {
  if (x)
    *x = 0;
  if (y)
    *y = 0;
}

void SetTitle(WindowHandle, std::string_view) {}
void SetSize(WindowHandle, u32, u32) {}
void SetPosition(WindowHandle, i32, i32) {}

WindowHandle GetPrimary() { return {}; }
WindowHandle GetFocused() { return {}; }
void PollEvents() {}

HookId AddMessageHook(MessageHookFn) { return 0; }
void RemoveMessageHook(HookId) {}

bool SetBackdropEffect(WindowHandle, BackdropEffect, bool) { return false; }
bool SetHitTestCallback(WindowHandle, HitTestFn) { return false; }

bool SetTextInput(WindowHandle, bool) { return false; }
bool SetTextInputArea(WindowHandle, i32, i32, u32, u32) { return false; }
void RequestClose(WindowHandle) {}
void Minimize(WindowHandle) {}
void Maximize(WindowHandle) {}
void Restore(WindowHandle) {}
bool IsMaximized(WindowHandle) { return false; }

std::span<const char *const> GetRequiredSurfaceExtensions() { return {}; }
bool CreateNativeSurface(void *, void *, void *) { return false; }

} /* namespace mosaic::window */

namespace mosaic::input {

namespace {
bool g_capture_keyboard = false;
bool g_capture_mouse = false;
bool g_capture_gamepad = false;
bool g_cursor_locked = false;
std::vector<u32> g_text_queue;
TextComposition g_text_composition{};
std::vector<RawKeyEvent> g_raw_key_events;
} /* namespace */

void SetCaptureKeyboard(bool capture) { g_capture_keyboard = capture; }
void SetCaptureMouse(bool capture) { g_capture_mouse = capture; }
bool IsKeyboardCaptured() { return g_capture_keyboard; }
bool IsMouseCaptured() { return g_capture_mouse; }
void SetCaptureGamepad(bool capture) { g_capture_gamepad = capture; }
bool IsGamepadCaptured() { return g_capture_gamepad; }
std::span<const u32> DrainTextInput() { return g_text_queue; }
void ClearTextInput() { g_text_queue.clear(); }
const TextComposition &GetTextComposition() { return g_text_composition; }
void ClearTextComposition() { g_text_composition = {}; }
std::span<const RawKeyEvent> DrainRawKeyEvents() { return g_raw_key_events; }
void ClearRawKeyEvents() { g_raw_key_events.clear(); }
void SetCursorVisible(bool) {}
void SetCursorShape(CursorShape) {}
void SetCursorLocked(bool locked) { g_cursor_locked = locked; }
bool IsCursorLocked() { return g_cursor_locked; }
std::string GetClipboardText() { return {}; }
void SetClipboardText(std::string_view) {}

void Update() {
  platform::InputState &in = platform::g_platform_state.input;
  std::memcpy(in.keys_prev, in.keys_cur, sizeof(in.keys_cur));
  std::memcpy(in.btns_prev, in.btns_cur, sizeof(in.btns_cur));
  in.prev_mouse_x = in.mouse_x;
  in.prev_mouse_y = in.mouse_y;
  in.mouse_dx = 0.0f;
  in.mouse_dy = 0.0f;
  in.wheel_delta = 0;
  in.hwheel_delta = 0;
  g_raw_key_events.clear();
}

namespace internal {
void ProcessKey(Keys key, bool pressed) {
  const u32 k = static_cast<u32>(key);
  if (k < platform::KEY_COUNT)
    platform::g_platform_state.input.keys_cur[k] = pressed;
}
void ProcessButton(Buttons btn, bool pressed) {
  const u32 b = static_cast<u32>(btn);
  if (b < platform::BUTTON_COUNT)
    platform::g_platform_state.input.btns_cur[b] = pressed;
}
void ProcessMouseMove(i32 x, i32 y) {
  platform::g_platform_state.input.mouse_x = x;
  platform::g_platform_state.input.mouse_y = y;
}
void ProcessMouseDeltaF(f32 dx, f32 dy) {
  platform::g_platform_state.input.mouse_dx += dx;
  platform::g_platform_state.input.mouse_dy += dy;
}
void ProcessMouseWheel(i32 delta) { platform::g_platform_state.input.wheel_delta += delta; }
void ProcessMouseHWheel(i32 delta) { platform::g_platform_state.input.hwheel_delta += delta; }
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
  platform::InputState &in = platform::g_platform_state.input;
  std::memset(in.keys_cur, 0, sizeof(in.keys_cur));
  std::memset(in.btns_cur, 0, sizeof(in.btns_cur));
  in.mouse_dx = 0.0f;
  in.mouse_dy = 0.0f;
  in.wheel_delta = 0;
  in.hwheel_delta = 0;
}
} /* namespace internal */

void UpdateGamepads() {}
bool GamepadConnected(u32) { return false; }
bool GamepadButtonDown(u32, GamepadButton) { return false; }
bool GamepadButtonPressed(u32, GamepadButton) { return false; }
bool GamepadButtonReleased(u32, GamepadButton) { return false; }
f32 RawGamepadAxisValue(u32, GamepadAxis) { return 0.0f; }
f32 GamepadAxisValue(u32, GamepadAxis) { return 0.0f; }
bool GamepadRumble(u32, f32, f32, u32) { return false; }
bool GamepadRumbleTriggers(u32, f32, f32, u32) { return false; }
u32 PrimaryGamepad() { return 0; }

} /* namespace mosaic::input */
