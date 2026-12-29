#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>

namespace mosaic::editor {

/// A file or directory of the project that got another name. Paths are UTF-8.
struct AssetRename {
  std::string from{}; ///< Virtual, as are `to` and `rewritten`.
  std::string to{};
  std::string from_disk{};
  std::string to_disk{};
  /// Files whose references were changed, under the names they have now.
  std::vector<std::string> rewritten{};
  /// What may still use the old name, as sentences for the user.
  std::vector<std::string> warnings{};

  /// Where a virtual path is now: another one only for `from` and what is inside of it.
  [[nodiscard]] std::string NewPath(std::string_view path) const {
    if (path == from) {
      return to;
    }
    if (path.size() > from.size() && path.starts_with(from) && path[from.size()] == '/') {
      return to + std::string(path.substr(from.size()));
    }
    return std::string(path);
  }
};

} // namespace mosaic::editor
