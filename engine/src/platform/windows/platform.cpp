#include "win_internal.hpp"

#include <cstdio>
#include <cstring>
#if MOSAIC_WINDOWS_TU

#include "platform_log.hpp"
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/platform/platform.hpp>

namespace mosaic::platform {

PlatformState g_platform_state = {};

/* QPC epoch - set once in Initialize, used only by GetTimeNS. */
static u64 s_start_ticks = 0;
static bool s_timer_period_set = false;

bool Initialize() {
  if (g_platform_state.perf_frequency != 0) {
    LOG_DEBUG(logcat::LogPlatform, "Platform already initialized; ignoring repeat call");
    return true;
  }

  LARGE_INTEGER freq;
  QueryPerformanceFrequency(&freq);
  g_platform_state.perf_frequency = static_cast<u64>(freq.QuadPart);

  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  s_start_ticks = static_cast<u64>(now.QuadPart);

  /* Bump system timer resolution so plain Sleep gets ~1ms granularity instead
   * of the default ~15.6ms. Pair with timeEndPeriod in Shutdown. */
  if (timeBeginPeriod(1) == TIMERR_NOERROR)
    s_timer_period_set = true;

  if (!console::Initialize()) {
    if (s_timer_period_set) {
      timeEndPeriod(1);
      s_timer_period_set = false;
    }
    g_platform_state = {};
    s_start_ticks = 0;
    return false;
  }

  LOG_DEBUG(logcat::LogPlatform, "Platform initialized");
  return true;
}

void Shutdown() {
  if (s_timer_period_set) {
    timeEndPeriod(1);
    s_timer_period_set = false;
  }
  console::Close();
  g_platform_state = {};
  LOG_DEBUG(logcat::LogPlatform, "Platform shut down");
}

u64 GetTimeNS() {
  if (g_platform_state.perf_frequency == 0)
    return 0;
  LARGE_INTEGER now;
  QueryPerformanceCounter(&now);
  const u64 elapsed = static_cast<u64>(now.QuadPart) - s_start_ticks;
  const auto frequency = g_platform_state.perf_frequency;
  return (elapsed / frequency) * 1'000'000'000ull +
         ((elapsed % frequency) * 1'000'000'000ull) / frequency;
}

void Sleep(u64 ms) { ::Sleep(static_cast<DWORD>(ms)); }

void SleepNS(u64 ns) {
  if (ns == 0)
    return;

  struct ThreadTimer {
    HANDLE handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                           TIMER_ALL_ACCESS);
    ~ThreadTimer() {
      if (handle)
        CloseHandle(handle);
    }
  };
  thread_local ThreadTimer timer;
  if (timer.handle) {
    LARGE_INTEGER due;
    /* Negative = relative time, in 100ns units. */
    due.QuadPart = -static_cast<LONGLONG>(ns / 100 + (ns % 100 != 0));
    if (SetWaitableTimer(timer.handle, &due, 0, nullptr, nullptr, FALSE)) {
      WaitForSingleObject(timer.handle, INFINITE);
      return;
    }
  }
  /* Fallback: round up to whole milliseconds. */
  ::Sleep(static_cast<DWORD>(ns / 1'000'000 + (ns % 1'000'000 != 0)));
}

} /* namespace mosaic::platform */

#endif /* MOSAIC_WINDOWS_TU */
