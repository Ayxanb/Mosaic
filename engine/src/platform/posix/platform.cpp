#include <mosaic/base/defines.hpp>
#if !defined(MOSAIC_PLATFORM_WINDOWS)

#include <mosaic/platform/platform.hpp>

#include <chrono>
#include <cstdio>
#include <thread>

namespace mosaic::platform {

PlatformState g_platform_state{};

bool Initialize() {
  g_platform_state.perf_frequency = 1'000'000'000ull;
  return true;
}

void Shutdown() { g_platform_state = {}; }

u64 GetTimeNS() {
  using Clock = std::chrono::steady_clock;
  return static_cast<u64>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch())
          .count());
}

void Sleep(u64 ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

void SleepNS(u64 ns) { std::this_thread::sleep_for(std::chrono::nanoseconds(ns)); }

} /* namespace mosaic::platform */

#endif
