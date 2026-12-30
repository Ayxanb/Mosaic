#include <mosaic/base/defines.hpp>
#if !defined(MOSAIC_PLATFORM_WINDOWS)

#include <chrono>
#include <cstdio>
#include <thread>

#include "platform_state.hpp"

namespace mosaic::platform {

bool Initialize() {
  detail::State().perf_frequency = 1'000'000'000ull;
  return true;
}

void Shutdown() { detail::State() = {}; }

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
