#pragma once

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <immintrin.h>
#endif
#include <string_view>

#include <mosaic/base/defines.hpp>

namespace mosaic::platform {

/// Spin-wait hint: yields the core's pipeline to its SMT sibling and cuts power during a busy-wait
/// (e.g. the sub-millisecond frame-pacing spin). A pure no-op semantically.
MOSAIC_INLINE void CpuRelax() noexcept {
#if defined(__GNUC__) || defined(__clang__)
#if defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause(); // no header needed for the compiler builtin
#elif defined(__aarch64__) || defined(__arm__)
  __asm__ __volatile__("yield");
#endif
#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
  _mm_pause();
#endif
}

namespace console {

enum class Color : u8 {
  Black = 0x0,
  DarkBlue = 0x1,
  DarkGreen = 0x2,
  DarkCyan = 0x3,
  DarkRed = 0x4,
  DarkMagenta = 0x5,
  DarkYellow = 0x6,
  Gray = 0x7,
  DarkGray = 0x8,
  Blue = 0x9,
  Green = 0xA,
  Cyan = 0xB,
  Red = 0xC,
  Magenta = 0xD,
  Yellow = 0xE,
  White = 0xF,
};

constexpr MOSAIC_INLINE u16 MakeColor(Color fg, Color bg = Color::Black) noexcept {
  return static_cast<u16>((static_cast<u16>(bg) << 4) | static_cast<u16>(fg));
}

MOSAIC_BASE_API bool Initialize();
MOSAIC_BASE_API void Close();

/// Mirrors a line to an attached debugger's output window (Windows: OutputDebugStringA while
/// IsDebuggerPresent). No-op elsewhere.
MOSAIC_BASE_API void WriteDebugger(std::string_view msg);

MOSAIC_BASE_API u32 Write(std::string_view msg, u16 color = MakeColor(Color::Gray));
MOSAIC_BASE_API u32 WriteError(std::string_view msg, u16 color = MakeColor(Color::Red));

} // namespace console

} // namespace mosaic::platform
