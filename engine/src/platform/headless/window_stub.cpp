#include <mosaic/platform/gamepad.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/platform/window.hpp>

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
bool SetFullscreen(WindowHandle, bool) { return false; }
void Minimize(WindowHandle) {}
void Maximize(WindowHandle) {}
void Restore(WindowHandle) {}
bool IsMaximized(WindowHandle) { return false; }
bool ShowError(std::string_view, std::string_view) { return false; }

} /* namespace mosaic::window */

namespace mosaic::input {

namespace {
bool g_cursor_locked = false;
} /* namespace */

void SetCursorVisible(bool) {}
void SetCursorShape(CursorShape) {}
void SetCursorLocked(bool locked) { g_cursor_locked = locked; }
bool IsCursorLocked() { return g_cursor_locked; }
std::string GetClipboardText() { return {}; }
void SetClipboardText(std::string_view) {}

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
