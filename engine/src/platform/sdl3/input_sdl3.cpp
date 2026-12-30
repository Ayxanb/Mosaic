#include <mosaic/platform/input.hpp>

#include <SDL3/SDL.h>

#include "platform_state.hpp"

namespace mosaic::input {

namespace {
bool g_cursor_visible = true;
bool g_cursor_locked = false;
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

namespace detail {
void ShutdownCursors() {
  SDL_SetCursor(SDL_GetDefaultCursor());
  for (auto &cursor : g_cursors) {
    if (cursor)
      SDL_DestroyCursor(cursor);
    cursor = nullptr;
  }
  g_cursor_visible = true;
  g_cursor_locked = false;
  SetCaptureKeyboard(false);
  SetCaptureMouse(false);
  SetCaptureGamepad(false);
  ClearTextInput();
  ClearTextComposition();
  ClearRawKeyEvents();
}

void ApplyRelativeMouseLock(void *sdl_window, bool locked) {
  if (auto *win = static_cast<SDL_Window *>(sdl_window)) {
    (void)SDL_SetWindowRelativeMouseMode(win, locked);
  }
}

} /* namespace detail */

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
  if (auto *win = static_cast<SDL_Window *>(platform::detail::State().window.native_handle)) {
    detail::ApplyRelativeMouseLock(win, locked && platform::detail::State().window.focused);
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

} /* namespace mosaic::input */
