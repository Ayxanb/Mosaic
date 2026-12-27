#include <mosaic/base/defines.hpp>
#if !defined(MOSAIC_PLATFORM_WINDOWS)

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <mosaic/platform/thread.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>

namespace mosaic::platform {

void SetCurrentThreadName(std::string_view name) noexcept {
  if (name.empty())
    return;

#if defined(__APPLE__)
  /* macOS pthread_setname_np accepts a single argument for the calling thread
     and supports up to 63 bytes plus NUL. */
  std::array<char, 64> buf{};
  const size_t len = std::min<size_t>(name.size(), buf.size() - 1u);
  std::memcpy(buf.data(), name.data(), len);
  buf[len] = '\0';
  (void)pthread_setname_np(buf.data());
#elif defined(__linux__) || defined(__ANDROID__)
  /* Linux/Android enforce a strict 16-byte comm limit including NUL; passing a
     longer string fails with ERANGE. */
  std::array<char, 16> buf{};
  const size_t len = std::min<size_t>(name.size(), buf.size() - 1u);
  std::memcpy(buf.data(), name.data(), len);
  buf[len] = '\0';
  (void)pthread_setname_np(pthread_self(), buf.data());
#else
  (void)name;
#endif
}

bool SetCurrentThreadPriority(ThreadPriority prio) noexcept {
  int policy = 0;
  sched_param param{};
  if (pthread_getschedparam(pthread_self(), &policy, &param) == 0) {
    const int min_p = sched_get_priority_min(policy);
    const int max_p = sched_get_priority_max(policy);
    if (min_p != -1 && max_p != -1 && max_p > min_p) {
      const int span = max_p - min_p;
      switch (prio) {
      case ThreadPriority::Lowest:
        param.sched_priority = min_p;
        break;
      case ThreadPriority::BelowNormal:
        param.sched_priority = min_p + span / 4;
        break;
      case ThreadPriority::Normal:
        param.sched_priority = min_p + span / 2;
        break;
      case ThreadPriority::AboveNormal:
        param.sched_priority = min_p + (span * 3) / 4;
        break;
      case ThreadPriority::Highest:
        param.sched_priority = max_p;
        break;
      }
      return pthread_setschedparam(pthread_self(), policy, &param) == 0;
    }
  }

  /* Under SCHED_OTHER (where min == max == 0 on Linux), fall back to
     adjusting the calling thread's nice value. */
  int nice_value = 0;
  switch (prio) {
  case ThreadPriority::Lowest:
    nice_value = 19;
    break;
  case ThreadPriority::BelowNormal:
    nice_value = 10;
    break;
  case ThreadPriority::Normal:
    nice_value = 0;
    break;
  case ThreadPriority::AboveNormal:
    nice_value = -5;
    break;
  case ThreadPriority::Highest:
    nice_value = -10;
    break;
  }
  return setpriority(PRIO_PROCESS, 0, nice_value) == 0;
}

bool SetCurrentThreadAffinity(u64 core_mask) noexcept {
  if (core_mask == 0u)
    return false;

#if defined(__linux__)
  cpu_set_t cpuset;
  CPU_ZERO(&cpuset);
  bool any_bit = false;
  const u32 max_bits = std::min<u32>(64u, static_cast<u32>(CPU_SETSIZE));
  for (u32 bit = 0u; bit < max_bits; ++bit) {
    if ((core_mask & (u64{1} << bit)) != 0u) {
      CPU_SET(static_cast<int>(bit), &cpuset);
      any_bit = true;
    }
  }
  if (!any_bit)
    return false;
  return pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset) == 0;
#else
  (void)core_mask;
  return false;
#endif
}

} /* namespace mosaic::platform */

#endif
