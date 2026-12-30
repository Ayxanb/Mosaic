#pragma once

#include <cstdint>
#include <limits>
#include <type_traits>

#include <mosaic/base/check.hpp>
#include <mosaic/base/export.hpp>

#if defined(_WIN32) || defined(_WIN64)
#ifndef MOSAIC_PLATFORM_WINDOWS
#define MOSAIC_PLATFORM_WINDOWS
#endif
#elif defined(__linux__)
#ifndef MOSAIC_PLATFORM_LINUX
#define MOSAIC_PLATFORM_LINUX
#endif
#elif defined(__APPLE__)
#ifndef MOSAIC_PLATFORM_MACOS
#define MOSAIC_PLATFORM_MACOS
#endif
#else
#ifndef MOSAIC_PLATFORM_UNKNOWN
#define MOSAIC_PLATFORM_UNKNOWN 1
#endif
#endif

#if defined(_MSC_VER)
#define MOSAIC_COMPILER_MSVC
#define MOSAIC_INLINE __forceinline
#define MOSAIC_DEBUG_BREAK() __debugbreak()
#elif defined(__clang__)
#define MOSAIC_COMPILER_CLANG
#define MOSAIC_INLINE __attribute__((always_inline)) inline
#define MOSAIC_DEBUG_BREAK() __builtin_trap()
#elif defined(__GNUC__)
#define MOSAIC_COMPILER_GCC
#define MOSAIC_INLINE __attribute__((always_inline)) inline
#define MOSAIC_DEBUG_BREAK() __builtin_trap()
#else
#define MOSAIC_INLINE inline
#define MOSAIC_DEBUG_BREAK()
#endif

#if (defined(__cpp_exceptions) || defined(_CPPUNWIND)) && !defined(MOSAIC_NO_EXCEPTIONS)
#define MOSAIC_HAS_EXCEPTIONS 1
#else
#define MOSAIC_HAS_EXCEPTIONS 0
#endif

using i8 = int8_t;
using i16 = int16_t;
using i32 = int32_t;
using i64 = int64_t;

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;

using f32 = float;
using f64 = double;

namespace mosaic {
using ::f32;
using ::f64;
using ::i16;
using ::i32;
using ::i64;
using ::i8;
using ::u16;
using ::u32;
using ::u64;
using ::u8;
} // namespace mosaic

constexpr inline i32 I32_MAX = std::numeric_limits<i32>::max();
constexpr inline i64 I64_MAX = std::numeric_limits<i64>::max();
constexpr inline u32 U32_MAX = std::numeric_limits<u32>::max();
constexpr inline u64 U64_MAX = std::numeric_limits<u64>::max();

constexpr inline i32 I32_MIN = std::numeric_limits<i32>::min();
constexpr inline i64 I64_MIN = std::numeric_limits<i64>::min();
constexpr inline u32 U32_MIN = std::numeric_limits<u32>::min();
constexpr inline u64 U64_MIN = std::numeric_limits<u64>::min();

constexpr inline f32 F32_MAX = std::numeric_limits<f32>::max();
constexpr inline f64 F64_MAX = std::numeric_limits<f64>::max();

/// Most negative finite value (lowest()), following the integer naming; not the smallest positive
/// float.
constexpr inline f32 F32_MIN = std::numeric_limits<f32>::lowest();
constexpr inline f64 F64_MIN = std::numeric_limits<f64>::lowest();

#define MOSAIC_ENUM_CLASS_BITWISE_OPERATORS(T)                                                     \
  constexpr T operator|(T a, T b) noexcept {                                                       \
    using U = std::underlying_type_t<T>;                                                           \
    return static_cast<T>(static_cast<U>(a) | static_cast<U>(b));                                  \
  }                                                                                                \
  constexpr T operator&(T a, T b) noexcept {                                                       \
    using U = std::underlying_type_t<T>;                                                           \
    return static_cast<T>(static_cast<U>(a) & static_cast<U>(b));                                  \
  }                                                                                                \
  constexpr T operator^(T a, T b) noexcept {                                                       \
    using U = std::underlying_type_t<T>;                                                           \
    return static_cast<T>(static_cast<U>(a) ^ static_cast<U>(b));                                  \
  }                                                                                                \
  constexpr T operator~(T a) noexcept {                                                            \
    using U = std::underlying_type_t<T>;                                                           \
    return static_cast<T>(~static_cast<U>(a));                                                     \
  }                                                                                                \
  constexpr T &operator|=(T &a, T b) noexcept { return a = a | b; }                                \
  constexpr T &operator&=(T &a, T b) noexcept { return a = a & b; }

namespace mosaic {

/// Typed generational handle: `index` names a slot in the owner's table and `version` detects reuse
/// of that slot, so a stale handle never aliases the next occupant. Owners whose indices are never
/// reused leave version 0. IsValid only rules out the null handle, not a stale one.
template <typename Tag> struct Handle {
  u32 index = U32_MAX;
  u32 version = 0u;

  [[nodiscard]] constexpr bool IsValid() const noexcept { return index != U32_MAX; }
  constexpr bool operator==(const Handle &) const noexcept = default;
};

/// True when every bit of `flag` is set in `flags`.
template <typename T> constexpr MOSAIC_INLINE bool HasFlag(T flags, T flag) noexcept {
  using U = std::underlying_type_t<T>;
  return (static_cast<U>(flags) & static_cast<U>(flag)) == static_cast<U>(flag);
}

/// Rounds v up to a power-of-two `align`; returns 0 for any other alignment or on overflow.
template <typename T>
constexpr MOSAIC_INLINE T AlignUp(T v, std::type_identity_t<T> align) noexcept {
  if (align <= 0 || (align & (align - 1)) != 0 || v > std::numeric_limits<T>::max() - (align - 1))
    return 0;
  return (v + (align - 1)) & ~(align - 1);
}

} // namespace mosaic

/// Around code that still has to use a [[deprecated]] name.
#if defined(__clang__) || defined(__GNUC__)
#define MOSAIC_ALLOW_DEPRECATED_BEGIN                                                              \
  _Pragma("GCC diagnostic push") _Pragma("GCC diagnostic ignored \"-Wdeprecated-declarations\"")
#define MOSAIC_ALLOW_DEPRECATED_END _Pragma("GCC diagnostic pop")
#elif defined(_MSC_VER)
#define MOSAIC_ALLOW_DEPRECATED_BEGIN __pragma(warning(push)) __pragma(warning(disable : 4996))
#define MOSAIC_ALLOW_DEPRECATED_END __pragma(warning(pop))
#else
#define MOSAIC_ALLOW_DEPRECATED_BEGIN
#define MOSAIC_ALLOW_DEPRECATED_END
#endif
