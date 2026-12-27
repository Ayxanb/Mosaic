#pragma once

/* Internal shared virtual-path validator and normalizer for the assets module.
 * Enforces uniform security invariants across AssetManager, ZipPack, and
 * PackManifest without exposing internal helpers in public headers. */

#include <cctype>
#include <cstddef>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic::detail {

/* Default maximum virtual path length (matches the 65535-byte PKZIP filename
 * field cap and prevents unbounded path allocations from untrusted packs). */
inline constexpr std::size_t kDefaultMaxVirtualPathLength = std::numeric_limits<u16>::max();

struct VirtualPathOptions {
  bool allow_empty = false;
  bool allow_trailing_slash = false;
  /* When true and allow_trailing_slash is true, only a single trailing '/' is
   * stripped (so consecutive trailing slashes are rejected as an empty segment, as required for ZIP
   * directory entries). When false, all trailing '/' characters are stripped. */
  bool single_trailing_slash_only = false;
  std::size_t max_length = kDefaultMaxVirtualPathLength;
  ErrorCategory error_category = ErrorCategory::InvalidArgument;
  std::string_view label = "virtual path";
};

/* Validates and normalizes an untrusted virtual path or ZIP entry path.
 * Security checks enforced unconditionally:
 *   1. Length cap (options.max_length, default 65535 bytes)
 *   2. NUL byte rejection
 *   3. ASCII control character rejection (< 0x20 or 0x7F)
 *   4. Leading '/' or '\\' rejection (no absolute paths)
 *   5. Backslash '\\' rejection anywhere in path
 *   6. Windows drive-letter prefix rejection (e.g. "C:")
 *   7. Trailing-slash policy (reject or strip per options)
 *   8. Segment-by-segment rejection of empty segments (consecutive slashes), ".", and ".." */
[[nodiscard]] inline Result<std::string>
NormalizeVirtualPath(std::string_view raw, const VirtualPathOptions &options = {}) {
  const std::string label_str(options.label);

  if (raw.empty()) {
    if (options.allow_empty) {
      return std::string{};
    }
    return std::unexpected(
        Error{options.error_category, "Security violation: " + label_str + " must not be empty"});
  }

  if (raw.size() > options.max_length) {
    return std::unexpected(Error{
        options.error_category, "Security violation: " + label_str + " exceeds maximum length of " +
                                    std::to_string(options.max_length) + " bytes"});
  }

  if (raw.find('\0') != std::string_view::npos) {
    return std::unexpected(
        Error{options.error_category, "Security violation: " + label_str + " contains NUL byte"});
  }

  for (const char ch : raw) {
    const unsigned char uch = static_cast<unsigned char>(ch);
    if (uch < 0x20u || uch == 0x7Fu) {
      return std::unexpected(Error{options.error_category, "Security violation: " + label_str +
                                                               " contains control character"});
    }
  }

  if (raw.front() == '/' || raw.front() == '\\') {
    return std::unexpected(Error{options.error_category, "Security violation: " + label_str +
                                                             " must not start with slash: '" +
                                                             std::string(raw) + "'"});
  }

  if (raw.find('\\') != std::string_view::npos) {
    return std::unexpected(Error{options.error_category, "Security violation: " + label_str +
                                                             " must not contain backslash: '" +
                                                             std::string(raw) + "'"});
  }

  if (raw.find(':') != std::string_view::npos) {
    return std::unexpected(Error{options.error_category, "Security violation: " + label_str +
                                                             " must not contain ':': '" +
                                                             std::string(raw) + "'"});
  }

  std::string_view view = raw;
  if (options.allow_trailing_slash) {
    if (options.single_trailing_slash_only) {
      if (!view.empty() && view.back() == '/') {
        view.remove_suffix(1);
      }
    } else {
      while (!view.empty() && view.back() == '/') {
        view.remove_suffix(1);
      }
    }
    if (view.empty()) {
      if (options.allow_empty) {
        return std::string{};
      }
      return std::unexpected(Error{options.error_category,
                                   "Security violation: " + label_str + " must not be root '/'"});
    }
  } else if (view.back() == '/') {
    return std::unexpected(Error{options.error_category, "Security violation: " + label_str +
                                                             " must not end with '/': '" +
                                                             std::string(raw) + "'"});
  }

  std::string normalized;
  normalized.reserve(view.size());

  std::size_t start = 0;
  while (start <= view.size()) {
    const std::size_t slash = view.find('/', start);
    const std::size_t end = (slash == std::string_view::npos) ? view.size() : slash;
    const std::string_view seg = view.substr(start, end - start);

    if (seg.empty()) {
      return std::unexpected(Error{options.error_category, "Security violation: " + label_str +
                                                               " contains empty segment: '" +
                                                               std::string(raw) + "'"});
    }
    if (seg == "..") {
      return std::unexpected(Error{options.error_category, "Security violation: " + label_str +
                                                               " path traversal '..' rejected: '" +
                                                               std::string(raw) + "'"});
    }
    if (seg == ".") {
      return std::unexpected(
          Error{options.error_category, "Security violation: " + label_str +
                                            " contains unnormalized '.' segment: '" +
                                            std::string(raw) + "'"});
    }

    if (!normalized.empty()) {
      normalized.push_back('/');
    }
    normalized.append(seg);

    if (slash == std::string_view::npos) {
      break;
    }
    start = slash + 1;
  }

  return normalized;
}

[[nodiscard]] inline VoidResult ValidateVirtualPath(std::string_view raw,
                                                    const VirtualPathOptions &options = {}) {
  auto result = NormalizeVirtualPath(raw, options);
  if (!result) {
    return std::unexpected(std::move(result.error()));
  }
  return {};
}

} /* namespace mosaic::detail */
