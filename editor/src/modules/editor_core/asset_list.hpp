#pragma once

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic {
class App;
}
namespace mosaic::editor {

/// The files of the open project as last read in the background, for whoever lists or searches them
/// without walking the disk. Main thread only.
struct AssetList {
  /// Sorted virtual paths, as ProjectManager::Files gives them; null while nothing keeps the list.
  std::shared_ptr<const std::vector<std::string>> paths{};
  /// Virtual paths that changed on disk, as of the last change; `change_count` tells a new batch.
  std::vector<std::string> changed{};
  u64 change_count = 0u;

  /// Whether the last change was of this file, or of all of them.
  [[nodiscard]] bool HasChanged(std::string_view path) const {
    return std::ranges::any_of(
        changed, [&](const std::string &file) { return file == path || file == "*"; });
  }
};

/// The files of the open project, from the AssetList or, without one, from disk. Not null.
[[nodiscard]] Result<std::shared_ptr<const std::vector<std::string>>> ProjectFiles(const App &app);
} // namespace mosaic::editor
