/* Implementation of the MOSAIC_CHECK / MOSAIC_VERIFY failure paths. Kept in its
   own TU so the always-on checks have no dependency on where they are invoked
   from. */

#include <mosaic/base/defines.hpp>
#include <mosaic/base/logging.hpp>

#include <format>
#include <string_view>

namespace mosaic::detail {

namespace {

logging::LogCategory g_check_log{"Core"};

/* "<kind> failed: <expr>[: <msg>]" into a fixed stack buffer (no heap, so it
   is usable when the failure is an out-of-memory condition). */
std::string_view FormatFailure(char (&buf)[512], const char *kind, const char *expr,
                               const char *msg) noexcept {
  const char *e = expr != nullptr ? expr : "?";
  const bool has_msg = msg != nullptr && msg[0] != '\0';
  const auto res = std::format_to_n(buf, sizeof(buf) - 1u, "{} failed: {}{}{}", kind, e,
                                    has_msg ? ": " : "", has_msg ? msg : "");
  const size_t n = static_cast<size_t>(res.out - buf);
  buf[n] = '\0';
  return {buf, n};
}

} /* namespace */

void CheckFailed(const char *expr, const char *msg, const char *file, int line) noexcept {
  char buf[512];
  logging::detail::LogText(g_check_log, logging::Priority::Fatal,
                           {file, static_cast<u32>(line > 0 ? line : 0)},
                           FormatFailure(buf, "Check", expr, msg));
  /* Flushes, writes a crash dump through the installed fatal hook, breaks
     into an attached debugger in debug builds, then aborts. */
  logging::detail::FatalTerminate();
}

bool VerifyFailed(const char *expr, const char *msg, const char *file, int line) noexcept {
  char buf[512];
  logging::detail::LogText(g_check_log, logging::Priority::Error,
                           {file, static_cast<u32>(line > 0 ? line : 0)},
                           FormatFailure(buf, "Verify", expr, msg));
  return false;
}

} /* namespace mosaic::detail */
