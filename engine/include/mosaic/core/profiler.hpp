#pragma once

// MOSAIC_PROFILE_* macros - Tracy-backed CPU scopes (MOSAIC_PROFILE_ZONE auto-names after the
// function, MOSAIC_PROFILE_ZONE_N names explicitly). No-ops unless TRACY_ENABLE is
// defined. The runtime loop calls MOSAIC_PROFILE_FRAME() each frame to delimit frames.

#include <mosaic/base/defines.hpp>

#ifdef TRACY_ENABLE
#include <cstddef>

namespace mosaic::core::profiling {

/// Layout-compatible POD mirror of ___tracy_source_location_data instantiated as static constexpr
/// at each MOSAIC_PROFILE_ZONE* callsite.
struct SourceLocationData {
  const char *name;
  const char *function;
  const char *file;
  u32 line;
  u32 color;
};

/// RAII Tracy zone; use the MOSAIC_PROFILE_* macros. `name` passed to them and to
/// MOSAIC_PROFILE_PLOT must have static lifetime.
class Zone {
public:
  MOSAIC_CORE_API explicit Zone(const SourceLocationData *srcloc) noexcept;
  MOSAIC_CORE_API ~Zone();
  Zone(const Zone &) = delete;
  Zone &operator=(const Zone &) = delete;

private:
  u32 id_ = 0;
  int active_ = 0;
};

MOSAIC_CORE_API void Frame() noexcept;
MOSAIC_CORE_API void Plot(const char *name, f64 value) noexcept;
MOSAIC_CORE_API void Message(const char *text, size_t length) noexcept;

} // namespace mosaic::core::profiling

#define MOSAIC_PROFILE_CONCAT_IMPL(a, b) a##b
#define MOSAIC_PROFILE_CONCAT(a, b) MOSAIC_PROFILE_CONCAT_IMPL(a, b)
#define MOSAIC_PROFILE_ZONE() MOSAIC_PROFILE_ZONE_NC(nullptr, 0u)
#define MOSAIC_PROFILE_ZONE_N(name) MOSAIC_PROFILE_ZONE_NC(name, 0u)
#define MOSAIC_PROFILE_ZONE_NC(name, c)                                                            \
  static constexpr ::mosaic::core::profiling::SourceLocationData MOSAIC_PROFILE_CONCAT(            \
      mosaic_profile_srcloc_, __LINE__){(name), __func__, __FILE__, static_cast<u32>(__LINE__),    \
                                        static_cast<u32>(c)};                                      \
  ::mosaic::core::profiling::Zone MOSAIC_PROFILE_CONCAT(mosaic_profile_zone_, __LINE__) {          \
    &MOSAIC_PROFILE_CONCAT(mosaic_profile_srcloc_, __LINE__)                                       \
  }
#define MOSAIC_PROFILE_SCOPE(name) MOSAIC_PROFILE_ZONE_N(name)
#define MOSAIC_PROFILE_FRAME() ::mosaic::core::profiling::Frame()
#define MOSAIC_PROFILE_PLOT(name, v) ::mosaic::core::profiling::Plot((name), (v))
#define MOSAIC_PROFILE_MESSAGE(s, l) ::mosaic::core::profiling::Message((s), (l))
#else
#define MOSAIC_PROFILE_ZONE()
#define MOSAIC_PROFILE_ZONE_N(name)
#define MOSAIC_PROFILE_ZONE_NC(name, c)
#define MOSAIC_PROFILE_SCOPE(name)
#define MOSAIC_PROFILE_FRAME()
#define MOSAIC_PROFILE_PLOT(name, v)
#define MOSAIC_PROFILE_MESSAGE(s, l)
#endif

/// The names without the prefix, for one more release. Define MOSAIC_NO_UNPREFIXED_MACROS to leave
/// them out, for example when another library has macros of the same name.
#ifndef MOSAIC_NO_UNPREFIXED_MACROS
#define PROFILE_ZONE MOSAIC_PROFILE_ZONE
#define PROFILE_ZONE_N MOSAIC_PROFILE_ZONE_N
#define PROFILE_ZONE_NC MOSAIC_PROFILE_ZONE_NC
#define PROFILE_SCOPE MOSAIC_PROFILE_SCOPE
#define PROFILE_FRAME MOSAIC_PROFILE_FRAME
#define PROFILE_PLOT MOSAIC_PROFILE_PLOT
#define PROFILE_MESSAGE MOSAIC_PROFILE_MESSAGE
#ifdef __clang__
#pragma clang deprecated(PROFILE_ZONE, "use MOSAIC_PROFILE_ZONE")
#pragma clang deprecated(PROFILE_ZONE_N, "use MOSAIC_PROFILE_ZONE_N")
#pragma clang deprecated(PROFILE_ZONE_NC, "use MOSAIC_PROFILE_ZONE_NC")
#pragma clang deprecated(PROFILE_SCOPE, "use MOSAIC_PROFILE_SCOPE")
#pragma clang deprecated(PROFILE_FRAME, "use MOSAIC_PROFILE_FRAME")
#pragma clang deprecated(PROFILE_PLOT, "use MOSAIC_PROFILE_PLOT")
#pragma clang deprecated(PROFILE_MESSAGE, "use MOSAIC_PROFILE_MESSAGE")
#endif
#endif
