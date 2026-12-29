#pragma once

#include <string>
#include <string_view>

namespace mosaic::editor {

/// A file name for something the user named: lower-case letters, digits and single dashes, such as
/// "my-theme" for "My Theme!". `fallback` when nothing of the name is left.
[[nodiscard]] inline std::string FileIdOf(std::string_view name, std::string_view fallback) {
  std::string id;
  for (const char c : name) {
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
      id += c;
    else if (c >= 'A' && c <= 'Z')
      id += static_cast<char>(c + 32);
    else if (!id.empty() && id.back() != '-')
      id += '-';
  }
  while (id.ends_with('-'))
    id.pop_back();
  return id.empty() ? std::string(fallback) : id;
}

} // namespace mosaic::editor
