/* platform::console lives in mosaic_base beside the logger that writes through it. */
#include <mosaic/base/console.hpp>

#ifdef MOSAIC_PLATFORM_WINDOWS

/* clang-format off */
#include <windows.h>
/* clang-format on */

#include <cstdio>
#include <cstring>

namespace mosaic::platform {

namespace console {

static HANDLE s_stdout = nullptr;
static HANDLE s_stderr = nullptr;
static WORD s_default_attrs = 0;

bool Initialize() {
  s_stdout = GetStdHandle(STD_OUTPUT_HANDLE);
  s_stderr = GetStdHandle(STD_ERROR_HANDLE);

  CONSOLE_SCREEN_BUFFER_INFO info{};
  if (s_stdout != INVALID_HANDLE_VALUE && GetConsoleScreenBufferInfo(s_stdout, &info))
    s_default_attrs = info.wAttributes;

  /* Enable VT processing for ANSI sequences. Best-effort. */
  DWORD mode = 0;
  if (s_stdout != INVALID_HANDLE_VALUE && GetConsoleMode(s_stdout, &mode))
    SetConsoleMode(s_stdout, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
  return true;
}

void Close() {
  if (s_stdout != INVALID_HANDLE_VALUE && s_default_attrs)
    SetConsoleTextAttribute(s_stdout, s_default_attrs);
  s_stdout = nullptr;
  s_stderr = nullptr;
}

void WriteDebugger(std::string_view msg) {
  if (msg.empty() || !IsDebuggerPresent())
    return;
  char buf[1024];
  const size_t n = msg.size() < sizeof(buf) - 1u ? msg.size() : sizeof(buf) - 1u;
  std::memcpy(buf, msg.data(), n);
  buf[n] = '\0';
  OutputDebugStringA(buf);
}

static u32 WriteTo(HANDLE h, std::string_view msg, u16 color) {
  /* Before platform::Initialize (early launch logs) the cached handles are
     null - fall back to the CRT stream so those messages aren't lost. */
  if (!h) {
    std::fwrite(msg.data(), 1, msg.size(), stderr);
    return static_cast<u32>(msg.size());
  }
  if (h == INVALID_HANDLE_VALUE)
    return 0;
  SetConsoleTextAttribute(h, static_cast<WORD>(color));
  DWORD written = 0;
  WriteFile(h, msg.data(), static_cast<DWORD>(msg.size()), &written, nullptr);
  if (s_default_attrs)
    SetConsoleTextAttribute(h, s_default_attrs);
  return static_cast<u32>(written);
}

u32 Write(std::string_view msg, u16 color) { return WriteTo(s_stdout, msg, color); }
u32 WriteError(std::string_view msg, u16 color) { return WriteTo(s_stderr, msg, color); }

} /* namespace console */

} /* namespace mosaic::platform */

#endif /* MOSAIC_PLATFORM_WINDOWS */
