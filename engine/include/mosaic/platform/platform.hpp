#pragma once

#include <cstring>
#include <string_view>
#include <type_traits>
#include <vector>

#include <mosaic/base/console.hpp>
#include <mosaic/base/defines.hpp>

#include <mosaic/platform/keycodes.hpp>

namespace mosaic::platform {

/// State of the primary window; size in pixels.
struct WindowState {
  void *native_handle = nullptr;
  u32 width = 0;
  u32 height = 0;
  i32 x = 0;
  i32 y = 0;
  bool fullscreen = false;
  bool minimized = false;
  bool focused = false;
};

static constexpr u32 KEY_COUNT = static_cast<u32>(input::Keys::MAX_KEYS);
static constexpr u32 BUTTON_COUNT =
    5; // Left, Right, Middle, X1, X2 - keep in sync with input::Buttons

struct InputState {
  bool keys_cur[KEY_COUNT] = {};
  bool keys_prev[KEY_COUNT] = {};
  bool btns_cur[BUTTON_COUNT] = {};
  bool btns_prev[BUTTON_COUNT] = {};
  i32 mouse_x = 0, mouse_y = 0;
  i32 prev_mouse_x = 0, prev_mouse_y = 0;
  f32 mouse_dx = 0.0f;
  f32 mouse_dy = 0.0f;
  i32 wheel_delta = 0;
  i32 hwheel_delta = 0; // horizontal scroll (tilted wheel)
};

struct PlatformState {
  WindowState window;
  InputState input;
  u64 perf_frequency = 0;
};

/// Written by the platform layer on the main thread. PlatformState, WindowState and InputState go
/// away together with it.
[[deprecated("use the functions of mosaic::input and "
             "mosaic::window")]] MOSAIC_PLATFORM_API extern PlatformState g_platform_state;

MOSAIC_PLATFORM_API bool Initialize();
MOSAIC_PLATFORM_API void Shutdown();

/// Monotonic nanoseconds - use deltas, not the absolute value.
MOSAIC_PLATFORM_API u64 GetTimeNS();

/// Coarse millisecond sleep (typically Sleep granularity ≈ 1ms with the timer resolution bumped at
/// startup). Prefer SleepNS for frame pacing.
MOSAIC_PLATFORM_API void Sleep(u64 ms);

/// High-resolution sleep, sub-millisecond precision when available (Win10+ high-res waitable timer;
/// falls back to Sleep on older OSes).
MOSAIC_PLATFORM_API void SleepNS(u64 ns);

} // namespace mosaic::platform
