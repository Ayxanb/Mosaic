#pragma once

// Cross-platform thread naming, priority, and core affinity helpers.
// Header firewall: zero OS headers exposed to callers.

#include <string_view>

#include <mosaic/base/defines.hpp>

namespace mosaic::platform {

enum class ThreadPriority : u8 {
  Lowest = 0,
  BelowNormal = 1,
  Normal = 2,
  AboveNormal = 3,
  Highest = 4,
};

/// Assigns a human-readable name to the calling thread for debuggers and profilers (Tracy,
/// RenderDoc, Visual Studio, GDB/LLDB). On Linux, names longer than 15 UTF-8 bytes are safely
/// truncated to fit the 16-byte kernel comm buffer.
MOSAIC_PLATFORM_API void SetCurrentThreadName(std::string_view name) noexcept;

/// Adjusts the calling thread's scheduling priority. Returns false if the OS rejects the request
/// (e.g. insufficient privileges to raise priority).
MOSAIC_PLATFORM_API bool SetCurrentThreadPriority(ThreadPriority prio) noexcept;

/// Pins the calling thread to the logical processors indicated by core_mask (bit i = logical core
/// i). Returns false if core_mask is zero or affinity pinning is rejected or unsupported on the
/// host OS.
MOSAIC_PLATFORM_API bool SetCurrentThreadAffinity(u64 core_mask) noexcept;

} // namespace mosaic::platform
