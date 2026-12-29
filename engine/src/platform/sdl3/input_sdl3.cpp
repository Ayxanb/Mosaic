#include <mosaic/platform/input.hpp>

#include <SDL3/SDL.h>

#include <cstring>
#include <vector>

namespace mosaic::input {

namespace {
bool g_capture_keyboard = false;
bool g_capture_mouse = false;
bool g_capture_gamepad = false;
bool g_cursor_visible = true;
bool g_cursor_locked = false;
std::vector<u32> g_text_queue;
TextComposition g_text_composition{};
std::vector<RawKeyEvent> g_raw_key_events;
SDL_Cursor *g_cursors[10] = {};

SDL_SystemCursor ToSdlCursor(CursorShape s) noexcept {
  switch (s) {
  case CursorShape::Arrow:
    return SDL_SYSTEM_CURSOR_DEFAULT;
  case CursorShape::IBeam:
    return SDL_SYSTEM_CURSOR_TEXT;
  case CursorShape::Hand:
    return SDL_SYSTEM_CURSOR_POINTER;
  case CursorShape::Crosshair:
    return SDL_SYSTEM_CURSOR_CROSSHAIR;
  case CursorShape::ResizeNS:
    return SDL_SYSTEM_CURSOR_NS_RESIZE;
  case CursorShape::ResizeEW:
    return SDL_SYSTEM_CURSOR_EW_RESIZE;
  case CursorShape::ResizeNESW:
    return SDL_SYSTEM_CURSOR_NESW_RESIZE;
  case CursorShape::ResizeNWSE:
    return SDL_SYSTEM_CURSOR_NWSE_RESIZE;
  case CursorShape::ResizeAll:
    return SDL_SYSTEM_CURSOR_MOVE;
  case CursorShape::NotAllowed:
    return SDL_SYSTEM_CURSOR_NOT_ALLOWED;
  }
  return SDL_SYSTEM_CURSOR_DEFAULT;
}
} /* namespace */

namespace internal {
void ShutdownCursors() {
  SDL_SetCursor(SDL_GetDefaultCursor());
  for (auto &cursor : g_cursors) {
    if (cursor)
      SDL_DestroyCursor(cursor);
    cursor = nullptr;
  }
  g_cursor_visible = true;
  g_cursor_locked = false;
  g_capture_keyboard = g_capture_mouse = g_capture_gamepad = false;
  g_text_queue.clear();
  g_text_composition = {};
  g_raw_key_events.clear();
}

void ApplyRelativeMouseLock(void *sdl_window, bool locked) {
  if (auto *win = static_cast<SDL_Window *>(sdl_window)) {
    (void)SDL_SetWindowRelativeMouseMode(win, locked);
  }
}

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

void SetCursorVisible(bool visible) {
  if (visible == g_cursor_visible)
    return;
  g_cursor_visible = visible;
  if (visible)
    SDL_ShowCursor();
  else
    SDL_HideCursor();
}

void SetCursorShape(CursorShape s) {
  const u32 idx = static_cast<u32>(s);
  if (idx >= 10)
    return;
  if (!g_cursors[idx])
    g_cursors[idx] = SDL_CreateSystemCursor(ToSdlCursor(s));
  if (g_cursors[idx])
    SDL_SetCursor(g_cursors[idx]);
}

void SetCursorLocked(bool locked) {
  if (locked == g_cursor_locked)
    return;
  g_cursor_locked = locked;
  if (auto *win = static_cast<SDL_Window *>(platform::g_platform_state.window.native_handle)) {
    internal::ApplyRelativeMouseLock(win, locked && platform::g_platform_state.window.focused);
  }
  SetCursorVisible(!locked);
}

bool IsCursorLocked() { return g_cursor_locked; }

std::string GetClipboardText() {
  char *text = SDL_GetClipboardText();
  if (!text)
    return {};
  std::string out(text);
  SDL_free(text);
  return out;
}

void SetClipboardText(std::string_view text) {
  std::string z(text);
  (void)SDL_SetClipboardText(z.c_str());
}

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
  g_text_queue.clear();
}

} /* namespace mosaic::input */
