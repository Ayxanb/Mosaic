#pragma once

#include <mosaic/base/defines.hpp>

#ifdef MOSAIC_PLATFORM_WINDOWS
/* clang-format off */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <timeapi.h>
/* clang-format on */
#define MOSAIC_WINDOWS_TU 1

#include <cstdio>
#include <string>

namespace mosaic::platform {

/* "<system message> (0x<code>)" for a GetLastError() value, without the
   trailing CR/LF FormatMessage appends. */
inline std::string Win32ErrorText(DWORD code) {
  char buf[256] = {};
  DWORD n = ::FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                             code, 0, buf, static_cast<DWORD>(sizeof(buf)), nullptr);
  while (n > 0u &&
         (buf[n - 1u] == '\r' || buf[n - 1u] == '\n' || buf[n - 1u] == ' ' || buf[n - 1u] == '.'))
    --n;
  char code_buf[16];
  (void)std::snprintf(code_buf, sizeof(code_buf), "0x%08lX", static_cast<unsigned long>(code));
  return n > 0u ? std::string(buf, n) + " (" + code_buf + ")" : std::string("error ") + code_buf;
}

} /* namespace mosaic::platform */
#else
#define MOSAIC_WINDOWS_TU 0
#endif
