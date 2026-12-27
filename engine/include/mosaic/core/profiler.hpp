#pragma once

// PROFILE_* macros - Tracy-backed CPU scopes (PROFILE_ZONE auto-names after the
// function, PROFILE_ZONE_N names explicitly). No-ops unless TRACY_ENABLE is
// defined. The runtime loop calls PROFILE_FRAME() each frame to delimit frames.

#include <mosaic/base/defines.hpp>

#ifdef TRACY_ENABLE
#include <cstddef>

namespace mosaic::core::profiling {

/// Layout-compatible POD mirror of ___tracy_source_location_data instantiated as static constexpr
/// at each PROFILE_ZONE* callsite.
struct SourceLocationData {
  const char *name;
  const char *function;
  const char *file;
  u32 line;
  u32 color;
};

/// RAII Tracy zone; use the PROFILE_* macros. `name` passed to them and to PROFILE_PLOT must have
/// static lifetime.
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
#define PROFILE_ZONE() PROFILE_ZONE_NC(nullptr, 0u)
#define PROFILE_ZONE_N(name) PROFILE_ZONE_NC(name, 0u)
#define PROFILE_ZONE_NC(name, c)                                                                   \
  static constexpr ::mosaic::core::profiling::SourceLocationData MOSAIC_PROFILE_CONCAT(            \
      mosaic_profile_srcloc_, __LINE__){(name), __func__, __FILE__, static_cast<u32>(__LINE__),    \
                                        static_cast<u32>(c)};                                      \
  ::mosaic::core::profiling::Zone MOSAIC_PROFILE_CONCAT(mosaic_profile_zone_, __LINE__) {          \
    &MOSAIC_PROFILE_CONCAT(mosaic_profile_srcloc_, __LINE__)                                       \
  }
#define PROFILE_SCOPE(name) PROFILE_ZONE_N(name)
#define PROFILE_FRAME() ::mosaic::core::profiling::Frame()
#define PROFILE_PLOT(name, v) ::mosaic::core::profiling::Plot((name), (v))
#define PROFILE_MESSAGE(s, l) ::mosaic::core::profiling::Message((s), (l))
#else
#define PROFILE_ZONE()
#define PROFILE_ZONE_N(name)
#define PROFILE_ZONE_NC(name, c)
#define PROFILE_SCOPE(name)
#define PROFILE_FRAME()
#define PROFILE_PLOT(name, v)
#define PROFILE_MESSAGE(s, l)
#endif
