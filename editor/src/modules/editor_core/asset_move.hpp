#pragma once

#include <string>
#include <string_view>

namespace mosaic::editor {

/// A file or directory of the project that got another name.
struct AssetMove {
  std::string from{}; ///< Virtual paths.
  std::string to{};
  std::string from_disk{}; ///< The same as UTF-8 paths on disk.
  std::string to_disk{};
};

/// Where `path` is after `from` became `to`: `path` itself when it is neither `from` nor in it.
/// All three use '/'.
[[nodiscard]] inline std::string MovedPath(std::string_view path, std::string_view from,
                                           std::string_view to) {
  const bool moved = path.starts_with(from) &&
                     (path.size() == from.size() || path.substr(from.size()).starts_with('/'));
  return moved ? std::string(to) + std::string(path.substr(from.size())) : std::string(path);
}

} // namespace mosaic::editor
