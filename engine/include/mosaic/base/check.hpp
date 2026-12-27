#pragma once

#include <cassert>

#include <mosaic/base/export.hpp>

#if defined(MOSAIC_DEBUG) || !defined(NDEBUG)
/// Development-only assert; compiled out, condition included, when neither MOSAIC_DEBUG nor a
/// non-NDEBUG build is in effect. `msg` must be a string literal.
#define MOSAIC_ASSERT(condition, msg) assert((condition) && (msg))
#else
#define MOSAIC_ASSERT(condition, msg) ((void)0)
#endif

namespace mosaic::detail {
[[noreturn]] MOSAIC_BASE_API void CheckFailed(const char *expr, const char *msg, const char *file,
                                              int line) noexcept;

/// Reports a failed MOSAIC_VERIFY as a Core ERROR log line with file:line (which also lands in the
/// crash breadcrumb ring) and returns, unlike CheckFailed. Always returns false.
MOSAIC_BASE_API bool VerifyFailed(const char *expr, const char *msg, const char *file,
                                  int line) noexcept;
} // namespace mosaic::detail

/// Always-on invariant (active in debug AND release): on failure it logs a Core FATAL line, writes
/// a crash dump when the crash reporter is installed and aborts instead of invoking UB. Use for
/// shipping-critical bounds/non-null/capacity checks; prefer MOSAIC_ASSERT for dev-only hot-path
/// checks.
#define MOSAIC_CHECK(condition, msg)                                                               \
  (static_cast<bool>(condition)                                                                    \
       ? void(0)                                                                                   \
       : ::mosaic::detail::CheckFailed(#condition, msg, __FILE__, __LINE__))

/// Always-on RECOVERABLE invariant: on failure it logs an ERROR (surfaced in the next
/// crash-reporter minidump's recent log lines) but does not abort -- the expression evaluates to
/// false so the caller can take a safe fallback path. Use at module boundaries (asset load, world
/// deserialize, device creation) where a failure means "our own invariant broke" rather than an
/// expected runtime outcome (missing user file, bad user input) -- those stay `Result<T>`, logged
/// by whoever handles the error. Prefer MOSAIC_CHECK when the process truly cannot continue past
/// the failure.
#define MOSAIC_VERIFY(condition, msg)                                                              \
  (static_cast<bool>(condition)                                                                    \
       ? true                                                                                      \
       : ::mosaic::detail::VerifyFailed(#condition, msg, __FILE__, __LINE__))
