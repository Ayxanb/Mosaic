/* Crash reporter: lock-free, allocation-free crash handlers for Windows
   (minidumps) and POSIX (async-signal-safe crash logs + backtraces), plus
   std::terminate integration. Dumps embed the logger's breadcrumb ring
   (logging::ReadCrashBreadcrumbs), the single record of recent activity. */

#include <mosaic/core/crash_reporter.hpp>
#include <mosaic/base/logging.hpp>
#include <mosaic/platform/filesystem.hpp>
#include <mosaic/platform/platform.hpp>

#include "core_log.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <string>
#include <typeinfo>

#if __has_include(<cxxabi.h>)
#include <cxxabi.h>
#endif

#if !defined(MOSAIC_PLATFORM_WINDOWS) && (defined(__GLIBC__) || defined(__APPLE__))
#include <execinfo.h>
#endif

#ifdef MOSAIC_PLATFORM_WINDOWS
/* clang-format off */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
/* clang-format on */
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace mosaic::crash {
namespace {

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || defined(__SANITIZE_MEMORY__)
#define MOSAIC_CRASH_UNDER_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) ||                         \
    __has_feature(memory_sanitizer)
#define MOSAIC_CRASH_UNDER_SANITIZER 1
#else
#define MOSAIC_CRASH_UNDER_SANITIZER 0
#endif
#else
#define MOSAIC_CRASH_UNDER_SANITIZER 0
#endif

std::string g_dump_dir;
std::atomic<bool> g_installed{false};
std::mutex g_install_mutex;
std::atomic<bool> g_fatal_hook_fired{false};
std::terminate_handler g_prev_terminate = nullptr;

#if (defined(__cpp_exceptions) || defined(_CPPUNWIND)) && (defined(__cpp_rtti) || defined(_CPPRTTI))
std::string DemangledName(const std::type_info &ti) {
#if __has_include(<cxxabi.h>)
  int status = 0;
  char *demangled = abi::__cxa_demangle(ti.name(), nullptr, nullptr, &status);
  if (status == 0 && demangled) {
    std::string out = demangled;
    std::free(demangled);
    return out;
  }
#endif
  return ti.name();
}
#endif

#ifdef MOSAIC_PLATFORM_WINDOWS

wchar_t g_dump_dir_wide[MAX_PATH] = {};
char g_dump_dir_utf8[MAX_PATH * 3] = {};

std::string PathToUtf8(const std::filesystem::path &p) {
  const auto u8 = p.u8string();
  return std::string(reinterpret_cast<const char *>(u8.data()), u8.size());
}

void CacheDumpDirBuffers(const std::filesystem::path &dir) {
  const std::wstring w = dir.wstring();
  const size_t wlen = std::min<size_t>(w.size(), MAX_PATH - 1u);
  if (wlen > 0u)
    std::memcpy(g_dump_dir_wide, w.data(), wlen * sizeof(wchar_t));
  g_dump_dir_wide[wlen] = L'\0';

  const std::string u8 = PathToUtf8(dir);
  const size_t ulen = std::min<size_t>(u8.size(), sizeof(g_dump_dir_utf8) - 1u);
  if (ulen > 0u)
    std::memcpy(g_dump_dir_utf8, u8.data(), ulen);
  g_dump_dir_utf8[ulen] = '\0';
}

size_t AppendLiteral(char *out, size_t cap, size_t pos, const char *text) noexcept {
  if (out == nullptr || text == nullptr || pos + 1u >= cap)
    return pos;
  const size_t len = std::strlen(text);
  const size_t copy_len = std::min<size_t>(len, (cap - 1u) - pos);
  if (copy_len > 0u)
    std::memcpy(out + pos, text, copy_len);
  pos += copy_len;
  out[pos] = '\0';
  return pos;
}

/* DbgHelp may acquire process locks. Run fatal dumps on a dedicated stack.
   Populates `out_utf8_path` when provided. */
bool WriteDumpNoAlloc(const char *cause, EXCEPTION_POINTERS *ep, char *out_utf8_path,
                      size_t out_utf8_cap, DWORD thread_id = GetCurrentThreadId()) noexcept {
  if (out_utf8_path != nullptr && out_utf8_cap > 0u)
    out_utf8_path[0] = '\0';

  wchar_t dir_wide[MAX_PATH] = {};
  if (g_dump_dir_wide[0] != L'\0') {
    std::wcsncpy(dir_wide, g_dump_dir_wide, MAX_PATH - 1u);
    dir_wide[MAX_PATH - 1u] = L'\0';
  } else {
    const DWORD cwd_len = GetCurrentDirectoryW(MAX_PATH - 16u, dir_wide);
    if (cwd_len == 0u || cwd_len >= MAX_PATH - 16u)
      return false;
    std::wcsncat(dir_wide, L"\\crashes", MAX_PATH - 1u - cwd_len);
    CreateDirectoryW(dir_wide, nullptr);
  }

  SYSTEMTIME st{};
  GetLocalTime(&st);

  wchar_t wide_full[MAX_PATH * 2] = {};
  const int w_written = _snwprintf(wide_full, (sizeof(wide_full) / sizeof(wchar_t)) - 1u,
                                   L"%ls\\crash_%04u%02u%02u_%02u%02u%02u_%03u_p%lu.dmp", dir_wide,
                                   st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                                   st.wMilliseconds, GetCurrentProcessId());
  if (w_written <= 0)
    return false;
  wide_full[(sizeof(wide_full) / sizeof(wchar_t)) - 1u] = L'\0';

  HANDLE file = CreateFileW(wide_full, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE)
    return false;

  MINIDUMP_EXCEPTION_INFORMATION mei{};
  mei.ThreadId = thread_id;
  if (ep != nullptr)
    mei.ExceptionPointers = ep;

  const MINIDUMP_TYPE dump_type =
      static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithDataSegs | MiniDumpWithHandleData |
                                 MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);

  /* Embed lock-free crash breadcrumbs and recent logger lines in a fixed stack
     comment buffer with zero heap allocations and zero mutex locks. */
  static thread_local char comment[16384];
  comment[0] = '\0';
  size_t pos = 0u;
  pos = AppendLiteral(comment, sizeof(comment), pos, "cause: ");
  pos = AppendLiteral(comment, sizeof(comment), pos, cause != nullptr ? cause : "unknown");
  pos = AppendLiteral(comment, sizeof(comment), pos, "\n--- Recent Log Lines ---\n");
  if (pos + 1u < sizeof(comment)) {
    pos += mosaic::logging::ReadCrashBreadcrumbs(comment + pos, sizeof(comment) - pos);
  }

  MINIDUMP_USER_STREAM user_stream{};
  user_stream.Type = CommentStreamA;
  user_stream.BufferSize = static_cast<ULONG>(pos);
  user_stream.Buffer = comment;
  MINIDUMP_USER_STREAM_INFORMATION user_stream_info{1u, &user_stream};

  static std::atomic_flag minidump_lock = ATOMIC_FLAG_INIT;
  while (minidump_lock.test_and_set(std::memory_order_acquire)) {
    platform::CpuRelax();
  }
  const BOOL ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, dump_type,
                                    ep != nullptr ? &mei : nullptr, &user_stream_info, nullptr);
  minidump_lock.clear(std::memory_order_release);

  CloseHandle(file);

  if (ok && out_utf8_path != nullptr && out_utf8_cap > 0u) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide_full, -1, out_utf8_path,
                                      static_cast<int>(out_utf8_cap), nullptr, nullptr);
    if (n <= 0)
      out_utf8_path[0] = '\0';
  }
  return ok != FALSE;
}

HANDLE dump_request = nullptr;
HANDLE dump_done = nullptr;
HANDLE dump_shutdown = nullptr;
HANDLE dump_worker = nullptr;
LPTOP_LEVEL_EXCEPTION_FILTER g_prev_exception_filter = nullptr;
std::atomic_flag dump_claimed = ATOMIC_FLAG_INIT;
EXCEPTION_POINTERS *fault_info = nullptr;
DWORD fault_thread = 0;

DWORD WINAPI DumpWorker(void *) {
  HANDLE handles[2] = {dump_request, dump_shutdown};
  const DWORD wait_res = WaitForMultipleObjects(2u, handles, FALSE, INFINITE);
  if (wait_res == WAIT_OBJECT_0) {
    WriteDumpNoAlloc(fault_info ? "unhandled_exception" : "std_terminate", fault_info, nullptr, 0u,
                     fault_thread);
    SetEvent(dump_done);
  }
  return 0;
}

void RequestDump(EXCEPTION_POINTERS *info) noexcept {
  if (!dump_request || !dump_done)
    return;
  if (!dump_claimed.test_and_set()) {
    fault_thread = GetCurrentThreadId();
    fault_info = info;
    SetEvent(dump_request);
  }
  WaitForSingleObject(dump_done, 15000);
}

LONG WINAPI UnhandledFilter(EXCEPTION_POINTERS *info) {
  RequestDump(info);
  return EXCEPTION_EXECUTE_HANDLER;
}

/* Strictly lock-free and allocation-free terminate handler: avoids std::string,
   MOSAIC_LOG_FATAL, and logging::Flush() mutexes that could deadlock or corrupt state
   during abnormal termination. */
[[noreturn]] void TerminateHandler() {
  if (!g_fatal_hook_fired.exchange(true, std::memory_order_acq_rel)) {
    logging::RecordCrashBreadcrumb(logging::Priority::Fatal, logcat::LogCrash,
                                   "std::terminate invoked");
    RequestDump(nullptr);
  }
  std::abort();
}

/* MOSAIC_LOG_FATAL hook. The logger has already flushed; write a dump named after the
   fatal message on this thread, then return so the caller aborts. */
void FatalLogHook(const char *message) noexcept {
  if (!g_fatal_hook_fired.exchange(true, std::memory_order_acq_rel)) {
    if (dump_worker != nullptr) {
      RequestDump(nullptr);
    } else {
      char path_buf[MAX_PATH * 3] = {};
      (void)WriteDumpNoAlloc(message, nullptr, path_buf, sizeof(path_buf));
    }
  }
}

#else /* POSIX (Linux / macOS) */

char g_crash_log_path[1024] = {};
std::atomic<bool> g_in_signal_handler{false};
constexpr int kTrackedSignals[] = {SIGSEGV, SIGABRT, SIGFPE, SIGILL, SIGBUS};
struct sigaction g_prev_sigactions[std::size(kTrackedSignals)]{};
bool g_sigaction_replaced[std::size(kTrackedSignals)]{};
struct ThreadAltStackGuard {
  std::byte buffer[128 * 1024];
  bool checked = false;
  bool owns_stack = false;

  void Ensure() noexcept {
    if (checked)
      return;
    checked = true;
    stack_t current{};
    if (::sigaltstack(nullptr, &current) == 0 && (current.ss_flags & SS_DISABLE)) {
      stack_t stack{};
      stack.ss_sp = buffer;
      stack.ss_size = sizeof(buffer);
      stack.ss_flags = 0;
      if (::sigaltstack(&stack, nullptr) == 0)
        owns_stack = true;
    }
  }

  ~ThreadAltStackGuard() noexcept {
    if (owns_stack) {
      stack_t disable{};
      disable.ss_flags = SS_DISABLE;
      (void)::sigaltstack(&disable, nullptr);
    }
  }
};

void SafeWriteAll(int fd, const char *buf, size_t len) noexcept {
  size_t offset = 0u;
  while (offset < len) {
    const ssize_t n = ::write(fd, buf + offset, len - offset);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      break;
    offset += static_cast<size_t>(n);
  }
}

void SafeWriteCStr(int fd, const char *s) noexcept { SafeWriteAll(fd, s, std::strlen(s)); }

void SafeWriteInt(int fd, int value) noexcept {
  char buf[32];
  size_t idx = sizeof(buf);
  unsigned int v = 0u;
  bool neg = false;
  if (value < 0) {
    neg = true;
    v = static_cast<unsigned int>(-(value + 1)) + 1u;
  } else {
    v = static_cast<unsigned int>(value);
  }
  do {
    buf[--idx] = static_cast<char>('0' + (v % 10u));
    v /= 10u;
  } while (v != 0u);
  if (neg)
    buf[--idx] = '-';
  SafeWriteAll(fd, buf + idx, sizeof(buf) - idx);
}

const char *SignalName(int sig) noexcept {
  switch (sig) {
  case SIGSEGV:
    return "SIGSEGV";
  case SIGABRT:
    return "SIGABRT";
  case SIGFPE:
    return "SIGFPE";
  case SIGILL:
    return "SIGILL";
  case SIGBUS:
    return "SIGBUS";
  default:
    return "UNKNOWN";
  }
}

void SafeWriteHexPtr(int fd, const void *ptr) noexcept {
  constexpr char kHex[] = "0123456789abcdef";
  uintptr_t v = reinterpret_cast<uintptr_t>(ptr);
  char buf[2 + sizeof(uintptr_t) * 2];
  buf[0] = '0';
  buf[1] = 'x';
  for (size_t i = sizeof(uintptr_t) * 2; i > 0u; --i) {
    buf[2 + i - 1u] = kHex[v & 0xfu];
    v >>= 4u;
  }
  SafeWriteAll(fd, buf, sizeof(buf));
}

void WriteCrashReportToFd(int fd, int sig, const siginfo_t *info) noexcept {
  SafeWriteCStr(fd, "\n=== MOSAIC CRASH REPORT ===\nSignal: ");
  SafeWriteCStr(fd, SignalName(sig));
  SafeWriteCStr(fd, " (");
  SafeWriteInt(fd, sig);
  SafeWriteCStr(fd, ")");
  if (info != nullptr) {
    SafeWriteCStr(fd, " fault_addr=");
    SafeWriteHexPtr(fd, info->si_addr);
  }
  SafeWriteCStr(fd, "\n--- Recent Log Lines ---\n");
  static char log_buf[16384];
  const size_t log_len = mosaic::logging::ReadCrashBreadcrumbs(log_buf, sizeof(log_buf));
  if (log_len > 0u)
    SafeWriteAll(fd, log_buf, log_len);
}

void PosixSignalHandler(int sig, siginfo_t *info, void *) {
  static_assert(std::atomic<bool>::is_always_lock_free);
  if (g_in_signal_handler.exchange(true, std::memory_order_acq_rel)) {
    /* The primary re-raises with default disposition after closing the log. */
    for (;;)
      ::pause();
  }
  const int file = g_crash_log_path[0] != '\0'
                       ? ::open(g_crash_log_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)
                       : -1;
  const int outputs[] = {file, STDERR_FILENO};
  for (const int fd : outputs)
    WriteCrashReportToFd(fd, sig, info);
#if defined(__GLIBC__) || defined(__APPLE__)
  /* Last, because the unwinder takes locks and can hang after a crash that holds one. */
  void *frames[64];
  const int count = ::backtrace(frames, 64);
  for (const int fd : outputs) {
    SafeWriteCStr(fd, "--- Backtrace ---\n");
    ::backtrace_symbols_fd(frames, count, fd);
  }
#endif
  for (const int fd : outputs)
    SafeWriteCStr(fd, "=== END CRASH REPORT ===\n");
  if (file >= 0)
    ::close(file);
  /* Restore default disposition and re-raise so the OS generates the core dump
     and reports the exact terminating signal. */
  struct sigaction sa = {};
  sa.sa_handler = SIG_DFL;
  sigemptyset(&sa.sa_mask);
  ::sigaction(sig, &sa, nullptr);
  ::raise(sig);
}

/* Strictly lock-free and allocation-free terminate handler: avoids std::string,
   MOSAIC_LOG_FATAL, and logging::Flush() mutexes. Subsequent std::abort() triggers
   PosixSignalHandler(SIGABRT) to emit the full crash report safely. */
[[noreturn]] void TerminateHandler() {
  if (!g_fatal_hook_fired.exchange(true, std::memory_order_acq_rel)) {
    logging::RecordCrashBreadcrumb(logging::Priority::Fatal, logcat::LogCrash,
                                   "std::terminate invoked");
    SafeWriteCStr(STDERR_FILENO, "\n[CrashReporter] std::terminate invoked\n");
  }
  std::abort();
}

#endif /* MOSAIC_PLATFORM_WINDOWS */

} /* namespace */

void Install(const char *app_name) {
  if (g_installed.load(std::memory_order_acquire))
    return;

  std::scoped_lock install_lock(g_install_mutex);
  if (g_installed.load(std::memory_order_relaxed))
    return;

  const char *safe_name = (app_name != nullptr && *app_name != '\0') ? app_name : "Mosaic";
  g_dump_dir.clear();

#ifdef MOSAIC_PLATFORM_WINDOWS

  if (const std::string root = platform::fs::UserDataDir(safe_name); !root.empty()) {
    const std::filesystem::path dir = PathFromUtf8<std::filesystem::path>(root) / "crashes";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (!ec) {
      g_dump_dir = PathToUtf8(dir);
      CacheDumpDirBuffers(dir);
    }
  }

  dump_claimed.clear();
  g_fatal_hook_fired.store(false, std::memory_order_relaxed);
  dump_request = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  dump_done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  dump_shutdown = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  dump_worker = (dump_request && dump_done && dump_shutdown)
                    ? CreateThread(nullptr, 0, DumpWorker, nullptr, 0, nullptr)
                    : nullptr;
  if (dump_worker) {
    g_prev_exception_filter = SetUnhandledExceptionFilter(UnhandledFilter);
  } else {
    if (dump_request)
      CloseHandle(dump_request);
    if (dump_done)
      CloseHandle(dump_done);
    if (dump_shutdown)
      CloseHandle(dump_shutdown);
    dump_request = dump_done = dump_shutdown = nullptr;
  }
  g_prev_terminate = std::set_terminate(TerminateHandler);
  logging::SetFatalHook(&FatalLogHook);
  g_installed.store(true, std::memory_order_release);
  MOSAIC_LOG_INFO(logcat::LogCrash, "Crash handler installed; dumps go to '{}'", g_dump_dir);
#else

  g_crash_log_path[0] = '\0';
  if (const std::string root = platform::fs::UserDataDir(safe_name); !root.empty()) {
    const std::filesystem::path dir = PathFromUtf8<std::filesystem::path>(root) / "crashes";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (!ec) {
      g_dump_dir = dir.string();
      const std::string log_file =
          (dir / ("crash_" + std::to_string(::getpid()) + ".log")).string();
      const size_t copied = log_file.copy(g_crash_log_path, sizeof(g_crash_log_path) - 1u);
      g_crash_log_path[copied] = '\0';
    }
  }

  InstallThreadStack();

#if defined(__GLIBC__) || defined(__APPLE__)
  /* The first call loads the unwinder and allocates, which a signal handler must not do. */
  void *frame[1];
  (void)::backtrace(frame, 1);
#endif

  struct sigaction sa = {};
  sa.sa_sigaction = PosixSignalHandler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_ONSTACK | SA_SIGINFO;

  g_fatal_hook_fired.store(false, std::memory_order_relaxed);
  for (size_t i = 0; i < std::size(kTrackedSignals); ++i) {
    const int sig = kTrackedSignals[i];
    g_sigaction_replaced[i] = false;
#if MOSAIC_CRASH_UNDER_SANITIZER
    struct sigaction prev = {};
    if (::sigaction(sig, nullptr, &prev) == 0 &&
        ((prev.sa_flags & SA_SIGINFO) != 0 ||
         (prev.sa_handler != SIG_DFL && prev.sa_handler != SIG_IGN))) {
      continue;
    }
#endif
    if (::sigaction(sig, &sa, &g_prev_sigactions[i]) == 0) {
      g_sigaction_replaced[i] = true;
    }
  }

  g_prev_terminate = std::set_terminate(TerminateHandler);
  g_installed.store(true, std::memory_order_release);
  MOSAIC_LOG_INFO(logcat::LogCrash, "Crash handler installed; reports go to '{}'", g_dump_dir);
#endif
}

bool IsInstalled() noexcept { return g_installed.load(std::memory_order_acquire); }

void Uninstall() noexcept {
  if (!g_installed.load(std::memory_order_acquire))
    return;

  std::scoped_lock install_lock(g_install_mutex);
  if (!g_installed.load(std::memory_order_relaxed))
    return;

  std::set_terminate(g_prev_terminate);
  g_prev_terminate = nullptr;
  logging::SetFatalHook(nullptr);

#ifdef MOSAIC_PLATFORM_WINDOWS
  if (dump_worker != nullptr) {
    SetUnhandledExceptionFilter(g_prev_exception_filter);
    g_prev_exception_filter = nullptr;
    if (dump_shutdown != nullptr) {
      SetEvent(dump_shutdown);
    }
    (void)WaitForSingleObject(dump_worker, 5000);
    CloseHandle(dump_worker);
    dump_worker = nullptr;
  }
  if (dump_request != nullptr) {
    CloseHandle(dump_request);
    dump_request = nullptr;
  }
  if (dump_done != nullptr) {
    CloseHandle(dump_done);
    dump_done = nullptr;
  }
  if (dump_shutdown != nullptr) {
    CloseHandle(dump_shutdown);
    dump_shutdown = nullptr;
  }
  dump_claimed.clear();
#else
  for (size_t i = 0; i < std::size(kTrackedSignals); ++i) {
    if (g_sigaction_replaced[i]) {
      (void)::sigaction(kTrackedSignals[i], &g_prev_sigactions[i], nullptr);
      g_sigaction_replaced[i] = false;
    }
  }
  g_in_signal_handler.store(false, std::memory_order_relaxed);
#endif

  g_installed.store(false, std::memory_order_release);
}

void InstallThreadStack() noexcept {
#ifndef MOSAIC_PLATFORM_WINDOWS
  static thread_local ThreadAltStackGuard guard;
  guard.Ensure();
#endif
}

const std::string &CrashDumpDir() { return g_dump_dir; }

std::string DescribeCurrentException() {
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
  const std::exception_ptr active = std::current_exception();
  if (!active)
    return "<no active exception>";
  try {
    std::rethrow_exception(active);
  } catch (const std::exception &e) {
#if defined(__cpp_rtti) || defined(_CPPRTTI)
    return DemangledName(typeid(e)) + ": " + e.what();
#else
    return std::string("std::exception: ") + e.what();
#endif
  } catch (...) {
    return "<non-std exception>";
  }
#else
  return "<exceptions disabled>";
#endif
}

std::string WriteMiniDump(const char *cause) {
#ifdef MOSAIC_PLATFORM_WINDOWS
  char path_buf[MAX_PATH * 3] = {};
  if (WriteDumpNoAlloc(cause, nullptr, path_buf, sizeof(path_buf)))
    return std::string(path_buf);
  return {};
#else
  (void)cause;
  return {};
#endif
}

} /* namespace mosaic::crash */
