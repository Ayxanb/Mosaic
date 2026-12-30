#pragma once

// Leveled, categorized std::format logging interface: Priority, LogCategory,
// the MOSAIC_LOG_* macros, Flush(), lock-free crash breadcrumbs, and the declarations
// of Initialize/Shutdown, the file sink, level specs and the category registry.
// The sinks are implemented in mosaic::core.
//
// Every log call names a LogCategory. Define one per subsystem at namespace
// scope with MOSAIC_LOG_CATEGORY and log through it:
//
// MOSAIC_LOG_CATEGORY(LogAudio, "Audio", ::mosaic::logging::Priority::Trace);
// MOSAIC_LOG_WARN(LogAudio, "Device lost; continuing in silent mode");
//
// Format strings are compile-time checked std::format_string literals. Text
// that is already formatted (driver messages, OS error strings) goes through
// MOSAIC_LOG_TEXT. Messages carry no trailing newline.
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/path_arg.hpp>

#include <atomic>
#include <format>
#include <source_location>
#include <string>
#include <string_view>
#include <vector>

namespace mosaic::logging {

enum class Priority : u8 { Trace, Debug, Info, Warning, Error, Fatal };

/// Process-wide floor applied on top of every category's own level. Info by default, so Trace and
/// Debug are off until it is lowered.
MOSAIC_BASE_API extern std::atomic<Priority> g_min_priority;

[[nodiscard]] inline bool IsLevelEnabled(Priority p) noexcept {
  return p >= g_min_priority.load(std::memory_order_relaxed);
}

/// Named per-subsystem channel with a relaxed-atomic level so disabled calls short-circuit before
/// argument evaluation or formatting. Construction links the category into the process registry
/// (FindCategory, ApplyLevelSpec); destruction unlinks it, so a category may live in a module that
/// unloads. `name` must point to storage that outlives the category (a literal).
struct LogCategory {
  const char *const name;
  const Priority default_priority;
  std::atomic<Priority> min_priority;
  LogCategory *next_registered = nullptr;

  MOSAIC_BASE_API explicit LogCategory(const char *category_name,
                                       Priority default_level = Priority::Trace) noexcept;
  MOSAIC_BASE_API ~LogCategory();

  LogCategory(const LogCategory &) = delete;
  LogCategory &operator=(const LogCategory &) = delete;
  LogCategory(LogCategory &&) = delete;
  LogCategory &operator=(LogCategory &&) = delete;

  [[nodiscard]] bool IsEnabled(Priority p) const noexcept {
    return p >= min_priority.load(std::memory_order_relaxed) && IsLevelEnabled(p);
  }

  MOSAIC_BASE_API void SetMinPriority(Priority p) noexcept;

  [[nodiscard]] Priority GetMinPriority() const noexcept {
    return min_priority.load(std::memory_order_relaxed);
  }
};

/// Fan-out target. Write() is called from the logger thread (or the calling thread before
/// Initialize) with one fully formatted line ending in '\n'.
struct Sink {
  virtual ~Sink() noexcept = default;
  virtual void Write(Priority priority, std::string_view formatted_line) = 0;
};

/// Starts the background writer. Idempotent; returns false only if the writer thread cannot start.
MOSAIC_BASE_API bool Initialize();
/// Drains the queue, stops the writer, closes the file sink and removes every registered sink.
/// Idempotent.
MOSAIC_BASE_API void Shutdown();
[[nodiscard]] MOSAIC_BASE_API bool IsInitialized() noexcept;

/// The logger does not own sinks. Write must not call back into the logger.
MOSAIC_BASE_API void AddSink(Sink *);
/// Flushes, then detaches; the sink may be destroyed afterwards.
MOSAIC_BASE_API void RemoveSink(Sink *);

/// Enable, redirect or disable (empty path) the file sink. Each open starts a new session: an
/// existing non-empty file is rotated to `<path>.1` (older backups shift up, the oldest beyond the
/// backup limit is removed) and the file is recreated with a "Log opened <ISO-8601 time>" header
/// line. The parent directory is created if missing. Callable before or after Initialize(). Returns
/// an error if the file cannot be opened; the file sink is then disabled and console output
/// continues.
[[nodiscard]] MOSAIC_BASE_API VoidResult SetLogFile(PathArg path);

/// Path of the active file sink, empty when file logging is off.
[[nodiscard]] MOSAIC_BASE_API std::string LogFilePath();

/// Size-based rotation within a session. When the active file would exceed `max_bytes` it is
/// rotated exactly like a session start. `max_bytes == 0` disables size rotation. Default: 16 MiB,
/// 3 backup files.
MOSAIC_BASE_API void SetLogFileRotation(u64 max_bytes, u32 max_backup_files);

/// Console sink toggle (default on).
MOSAIC_BASE_API void SetConsoleOutput(bool enabled) noexcept;

/// Short label printed in the thread column for lines logged by the calling thread (truncated to 11
/// bytes), e.g. "main" or "w03". Threads that never set one print "t<N>" with N assigned in
/// first-log order.
MOSAIC_BASE_API void SetCurrentThreadName(std::string_view name) noexcept;

/// "trace" | "debug" | "info" | "warn" | "warning" | "error" | "fatal" (case insensitive).
[[nodiscard]] MOSAIC_BASE_API Result<Priority> ParsePriority(std::string_view text);
[[nodiscard]] MOSAIC_BASE_API std::string_view PriorityName(Priority p) noexcept;

/// Applies a level spec: a comma-separated list where a bare level sets the global floor and
/// `Category:level` (or `Category=level`) sets one category, e.g. "info,Rhi:debug,Audio:warn".
/// Category names are case-insensitive. The whole spec is validated before anything changes; an
/// unknown category or level returns an error naming the valid choices.
[[nodiscard]] MOSAIC_BASE_API VoidResult ApplyLevelSpec(std::string_view spec);

/// Restores every registered category to its default level.
MOSAIC_BASE_API void ResetCategoryLevels() noexcept;

/// Registered category lookup (case-insensitive). The pointer is valid while the owning module
/// stays loaded.
[[nodiscard]] MOSAIC_BASE_API LogCategory *FindCategory(std::string_view name) noexcept;
/// Sorted names of all registered categories.
[[nodiscard]] MOSAIC_BASE_API std::vector<std::string> CategoryNames();

/// Called by FatalTerminate after flushing, with the fatal message, before abort. The crash
/// reporter installs one that writes a minidump. Pass nullptr to clear.
using FatalHook = void (*)(const char *message) noexcept;
MOSAIC_BASE_API void SetFatalHook(FatalHook hook) noexcept;

/// Appends one entry to the crash breadcrumb ring only (no sinks). Lock-free and allocation-free:
/// safe inside signal, terminate and crash handlers.
MOSAIC_BASE_API void RecordCrashBreadcrumb(Priority priority, const LogCategory &cat,
                                           std::string_view message) noexcept;

struct Stats {
  u64 lines = 0u;            // entries accepted since process start
  u64 blocked_enqueues = 0u; // producer waits because the queue was full
  u64 truncated = 0u;        // messages cut to the per-entry byte limit
};
[[nodiscard]] MOSAIC_BASE_API Stats GetStats() noexcept;

/// Blocks until all log entries enqueued prior to this call have been drained to every sink and
/// flushed to disk.
MOSAIC_BASE_API void Flush();

/// Copies the most recent formatted log lines (oldest to newest) from the lock-free static crash
/// breadcrumb ring into `out_buffer`. Performs zero mutex locks and zero heap allocations; safe
/// inside crash/signal handlers. Returns bytes written excluding the trailing NUL terminator.
MOSAIC_BASE_API size_t ReadCrashBreadcrumbs(char *out_buffer, size_t out_capacity) noexcept;

namespace detail {

/// Call-site location carried with every entry. `file` may be any path form; only its basename is
/// recorded, and only for Error and Fatal.
struct SourceLoc {
  const char *file = nullptr;
  u32 line = 0u;
};

[[nodiscard]] inline SourceLoc ToLoc(const std::source_location &loc) noexcept {
  return SourceLoc{loc.file_name(), static_cast<u32>(loc.line())};
}

/// Formats into a bounded stack buffer (no heap) and enqueues. `fmt` must come from a
/// std::format_string the compiler has already validated.
MOSAIC_BASE_API void LogV(const LogCategory &cat, Priority priority, SourceLoc loc,
                          std::string_view fmt, std::format_args args);
/// Enqueues already-formatted text verbatim.
MOSAIC_BASE_API void LogText(const LogCategory &cat, Priority priority, SourceLoc loc,
                             std::string_view text);

/// Flushes every sink, runs the fatal hook (crash dump) and aborts. Called by MOSAIC_LOG_FATAL
/// after the message is enqueued.
[[noreturn]] MOSAIC_BASE_API void FatalTerminate() noexcept;

/// Returns true at most once per `interval_ms` for the call site owning `last_ms` (steady clock,
/// milliseconds).
[[nodiscard]] MOSAIC_BASE_API bool RateLimitAllow(std::atomic<u64> &last_ms,
                                                  u32 interval_ms) noexcept;

template <typename... Args>
void LogFormatted(const LogCategory &cat, Priority priority, SourceLoc loc,
                  std::format_string<Args...> fmt, Args &&...args) {
  LogV(cat, priority, loc, fmt.get(), std::make_format_args(args...));
}

} // namespace detail

/// Defines a namespace-scope category object `var` registered under `name`. Declare it once per
/// subsystem in a module-private header.
#define MOSAIC_LOG_CATEGORY(var, name, default_priority)                                           \
  inline ::mosaic::logging::LogCategory var { name, default_priority }

#define MOSAIC_LOG(cat, priority, fmt, ...)                                                        \
  do {                                                                                             \
    if ((cat).IsEnabled(priority)) {                                                               \
      ::mosaic::logging::detail::LogFormatted(                                                     \
          (cat), (priority), ::mosaic::logging::detail::ToLoc(std::source_location::current()),    \
          fmt __VA_OPT__(, ) __VA_ARGS__);                                                         \
    }                                                                                              \
  } while (0)

/// Already-formatted text (e.g. a driver-supplied message).
#define MOSAIC_LOG_TEXT(cat, priority, text)                                                       \
  do {                                                                                             \
    if ((cat).IsEnabled(priority)) {                                                               \
      ::mosaic::logging::detail::LogText(                                                          \
          (cat), (priority), ::mosaic::logging::detail::ToLoc(std::source_location::current()),    \
          (text));                                                                                 \
    }                                                                                              \
  } while (0)

/// Logs the first time this call site is reached while enabled; later hits are dropped.
#define MOSAIC_LOG_ONCE(cat, priority, fmt, ...)                                                   \
  do {                                                                                             \
    static ::std::atomic<bool> mosaic_log_once_fired_{false};                                      \
    if ((cat).IsEnabled(priority) &&                                                               \
        !mosaic_log_once_fired_.exchange(true, ::std::memory_order_relaxed)) {                     \
      ::mosaic::logging::detail::LogFormatted(                                                     \
          (cat), (priority), ::mosaic::logging::detail::ToLoc(std::source_location::current()),    \
          fmt __VA_OPT__(, ) __VA_ARGS__);                                                         \
    }                                                                                              \
  } while (0)

/// Logs at most once every `seconds` for this call site.
#define MOSAIC_LOG_EVERY_SEC(cat, priority, seconds, fmt, ...)                                     \
  do {                                                                                             \
    static ::std::atomic<::u64> mosaic_log_last_ms_{0u};                                           \
    if ((cat).IsEnabled(priority) &&                                                               \
        ::mosaic::logging::detail::RateLimitAllow(mosaic_log_last_ms_,                             \
                                                  static_cast<::u32>((seconds) * 1000u))) {        \
      ::mosaic::logging::detail::LogFormatted(                                                     \
          (cat), (priority), ::mosaic::logging::detail::ToLoc(std::source_location::current()),    \
          fmt __VA_OPT__(, ) __VA_ARGS__);                                                         \
    }                                                                                              \
  } while (0)

/// Trace and Debug compile out of release builds (the compile-time ceiling); Info and above are
/// always compiled and filtered at runtime.
#if defined(MOSAIC_DEBUG) || !defined(NDEBUG)
#define MOSAIC_LOG_TRACE(cat, msg, ...)                                                            \
  MOSAIC_LOG((cat), ::mosaic::logging::Priority::Trace, msg __VA_OPT__(, ) __VA_ARGS__)
#define MOSAIC_LOG_DEBUG(cat, msg, ...)                                                            \
  MOSAIC_LOG((cat), ::mosaic::logging::Priority::Debug, msg __VA_OPT__(, ) __VA_ARGS__)
#else
#define MOSAIC_LOG_TRACE(cat, msg, ...) ((void)0)
#define MOSAIC_LOG_DEBUG(cat, msg, ...) ((void)0)
#endif

#define MOSAIC_LOG_INFO(cat, msg, ...)                                                             \
  MOSAIC_LOG((cat), ::mosaic::logging::Priority::Info, msg __VA_OPT__(, ) __VA_ARGS__)
#define MOSAIC_LOG_WARN(cat, msg, ...)                                                             \
  MOSAIC_LOG((cat), ::mosaic::logging::Priority::Warning, msg __VA_OPT__(, ) __VA_ARGS__)
#define MOSAIC_LOG_ERROR(cat, msg, ...)                                                            \
  MOSAIC_LOG((cat), ::mosaic::logging::Priority::Error, msg __VA_OPT__(, ) __VA_ARGS__)

/// Unrecoverable: logs, flushes, writes a crash dump and aborts. Never returns.
#define MOSAIC_LOG_FATAL(cat, msg, ...)                                                            \
  do {                                                                                             \
    ::mosaic::logging::detail::LogFormatted(                                                       \
        (cat), ::mosaic::logging::Priority::Fatal,                                                 \
        ::mosaic::logging::detail::ToLoc(std::source_location::current()),                         \
        msg __VA_OPT__(, ) __VA_ARGS__);                                                           \
    ::mosaic::logging::detail::FatalTerminate();                                                   \
  } while (0)

} // namespace mosaic::logging

/// The names without the prefix, for one more release. Define MOSAIC_NO_UNPREFIXED_MACROS to leave
/// them out, for example when another library has macros of the same name.
#ifndef MOSAIC_NO_UNPREFIXED_MACROS
#define LOG_TEXT MOSAIC_LOG_TEXT
#define LOG_ONCE MOSAIC_LOG_ONCE
#define LOG_EVERY_SEC MOSAIC_LOG_EVERY_SEC
#define LOG_TRACE MOSAIC_LOG_TRACE
#define LOG_DEBUG MOSAIC_LOG_DEBUG
#define LOG_INFO MOSAIC_LOG_INFO
#define LOG_WARN MOSAIC_LOG_WARN
#define LOG_ERROR MOSAIC_LOG_ERROR
#define LOG_FATAL MOSAIC_LOG_FATAL
#ifdef __clang__
#pragma clang deprecated(LOG_TEXT, "use MOSAIC_LOG_TEXT")
#pragma clang deprecated(LOG_ONCE, "use MOSAIC_LOG_ONCE")
#pragma clang deprecated(LOG_EVERY_SEC, "use MOSAIC_LOG_EVERY_SEC")
#pragma clang deprecated(LOG_TRACE, "use MOSAIC_LOG_TRACE")
#pragma clang deprecated(LOG_DEBUG, "use MOSAIC_LOG_DEBUG")
#pragma clang deprecated(LOG_INFO, "use MOSAIC_LOG_INFO")
#pragma clang deprecated(LOG_WARN, "use MOSAIC_LOG_WARN")
#pragma clang deprecated(LOG_ERROR, "use MOSAIC_LOG_ERROR")
#pragma clang deprecated(LOG_FATAL, "use MOSAIC_LOG_FATAL")
#endif
#endif
