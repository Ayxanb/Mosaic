#pragma once

#include <expected>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>

#include <mosaic/base/defines.hpp>

namespace mosaic {

/// Coarse failure class of an Error, for callers that branch on it.
enum class ErrorCategory : u8 {
  Unknown,
  FileNotFound,
  IoFailure,
  ParseFailure,
  InvalidArgument,
  DeviceFailure,
  DeviceLost,
  UnsupportedFormat,
  OutOfMemory,
};

/// Recoverable failure carried by Result. `location` records where the Error was constructed.
struct Error {
  ErrorCategory category = ErrorCategory::Unknown;
  std::string message;
  std::source_location location = std::source_location::current();

  Error() = default;
  Error(ErrorCategory c, std::string msg,
        std::source_location loc = std::source_location::current())
      : category(c), message(std::move(msg)), location(loc) {}

  /// Prefixes the message with "ctx: ", keeping category and location.
  [[nodiscard]] Error WithContext(std::string_view ctx) && {
    if (ctx.empty()) {
      return std::move(*this);
    }
    if (message.empty()) {
      message.assign(ctx);
      return std::move(*this);
    }
    std::string chained;
    chained.reserve(ctx.size() + 2u + message.size());
    chained.append(ctx);
    chained.append(": ");
    chained.append(message);
    message = std::move(chained);
    return std::move(*this);
  }

  [[nodiscard]] Error WithContext(std::string_view ctx) const & {
    Error copy = *this;
    return std::move(copy).WithContext(ctx);
  }
};

/// Return type of fallible operations; the engine does not report recoverable errors by throwing.
template <typename T> using Result = std::expected<T, Error>;

using VoidResult = std::expected<void, Error>;

} // namespace mosaic

#define MOSAIC_DETAIL_CONCAT_IMPL(a, b) a##b
#define MOSAIC_DETAIL_CONCAT(a, b) MOSAIC_DETAIL_CONCAT_IMPL(a, b)

/// Returns the error of a Result or VoidResult expression from the enclosing function, moving it.
#define MOSAIC_TRY(expr)                                                                           \
  do {                                                                                             \
    auto &&mosaic_try_result_ = (expr);                                                            \
    if (!mosaic_try_result_) {                                                                     \
      return std::unexpected(std::move(mosaic_try_result_).error());                               \
    }                                                                                              \
  } while (false)

/// `lhs = *expr`, or return its error. Expands to several statements, so it cannot be the body of
/// an unbraced if.
#define MOSAIC_TRY_ASSIGN(lhs, expr)                                                               \
  auto &&MOSAIC_DETAIL_CONCAT(mosaic_try_res_, __LINE__) = (expr);                                 \
  if (!MOSAIC_DETAIL_CONCAT(mosaic_try_res_, __LINE__)) {                                          \
    return std::unexpected(std::move(MOSAIC_DETAIL_CONCAT(mosaic_try_res_, __LINE__)).error());    \
  }                                                                                                \
  lhs = std::move(*MOSAIC_DETAIL_CONCAT(mosaic_try_res_, __LINE__))
