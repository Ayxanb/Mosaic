#include <mosaic/platform/window.hpp>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <utility>
#include <vector>

#include "platform_log.hpp"
#include <mosaic/platform/events.hpp>
#include <mosaic/platform/input.hpp>
#include <mosaic/platform/platform.hpp>

namespace mosaic::input::internal {
void ShutdownGamepads();
void ShutdownCursors();
void OnSdlGamepadAdded(u32 instance_id);
void OnSdlGamepadRemoved(u32 instance_id);
void ApplyRelativeMouseLock(void *sdl_window, bool locked);
} /* namespace mosaic::input::internal */

namespace mosaic::window {

#if defined(_WIN32)
namespace internal {
bool ApplyBackdropEffect(void *hwnd, BackdropEffect effect, bool dark);
} /* namespace internal */
#endif

namespace {

struct WindowSlot {
  u32 id = 0;
  SDL_WindowID sdl_id = 0;
  SDL_Window *sdl = nullptr;
  u32 width = 0;
  u32 height = 0;
  i32 x = 0;
  i32 y = 0;
  bool fullscreen = false;
  bool minimized = false;
  bool maximized = false;
  bool focused = false;
  bool initialized = false;
  HitTestFn hit_test{};
};

struct HookEntry {
  HookId id;
  MessageHookFn fn;
};

std::vector<WindowSlot> s_windows;
u32 s_next_id = 1;
u32 s_primary_id = 0;
u32 s_focused_id = 0;
bool s_video_inited = false;
std::vector<HookEntry> s_hooks;
HookId s_next_hook_id = 1;
f32 s_locked_mouse_frac_x = 0.0f;
f32 s_locked_mouse_frac_y = 0.0f;

bool EnsureVideoInit() {
  if (s_video_inited)
    return true;
  if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
    LOG_ERROR(::mosaic::logcat::LogWindow, "Initializing SDL video failed: {}", SDL_GetError());
    return false;
  }
  s_video_inited = true;
  return true;
}

WindowSlot *FindSlotById(u32 id) noexcept {
  if (id == 0u)
    return nullptr;
  for (WindowSlot &slot : s_windows) {
    if (slot.id == id && slot.initialized)
      return &slot;
  }
  return nullptr;
}

void MirrorPrimaryToPlatformState() {
  auto &ws = platform::g_platform_state.window;
  const WindowSlot *slot = FindSlotById(s_primary_id);
  if (!slot) {
    ws = platform::WindowState{};
    return;
  }
  ws.native_handle = slot->sdl;
  ws.width = slot->width;
  ws.height = slot->height;
  ws.x = slot->x;
  ws.y = slot->y;
  ws.fullscreen = slot->fullscreen;
  ws.minimized = slot->minimized;
  ws.focused = slot->focused;
}

/* Runs when the last window closes. */
void ShutdownVideo() {
  s_hooks.clear();
  s_primary_id = 0;
  s_focused_id = 0;
  s_locked_mouse_frac_x = 0.0f;
  s_locked_mouse_frac_y = 0.0f;
  MirrorPrimaryToPlatformState();
  input::internal::ShutdownGamepads();
  if (s_video_inited) {
    input::internal::ShutdownCursors();
    SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS);
    s_video_inited = false;
  }
}

WindowSlot *FindSlot(WindowHandle h) noexcept {
  if (!h.IsValid())
    return nullptr;
  return FindSlotById(h.index);
}

constexpr std::array<input::Keys, SDL_SCANCODE_COUNT> MakeScancodeLut() noexcept {
  std::array<input::Keys, SDL_SCANCODE_COUNT> lut{};
  lut.fill(input::Keys::MAX_KEYS);

  lut[SDL_SCANCODE_A] = input::Keys::A;
  lut[SDL_SCANCODE_B] = input::Keys::B;
  lut[SDL_SCANCODE_C] = input::Keys::C;
  lut[SDL_SCANCODE_D] = input::Keys::D;
  lut[SDL_SCANCODE_E] = input::Keys::E;
  lut[SDL_SCANCODE_F] = input::Keys::F;
  lut[SDL_SCANCODE_G] = input::Keys::G;
  lut[SDL_SCANCODE_H] = input::Keys::H;
  lut[SDL_SCANCODE_I] = input::Keys::I;
  lut[SDL_SCANCODE_J] = input::Keys::J;
  lut[SDL_SCANCODE_K] = input::Keys::K;
  lut[SDL_SCANCODE_L] = input::Keys::L;
  lut[SDL_SCANCODE_M] = input::Keys::M;
  lut[SDL_SCANCODE_N] = input::Keys::N;
  lut[SDL_SCANCODE_O] = input::Keys::O;
  lut[SDL_SCANCODE_P] = input::Keys::P;
  lut[SDL_SCANCODE_Q] = input::Keys::Q;
  lut[SDL_SCANCODE_R] = input::Keys::R;
  lut[SDL_SCANCODE_S] = input::Keys::S;
  lut[SDL_SCANCODE_T] = input::Keys::T;
  lut[SDL_SCANCODE_U] = input::Keys::U;
  lut[SDL_SCANCODE_V] = input::Keys::V;
  lut[SDL_SCANCODE_W] = input::Keys::W;
  lut[SDL_SCANCODE_X] = input::Keys::X;
  lut[SDL_SCANCODE_Y] = input::Keys::Y;
  lut[SDL_SCANCODE_Z] = input::Keys::Z;

  lut[SDL_SCANCODE_0] = input::Keys::Num0;
  lut[SDL_SCANCODE_1] = input::Keys::Num1;
  lut[SDL_SCANCODE_2] = input::Keys::Num2;
  lut[SDL_SCANCODE_3] = input::Keys::Num3;
  lut[SDL_SCANCODE_4] = input::Keys::Num4;
  lut[SDL_SCANCODE_5] = input::Keys::Num5;
  lut[SDL_SCANCODE_6] = input::Keys::Num6;
  lut[SDL_SCANCODE_7] = input::Keys::Num7;
  lut[SDL_SCANCODE_8] = input::Keys::Num8;
  lut[SDL_SCANCODE_9] = input::Keys::Num9;

  lut[SDL_SCANCODE_F1] = input::Keys::F1;
  lut[SDL_SCANCODE_F2] = input::Keys::F2;
  lut[SDL_SCANCODE_F3] = input::Keys::F3;
  lut[SDL_SCANCODE_F4] = input::Keys::F4;
  lut[SDL_SCANCODE_F5] = input::Keys::F5;
  lut[SDL_SCANCODE_F6] = input::Keys::F6;
  lut[SDL_SCANCODE_F7] = input::Keys::F7;
  lut[SDL_SCANCODE_F8] = input::Keys::F8;
  lut[SDL_SCANCODE_F9] = input::Keys::F9;
  lut[SDL_SCANCODE_F10] = input::Keys::F10;
  lut[SDL_SCANCODE_F11] = input::Keys::F11;
  lut[SDL_SCANCODE_F12] = input::Keys::F12;
  lut[SDL_SCANCODE_F13] = input::Keys::F13;
  lut[SDL_SCANCODE_F14] = input::Keys::F14;
  lut[SDL_SCANCODE_F15] = input::Keys::F15;
  lut[SDL_SCANCODE_F16] = input::Keys::F16;
  lut[SDL_SCANCODE_F17] = input::Keys::F17;
  lut[SDL_SCANCODE_F18] = input::Keys::F18;
  lut[SDL_SCANCODE_F19] = input::Keys::F19;
  lut[SDL_SCANCODE_F20] = input::Keys::F20;
  lut[SDL_SCANCODE_F21] = input::Keys::F21;
  lut[SDL_SCANCODE_F22] = input::Keys::F22;
  lut[SDL_SCANCODE_F23] = input::Keys::F23;
  lut[SDL_SCANCODE_F24] = input::Keys::F24;

  lut[SDL_SCANCODE_ESCAPE] = input::Keys::Escape;
  lut[SDL_SCANCODE_TAB] = input::Keys::Tab;
  lut[SDL_SCANCODE_CAPSLOCK] = input::Keys::CapsLock;
  lut[SDL_SCANCODE_RETURN] = input::Keys::Enter;
  lut[SDL_SCANCODE_SPACE] = input::Keys::Space;
  lut[SDL_SCANCODE_BACKSPACE] = input::Keys::Backspace;

  lut[SDL_SCANCODE_LSHIFT] = input::Keys::LShift;
  lut[SDL_SCANCODE_RSHIFT] = input::Keys::RShift;
  lut[SDL_SCANCODE_LCTRL] = input::Keys::LControl;
  lut[SDL_SCANCODE_RCTRL] = input::Keys::RControl;
  lut[SDL_SCANCODE_LALT] = input::Keys::LAlt;
  lut[SDL_SCANCODE_RALT] = input::Keys::RAlt;
  lut[SDL_SCANCODE_LGUI] = input::Keys::LWin;
  lut[SDL_SCANCODE_RGUI] = input::Keys::RWin;

  lut[SDL_SCANCODE_INSERT] = input::Keys::Insert;
  lut[SDL_SCANCODE_DELETE] = input::Keys::Delete;
  lut[SDL_SCANCODE_HOME] = input::Keys::Home;
  lut[SDL_SCANCODE_END] = input::Keys::End;
  lut[SDL_SCANCODE_PAGEUP] = input::Keys::PageUp;
  lut[SDL_SCANCODE_PAGEDOWN] = input::Keys::PageDown;

  lut[SDL_SCANCODE_LEFT] = input::Keys::Left;
  lut[SDL_SCANCODE_UP] = input::Keys::Up;
  lut[SDL_SCANCODE_RIGHT] = input::Keys::Right;
  lut[SDL_SCANCODE_DOWN] = input::Keys::Down;

  lut[SDL_SCANCODE_NUMLOCKCLEAR] = input::Keys::NumLock;
  lut[SDL_SCANCODE_SCROLLLOCK] = input::Keys::ScrollLock;

  lut[SDL_SCANCODE_KP_0] = input::Keys::Numpad0;
  lut[SDL_SCANCODE_KP_1] = input::Keys::Numpad1;
  lut[SDL_SCANCODE_KP_2] = input::Keys::Numpad2;
  lut[SDL_SCANCODE_KP_3] = input::Keys::Numpad3;
  lut[SDL_SCANCODE_KP_4] = input::Keys::Numpad4;
  lut[SDL_SCANCODE_KP_5] = input::Keys::Numpad5;
  lut[SDL_SCANCODE_KP_6] = input::Keys::Numpad6;
  lut[SDL_SCANCODE_KP_7] = input::Keys::Numpad7;
  lut[SDL_SCANCODE_KP_8] = input::Keys::Numpad8;
  lut[SDL_SCANCODE_KP_9] = input::Keys::Numpad9;
  lut[SDL_SCANCODE_KP_MULTIPLY] = input::Keys::NumpadMultiply;
  lut[SDL_SCANCODE_KP_PLUS] = input::Keys::NumpadAdd;
  lut[SDL_SCANCODE_KP_MINUS] = input::Keys::NumpadSubtract;
  lut[SDL_SCANCODE_KP_PERIOD] = input::Keys::NumpadDecimal;
  lut[SDL_SCANCODE_KP_DIVIDE] = input::Keys::NumpadDivide;
  lut[SDL_SCANCODE_KP_ENTER] = input::Keys::Enter;

  lut[SDL_SCANCODE_PRINTSCREEN] = input::Keys::PrintScreen;
  lut[SDL_SCANCODE_PAUSE] = input::Keys::Pause;
  lut[SDL_SCANCODE_APPLICATION] = input::Keys::Apps;
  lut[SDL_SCANCODE_SLEEP] = input::Keys::Sleep;

  lut[SDL_SCANCODE_SEMICOLON] = input::Keys::Semicolon;
  lut[SDL_SCANCODE_EQUALS] = input::Keys::Equals;
  lut[SDL_SCANCODE_COMMA] = input::Keys::Comma;
  lut[SDL_SCANCODE_MINUS] = input::Keys::Minus;
  lut[SDL_SCANCODE_PERIOD] = input::Keys::Period;
  lut[SDL_SCANCODE_SLASH] = input::Keys::Slash;
  lut[SDL_SCANCODE_GRAVE] = input::Keys::Grave;
  lut[SDL_SCANCODE_LEFTBRACKET] = input::Keys::LBracket;
  lut[SDL_SCANCODE_BACKSLASH] = input::Keys::Backslash;
  lut[SDL_SCANCODE_RIGHTBRACKET] = input::Keys::RBracket;
  lut[SDL_SCANCODE_APOSTROPHE] = input::Keys::Apostrophe;

  return lut;
}

constexpr std::array<input::Keys, SDL_SCANCODE_COUNT> kScancodeLut = MakeScancodeLut();

input::Keys TranslateScancode(SDL_Scancode sc) noexcept {
  const auto idx = static_cast<std::size_t>(sc);
  return idx < kScancodeLut.size() ? kScancodeLut[idx] : input::Keys::MAX_KEYS;
}

void UpdateCompositeModifier(input::Keys specific, bool pressed) {
  if (specific == input::Keys::LShift || specific == input::Keys::RShift) {
    const bool any = pressed || input::IsKeyHeldRaw(input::Keys::LShift) ||
                     input::IsKeyHeldRaw(input::Keys::RShift);
    input::internal::ProcessKey(input::Keys::Shift, any);
  } else if (specific == input::Keys::LControl || specific == input::Keys::RControl) {
    const bool any = pressed || input::IsKeyHeldRaw(input::Keys::LControl) ||
                     input::IsKeyHeldRaw(input::Keys::RControl);
    input::internal::ProcessKey(input::Keys::Control, any);
  } else if (specific == input::Keys::LAlt || specific == input::Keys::RAlt) {
    const bool any =
        pressed || input::IsKeyHeldRaw(input::Keys::LAlt) || input::IsKeyHeldRaw(input::Keys::RAlt);
    input::internal::ProcessKey(input::Keys::Alt, any);
  }
}

bool TranslateMouseButton(Uint8 btn, input::Buttons &out) noexcept {
  switch (btn) {
  case SDL_BUTTON_LEFT:
    out = input::Buttons::Left;
    return true;
  case SDL_BUTTON_RIGHT:
    out = input::Buttons::Right;
    return true;
  case SDL_BUTTON_MIDDLE:
    out = input::Buttons::Middle;
    return true;
  case SDL_BUTTON_X1:
    out = input::Buttons::X1;
    return true;
  case SDL_BUTTON_X2:
    out = input::Buttons::X2;
    return true;
  default:
    return false;
  }
}

void DecodeUtf8ToTextInput(const char *utf8) {
  if (!utf8)
    return;
  const auto *p = reinterpret_cast<const unsigned char *>(utf8);
  while (*p) {
    u32 cp = 0;
    if (*p < 0x80) {
      cp = *p++;
    } else if ((*p & 0xE0) == 0xC0 && p[1]) {
      cp = ((*p & 0x1Fu) << 6) | (p[1] & 0x3Fu);
      p += 2;
    } else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) {
      cp = ((*p & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
      p += 3;
    } else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
      cp = ((*p & 0x07u) << 18) | ((p[1] & 0x3Fu) << 12) | ((p[2] & 0x3Fu) << 6) | (p[3] & 0x3Fu);
      p += 4;
    } else {
      ++p;
      continue;
    }
    input::internal::ProcessTextInput(cp);
  }
}

u32 HandleForSdlId(SDL_WindowID sdl_id) noexcept {
  for (const WindowSlot &slot : s_windows) {
    if (slot.sdl_id == sdl_id && slot.initialized)
      return slot.id;
  }
  return 0u;
}

/* Finds the window by id because slots move when windows open and close. */
SDL_HitTestResult SDLCALL OnHitTest(SDL_Window *sdl, const SDL_Point *point, void *) {
  const WindowSlot *slot = FindSlotById(HandleForSdlId(SDL_GetWindowID(sdl)));
  if (!slot || !slot->hit_test)
    return SDL_HITTEST_NORMAL;
  const f32 density = SDL_GetWindowPixelDensity(sdl);
  switch (slot->hit_test(static_cast<i32>(static_cast<f32>(point->x) * density),
                         static_cast<i32>(static_cast<f32>(point->y) * density))) {
  case HitTest::Client:
    return SDL_HITTEST_NORMAL;
  case HitTest::Caption:
    return SDL_HITTEST_DRAGGABLE;
  case HitTest::Left:
    return SDL_HITTEST_RESIZE_LEFT;
  case HitTest::Right:
    return SDL_HITTEST_RESIZE_RIGHT;
  case HitTest::Top:
    return SDL_HITTEST_RESIZE_TOP;
  case HitTest::Bottom:
    return SDL_HITTEST_RESIZE_BOTTOM;
  case HitTest::TopLeft:
    return SDL_HITTEST_RESIZE_TOPLEFT;
  case HitTest::TopRight:
    return SDL_HITTEST_RESIZE_TOPRIGHT;
  case HitTest::BottomLeft:
    return SDL_HITTEST_RESIZE_BOTTOMLEFT;
  case HitTest::BottomRight:
    return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
  }
  return SDL_HITTEST_NORMAL;
}

} /* namespace */

WindowHandle Open(const Desc &desc) {
  if (!EnsureVideoInit())
    return WindowHandle{};

  SDL_WindowFlags flags = SDL_WINDOW_VULKAN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
  if (HasFlag(desc.flags, Flags::Resizable))
    flags |= SDL_WINDOW_RESIZABLE;
  if (HasFlag(desc.flags, Flags::Fullscreen))
    flags |= SDL_WINDOW_FULLSCREEN;
  if (HasFlag(desc.flags, Flags::Borderless))
    flags |= SDL_WINDOW_BORDERLESS;
  if (HasFlag(desc.flags, Flags::Hidden))
    flags |= SDL_WINDOW_HIDDEN;
  if (HasFlag(desc.flags, Flags::Maximized))
    flags |= SDL_WINDOW_MAXIMIZED;
  if (HasFlag(desc.flags, Flags::Minimized))
    flags |= SDL_WINDOW_MINIMIZED;
  if (HasFlag(desc.flags, Flags::Transparent))
    flags |= SDL_WINDOW_TRANSPARENT;

  const bool windowed = !HasFlag(desc.flags, Flags::Fullscreen) &&
                        !HasFlag(desc.flags, Flags::Maximized) &&
                        !HasFlag(desc.flags, Flags::Minimized);

  int win_w = static_cast<int>(desc.width);
  int win_h = static_cast<int>(desc.height);
  SDL_Rect usable{};
  bool has_usable = false;

  if (windowed) {
    const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    const SDL_DisplayMode *mode = primary != 0 ? SDL_GetDesktopDisplayMode(primary) : nullptr;
    const float density = mode && mode->pixel_density > 0.0f ? mode->pixel_density : 1.0f;

    /* SDL takes window sizes in screen units, which are pixels on Windows at any display scale and
     * points on macOS. */
    win_w = std::max(1, static_cast<int>(std::lround(static_cast<double>(desc.width) /
                                                     static_cast<double>(density))));
    win_h = std::max(1, static_cast<int>(std::lround(static_cast<double>(desc.height) /
                                                     static_cast<double>(density))));

    if (primary != 0 && SDL_GetDisplayUsableBounds(primary, &usable) && usable.w > 0 &&
        usable.h > 0) {
      has_usable = true;
      const int max_w = std::max(320, usable.w - 32);
      const int max_h = std::max(240, usable.h - 64);
      win_w = std::min(win_w, max_w);
      win_h = std::min(win_h, max_h);
    }
  }

  SDL_Window *sdl = SDL_CreateWindow(desc.title.c_str(), win_w, win_h, flags);
  if (!sdl) {
    LOG_ERROR(::mosaic::logcat::LogWindow, "Creating window '{}' ({}x{}) failed: {}", desc.title,
              win_w, win_h, SDL_GetError());
    return WindowHandle{};
  }

  if (desc.x >= 0 || desc.y >= 0) {
    const int px = desc.x >= 0 ? desc.x : SDL_WINDOWPOS_CENTERED;
    const int py = desc.y >= 0 ? desc.y : SDL_WINDOWPOS_CENTERED;
    SDL_SetWindowPosition(sdl, px, py);
  } else if (windowed && has_usable) {
    int border_top = 0;
    (void)SDL_GetWindowBordersSize(sdl, &border_top, nullptr, nullptr, nullptr);
    const int min_y = usable.y + std::max(32, border_top);
    const int px = usable.x + std::max(0, (usable.w - win_w) / 2);
    const int py = std::max(min_y, usable.y + (usable.h - win_h) / 2);
    SDL_SetWindowPosition(sdl, px, py);
  }

  (void)SDL_StartTextInput(sdl);

  int pw = 0, ph = 0, px = 0, py = 0;
  SDL_GetWindowSizeInPixels(sdl, &pw, &ph);
  SDL_GetWindowPosition(sdl, &px, &py);

  const u32 id = s_next_id++;
  WindowSlot slot{};
  slot.id = id;
  slot.sdl_id = SDL_GetWindowID(sdl);
  slot.sdl = sdl;
  slot.width = static_cast<u32>(pw > 0 ? pw : static_cast<int>(desc.width));
  slot.height = static_cast<u32>(ph > 0 ? ph : static_cast<int>(desc.height));
  slot.x = px;
  slot.y = py;
  slot.fullscreen = HasFlag(desc.flags, Flags::Fullscreen);
  slot.minimized = HasFlag(desc.flags, Flags::Minimized);
  slot.maximized = HasFlag(desc.flags, Flags::Maximized);
  slot.focused = !HasFlag(desc.flags, Flags::Hidden);
  slot.initialized = true;
  s_windows.push_back(slot);

  if (s_primary_id == 0) {
    s_primary_id = id;
    s_focused_id = id;
    MirrorPrimaryToPlatformState();
  }

  return WindowHandle{id};
}

void Close(WindowHandle h) {
  auto it = std::find_if(s_windows.begin(), s_windows.end(),
                         [&](const WindowSlot &slot) { return slot.id == h.index; });
  if (it == s_windows.end())
    return;

  if (it->sdl) {
    SDL_DestroyWindow(it->sdl);
  }
  s_windows.erase(it);
  if (s_windows.empty()) {
    ShutdownVideo();
    return;
  }

  if (h.index == s_focused_id)
    s_focused_id = 0;
  if (h.index == s_primary_id) {
    s_primary_id = s_windows.front().id;
    MirrorPrimaryToPlatformState();
  }
}

bool IsAlive(WindowHandle h) { return FindSlot(h) != nullptr; }

void *GetNativeHandle(WindowHandle h) {
  auto *s = FindSlot(h);
  return s ? s->sdl : nullptr;
}
bool IsTransparent(WindowHandle h) {
  auto *s = FindSlot(h);
  return s && (SDL_GetWindowFlags(s->sdl) & SDL_WINDOW_TRANSPARENT) != 0;
}
f32 GetContentScale(WindowHandle h) {
  auto *s = FindSlot(h);
  const f32 scale = s ? SDL_GetWindowDisplayScale(s->sdl) : 0.0f;
  return scale > 0.0f ? scale : 1.0f;
}
u32 GetWidth(WindowHandle h) {
  auto *s = FindSlot(h);
  return s ? s->width : 0;
}
u32 GetHeight(WindowHandle h) {
  auto *s = FindSlot(h);
  return s ? s->height : 0;
}
bool IsFocused(WindowHandle h) {
  auto *s = FindSlot(h);
  return s && s->focused;
}
bool IsMinimized(WindowHandle h) {
  auto *s = FindSlot(h);
  return s && s->minimized;
}
bool IsFullscreen(WindowHandle h) {
  auto *s = FindSlot(h);
  return s && s->fullscreen;
}

void GetSize(WindowHandle h, u32 *w, u32 *h_out) {
  auto *s = FindSlot(h);
  if (w)
    *w = s ? s->width : 0;
  if (h_out)
    *h_out = s ? s->height : 0;
}

void GetPosition(WindowHandle h, i32 *x, i32 *y) {
  auto *s = FindSlot(h);
  if (x)
    *x = s ? s->x : 0;
  if (y)
    *y = s ? s->y : 0;
}

void SetTitle(WindowHandle h, std::string_view title) {
  if (auto *s = FindSlot(h)) {
    std::string z(title);
    SDL_SetWindowTitle(s->sdl, z.c_str());
  }
}

void SetSize(WindowHandle h, u32 width, u32 height) {
  if (auto *s = FindSlot(h)) {
    const float raw_density = SDL_GetWindowPixelDensity(s->sdl);
    const double density = raw_density > 0.0f ? static_cast<double>(raw_density) : 1.0;
    const int w = std::max(1, static_cast<int>(std::lround(static_cast<double>(width) / density)));
    const int ht =
        std::max(1, static_cast<int>(std::lround(static_cast<double>(height) / density)));
    SDL_SetWindowSize(s->sdl, w, ht);
  }
}

void SetPosition(WindowHandle h, i32 x, i32 y) {
  if (auto *s = FindSlot(h)) {
    SDL_SetWindowPosition(s->sdl, x, y);
  }
}

WindowHandle GetPrimary() {
  return s_primary_id != 0 ? WindowHandle{s_primary_id} : WindowHandle{};
}

WindowHandle GetFocused() {
  return s_focused_id != 0 ? WindowHandle{s_focused_id} : WindowHandle{};
}

void PollEvents() {
  if (!s_video_inited)
    return;

  SDL_Event ev{};
  while (SDL_PollEvent(&ev)) {
    /* Copy hooks so a hook removing itself cannot skip the next listener. */
    const auto hooks = s_hooks;
    bool consumed = false;
    for (size_t i = 0u; i < hooks.size() && !consumed; ++i)
      consumed = hooks[i].fn(&ev, ev.type, 0, 0);
    if (consumed)
      continue;

    switch (ev.type) {
    case SDL_EVENT_QUIT:
      events::Dispatch(events::Quit{});
      break;

    case SDL_EVENT_WINDOW_CLOSE_REQUESTED: {
      const u32 id = HandleForSdlId(ev.window.windowID);
      events::Dispatch(events::WindowClosed{id});
      if (id == s_primary_id)
        events::Dispatch(events::Quit{});
      break;
    }

    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_MINIMIZED:
    case SDL_EVENT_WINDOW_MAXIMIZED:
    case SDL_EVENT_WINDOW_RESTORED: {
      const u32 id = HandleForSdlId(ev.window.windowID);
      if (auto *s = FindSlot(WindowHandle{id})) {
        int pw = 0, ph = 0;
        SDL_GetWindowSizeInPixels(s->sdl, &pw, &ph);
        const SDL_WindowFlags wf = SDL_GetWindowFlags(s->sdl);
        const bool new_min = (wf & SDL_WINDOW_MINIMIZED) != 0 || pw == 0 || ph == 0;
        const bool new_max = (wf & SDL_WINDOW_MAXIMIZED) != 0;
        const u32 new_w = static_cast<u32>(pw > 0 ? pw : 0);
        const u32 new_h = static_cast<u32>(ph > 0 ? ph : 0);
        if (new_w != s->width || new_h != s->height || new_min != s->minimized ||
            new_max != s->maximized) {
          s->minimized = new_min;
          s->maximized = new_max;
          s->width = new_w;
          s->height = new_h;
          if (id == s_primary_id)
            MirrorPrimaryToPlatformState();
          events::Dispatch(
              events::WindowResized{s->width, s->height, id, s->minimized, s->maximized});
        }
      }
      break;
    }

    case SDL_EVENT_WINDOW_MOVED: {
      const u32 id = HandleForSdlId(ev.window.windowID);
      if (auto *s = FindSlot(WindowHandle{id})) {
        s->x = ev.window.data1;
        s->y = ev.window.data2;
        if (id == s_primary_id)
          MirrorPrimaryToPlatformState();
        events::Dispatch(events::WindowMoved{s->x, s->y, id});
      }
      break;
    }

    case SDL_EVENT_WINDOW_FOCUS_GAINED: {
      const u32 id = HandleForSdlId(ev.window.windowID);
      if (auto *s = FindSlot(WindowHandle{id})) {
        s->focused = true;
        s_focused_id = id;
        if (id == s_primary_id)
          MirrorPrimaryToPlatformState();
        if (input::IsCursorLocked())
          input::internal::ApplyRelativeMouseLock(s->sdl, true);
        events::Dispatch(events::WindowFocusGained{id});
      }
      break;
    }

    case SDL_EVENT_WINDOW_FOCUS_LOST: {
      const u32 id = HandleForSdlId(ev.window.windowID);
      if (auto *s = FindSlot(WindowHandle{id})) {
        s->focused = false;
        if (s_focused_id == id)
          s_focused_id = 0;
        if (id == s_primary_id)
          MirrorPrimaryToPlatformState();
        s_locked_mouse_frac_x = 0.0f;
        s_locked_mouse_frac_y = 0.0f;
        input::internal::ApplyRelativeMouseLock(s->sdl, false);
        input::internal::ResetState();
        input::ClearTextComposition();
        events::Dispatch(events::WindowFocusLost{id});
      }
      break;
    }

    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
      const bool pressed = (ev.type == SDL_EVENT_KEY_DOWN);
      const bool repeat = pressed && ev.key.repeat;
      const input::Keys key = TranslateScancode(ev.key.scancode);
      if (key != input::Keys::MAX_KEYS) {
        input::internal::ProcessKey(key, pressed);
        input::internal::ProcessRawKeyEvent(key, pressed, repeat);
        UpdateCompositeModifier(key, pressed);
        if (pressed)
          events::Dispatch(events::KeyPressed{key, repeat});
        else
          events::Dispatch(events::KeyReleased{key});
      }
      break;
    }

    case SDL_EVENT_TEXT_EDITING: {
      const std::string_view text =
          ev.edit.text ? std::string_view(ev.edit.text) : std::string_view{};
      input::internal::ProcessTextEditing(text, ev.edit.start, ev.edit.length);
      events::Dispatch(events::TextEditing{std::string(text), ev.edit.start, ev.edit.length});
      break;
    }

    case SDL_EVENT_TEXT_INPUT: {
      input::ClearTextComposition();
      DecodeUtf8ToTextInput(ev.text.text);
      if (ev.text.text && ev.text.text[0] != '\0') {
        events::Dispatch(events::TextInput{std::string(ev.text.text)});
      }
      break;
    }

    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
      input::Buttons btn{};
      if (TranslateMouseButton(ev.button.button, btn)) {
        const bool pressed = (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        input::internal::ProcessButton(btn, pressed);
        if (pressed)
          events::Dispatch(events::MouseButtonPressed{btn});
        else
          events::Dispatch(events::MouseButtonReleased{btn});
      }
      break;
    }

    case SDL_EVENT_MOUSE_MOTION: {
      input::internal::ProcessMouseDeltaF(ev.motion.xrel, ev.motion.yrel);
      if (input::IsCursorLocked()) {
        s_locked_mouse_frac_x += ev.motion.xrel;
        s_locked_mouse_frac_y += ev.motion.yrel;
        const i32 dx = static_cast<i32>(std::trunc(s_locked_mouse_frac_x));
        const i32 dy = static_cast<i32>(std::trunc(s_locked_mouse_frac_y));
        s_locked_mouse_frac_x -= static_cast<f32>(dx);
        s_locked_mouse_frac_y -= static_cast<f32>(dy);
        if (dx != 0 || dy != 0) {
          const i32 nx = platform::g_platform_state.input.mouse_x + dx;
          const i32 ny = platform::g_platform_state.input.mouse_y + dy;
          input::internal::ProcessMouseMove(nx, ny);
          events::Dispatch(events::MouseMoved{nx, ny});
        }
      } else {
        s_locked_mouse_frac_x = 0.0f;
        s_locked_mouse_frac_y = 0.0f;
        float density = 1.0f;
        if (auto *s = FindSlot(WindowHandle{HandleForSdlId(ev.motion.windowID)})) {
          const float d = SDL_GetWindowPixelDensity(s->sdl);
          if (d > 0.0f)
            density = d;
        }
        const i32 nx = static_cast<i32>(std::lround(ev.motion.x * density));
        const i32 ny = static_cast<i32>(std::lround(ev.motion.y * density));
        input::internal::ProcessMouseMove(nx, ny);
        events::Dispatch(events::MouseMoved{nx, ny});
      }
      break;
    }

    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
      events::Dispatch(events::MouseLeft{HandleForSdlId(ev.window.windowID)});
      break;

    case SDL_EVENT_MOUSE_WHEEL: {
      const i32 dy = static_cast<i32>(ev.wheel.y * 120.0f);
      const i32 dx = static_cast<i32>(ev.wheel.x * 120.0f);
      if (dy != 0) {
        input::internal::ProcessMouseWheel(dy);
        events::Dispatch(events::MouseScrolled{dy});
      }
      if (dx != 0) {
        input::internal::ProcessMouseHWheel(dx);
        events::Dispatch(events::MouseHScrolled{dx});
      }
      break;
    }

    case SDL_EVENT_GAMEPAD_ADDED:
      input::internal::OnSdlGamepadAdded(ev.gdevice.which);
      break;

    case SDL_EVENT_GAMEPAD_REMOVED:
      input::internal::OnSdlGamepadRemoved(ev.gdevice.which);
      break;

    default:
      break;
    }
  }
}

HookId AddMessageHook(MessageHookFn fn) {
  if (!fn)
    return 0;
  const HookId id = s_next_hook_id++;
  s_hooks.push_back({id, fn});
  return id;
}

void RemoveMessageHook(HookId id) {
  if (id == 0)
    return;
  for (auto it = s_hooks.begin(); it != s_hooks.end(); ++it) {
    if (it->id == id) {
      s_hooks.erase(it);
      return;
    }
  }
}

bool SetBackdropEffect(WindowHandle h, BackdropEffect effect, bool dark) {
  auto *s = FindSlot(h);
  if (!s)
    return false;
#if defined(_WIN32)
  return internal::ApplyBackdropEffect(SDL_GetPointerProperty(SDL_GetWindowProperties(s->sdl),
                                                              SDL_PROP_WINDOW_WIN32_HWND_POINTER,
                                                              nullptr),
                                       effect, dark);
#else
  (void)dark;
  return effect == BackdropEffect::None;
#endif
}

bool SetHitTestCallback(WindowHandle h, HitTestFn fn) {
  auto *s = FindSlot(h);
  if (!s || !SDL_SetWindowHitTest(s->sdl, fn ? &OnHitTest : nullptr, nullptr))
    return false;
  s->hit_test = std::move(fn);
  return true;
}

bool SetTextInput(WindowHandle h, bool on) {
  auto *s = FindSlot(h);
  return s && (on ? SDL_StartTextInput(s->sdl) : SDL_StopTextInput(s->sdl));
}

bool SetTextInputArea(WindowHandle h, i32 x, i32 y, u32 width, u32 height) {
  auto *s = FindSlot(h);
  if (!s)
    return false;
  const f32 density = std::max(SDL_GetWindowPixelDensity(s->sdl), 0.01f);
  const auto units = [density](auto pixels) {
    return static_cast<int>(static_cast<f32>(pixels) / density);
  };
  const SDL_Rect area{units(x), units(y), units(width), units(height)};
  return SDL_SetTextInputArea(s->sdl, &area, 0);
}

void RequestClose(WindowHandle h) {
  if (auto *s = FindSlot(h)) {
    SDL_Event ev{};
    ev.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    ev.window.windowID = SDL_GetWindowID(s->sdl);
    SDL_PushEvent(&ev);
  }
}

void Minimize(WindowHandle h) {
  if (auto *s = FindSlot(h))
    SDL_MinimizeWindow(s->sdl);
}
void Maximize(WindowHandle h) {
  if (auto *s = FindSlot(h))
    SDL_MaximizeWindow(s->sdl);
}
void Restore(WindowHandle h) {
  if (auto *s = FindSlot(h))
    SDL_RestoreWindow(s->sdl);
}
bool IsMaximized(WindowHandle h) {
  auto *s = FindSlot(h);
  return s && s->maximized;
}

std::span<const char *const> GetRequiredSurfaceExtensions() {
  if (!EnsureVideoInit())
    return {};
  Uint32 count = 0;
  const char *const *exts = SDL_Vulkan_GetInstanceExtensions(&count);
  return (exts && count > 0) ? std::span<const char *const>(exts, count)
                             : std::span<const char *const>{};
}

bool CreateNativeSurface(void *native_window, void *native_instance, void *out_native_surface) {
  if (!native_window || !native_instance || !out_native_surface)
    return false;
  auto *sdl_win = static_cast<SDL_Window *>(native_window);
  auto inst = reinterpret_cast<VkInstance>(native_instance);
  auto *surf = static_cast<VkSurfaceKHR *>(out_native_surface);
  if (!SDL_Vulkan_CreateSurface(sdl_win, inst, nullptr, surf)) {
    LOG_ERROR(::mosaic::logcat::LogWindow, "Creating Vulkan surface for window failed: {}",
              SDL_GetError());
    return false;
  }
  return true;
}

} /* namespace mosaic::window */