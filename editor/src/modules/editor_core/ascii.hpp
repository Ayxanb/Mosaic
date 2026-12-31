#pragma once

#include <algorithm>
#include <string_view>

namespace mosaic::editor {

/// Compares ASCII letters without case.
[[nodiscard]] constexpr bool EqualsIgnoringCase(std::string_view a, std::string_view b) noexcept {
  const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
  return std::ranges::equal(a, b, {}, lower, lower);
}

[[nodiscard]] constexpr bool EndsWithIgnoringCase(std::string_view text,
                                                  std::string_view suffix) noexcept {
  return text.size() >= suffix.size() &&
         EqualsIgnoringCase(text.substr(text.size() - suffix.size()), suffix);
}

} // namespace mosaic::editor
