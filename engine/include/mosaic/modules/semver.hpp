#pragma once

#include <compare>
#include <limits>
#include <string>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/version.hpp>

namespace mosaic {

/// MAJOR.MINOR.PATCH version, ordered by those fields.
struct SemVer {
  u16 major = 0;
  u16 minor = 0;
  u16 patch = 0;

  [[nodiscard]] constexpr auto operator<=>(const SemVer &) const noexcept = default;
};

/// Host API version that modules and packs are checked against: these headers' engine version.
inline constexpr SemVer kHostApiVersion{MOSAIC_VERSION_MAJOR, MOSAIC_VERSION_MINOR,
                                        MOSAIC_VERSION_PATCH};

namespace detail {

[[nodiscard]] inline Result<u16> ParseSemVerComponent(std::string_view part,
                                                      std::string_view label) {
  if (part.empty()) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "SemVer " + std::string(label) + " component is empty"});
  }
  if (part.size() > 1 && part[0] == '0') {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "SemVer " + std::string(label) +
                                               " component must not have leading zeros: '" +
                                               std::string(part) + "'"});
  }

  constexpr u32 kMaxU16 = std::numeric_limits<u16>::max();
  u32 value = 0;
  for (char c : part) {
    if (c < '0' || c > '9') {
      return std::unexpected(
          Error{ErrorCategory::ParseFailure, "SemVer " + std::string(label) +
                                                 " component contains non-digit character: '" +
                                                 std::string(part) + "'"});
    }
    const u32 digit = static_cast<u32>(c - '0');
    if (value > (kMaxU16 - digit) / 10u) {
      return std::unexpected(Error{ErrorCategory::ParseFailure, "SemVer " + std::string(label) +
                                                                    " component overflows u16: '" +
                                                                    std::string(part) + "'"});
    }
    value = value * 10u + digit;
  }

  return static_cast<u16>(value);
}

} /* namespace detail */

/// Parses strict MAJOR.MINOR.PATCH (no whitespace, prefixes, leading zeros or metadata). Fails with
/// ParseFailure, also when a component exceeds 65535.
[[nodiscard]] inline Result<SemVer> ParseSemVer(std::string_view text) {
  if (text.empty()) {
    return std::unexpected(Error{ErrorCategory::ParseFailure, "SemVer string is empty"});
  }

  const std::size_t dot1 = text.find('.');
  if (dot1 == std::string_view::npos) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure,
              "SemVer must have MAJOR.MINOR.PATCH format: '" + std::string(text) + "'"});
  }

  const std::size_t dot2 = text.find('.', dot1 + 1);
  if (dot2 == std::string_view::npos) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure,
              "SemVer must have MAJOR.MINOR.PATCH format: '" + std::string(text) + "'"});
  }

  if (text.find('.', dot2 + 1) != std::string_view::npos) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure,
              "SemVer contains too many '.' separators: '" + std::string(text) + "'"});
  }

  const auto major = detail::ParseSemVerComponent(text.substr(0, dot1), "major");
  if (!major)
    return std::unexpected(major.error());

  const auto minor = detail::ParseSemVerComponent(text.substr(dot1 + 1, dot2 - dot1 - 1), "minor");
  if (!minor)
    return std::unexpected(minor.error());

  const auto patch = detail::ParseSemVerComponent(text.substr(dot2 + 1), "patch");
  if (!patch)
    return std::unexpected(patch.error());

  return SemVer{*major, *minor, *patch};
}

[[nodiscard]] inline std::string ToString(SemVer v) {
  return std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
}

/// Half-open version interval [min, max_exclusive). The default accepts every version below
/// 65535.65535.65535.
struct SemVerRange {
  SemVer min{};
  SemVer max_exclusive{65535, 65535, 65535};

  [[nodiscard]] constexpr bool Contains(SemVer v) const noexcept {
    return v >= min && v < max_exclusive;
  }

  [[nodiscard]] constexpr bool operator==(const SemVerRange &) const noexcept = default;
};

[[nodiscard]] inline std::string ToString(SemVerRange r) {
  return "[" + ToString(r.min) + ", " + ToString(r.max_exclusive) + ")";
}

/// Host API versions compatible with `host`: its minor release line while the major version is 0,
/// its major release line from 1.0.0 on.
[[nodiscard]] constexpr SemVerRange HostApiRange(SemVer host = kHostApiVersion) noexcept {
  const bool unstable = host.major == 0;
  SemVerRange range{.min = {host.major, unstable ? host.minor : u16{0}, 0}};
  const u16 line = unstable ? host.minor : host.major;
  if (line < std::numeric_limits<u16>::max()) {
    const u16 next = static_cast<u16>(line + 1);
    range.max_exclusive = unstable ? SemVer{0, next, 0} : SemVer{next, 0, 0};
  }
  return range;
}

} /* namespace mosaic */
