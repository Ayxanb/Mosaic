#pragma once

// Crash reporter: installs an unhandled-exception filter, a std::terminate
// handler, and a SIGABRT hook that write a minidump to
// platform::fs::UserDataDir(<AppName>)/crashes/ before the process terminates.
// Dumps embed the most recent log lines (logging::ReadCrashBreadcrumbs). While
// installed it also serves as the MOSAIC_LOG_FATAL hook (logging::SetFatalHook), so
// MOSAIC_CHECK failures and MOSAIC_LOG_FATAL leave a dump.
//
// Must be called early in main/WinMain, before any other engine initialization.
// CrashDumpDir() returns the directory for the current run so other subsystems
// can write supplementary crash artifacts (e.g. a screenshot, last-frame GPU
// state).

#include <mosaic/base/defines.hpp>

#include <string>

namespace mosaic::crash {

/// Installs the handlers, naming the dump folder after `app_name` ("Mosaic" if empty). Thread-safe;
/// later calls are ignored until Uninstall. Existing sanitizer handlers are preserved.
MOSAIC_CORE_API void Install(const char *app_name);

/// Returns true if crash handlers are currently installed.
[[nodiscard]] MOSAIC_CORE_API bool IsInstalled() noexcept;

/// Uninstall crash handlers, restore prior OS/terminate handlers, and cleanly stop the Windows dump
/// worker thread. Idempotent and thread-safe.
MOSAIC_CORE_API void Uninstall() noexcept;

/// Install a per-thread alternate signal stack on POSIX so stack-overflow signals on worker threads
/// can run the crash handler safely. Idempotent per thread; no-op on Windows.
MOSAIC_CORE_API void InstallThreadStack() noexcept;

/// Dump directory chosen by Install; empty before it, or if it could not be created.
MOSAIC_CORE_API const std::string &CrashDumpDir();

/// Writes a minidump now, for failures that bypass the exception handlers. Windows only: returns
/// the path, or empty on failure and on other platforms.
MOSAIC_CORE_API std::string WriteMiniDump(const char *cause);

/// Human-readable "<type>: <what()>" for the exception active in the current catch or terminate
/// context, "<no active exception>" otherwise. Public so tests can pin the format the terminate
/// handler logs and embeds in dumps.
MOSAIC_CORE_API std::string DescribeCurrentException();

} // namespace mosaic::crash
