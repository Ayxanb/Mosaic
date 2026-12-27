#pragma once

#include <memory>
#include <string>
#include <vector>

#include <mosaic/base/defines.hpp>

namespace mosaic::editor {

/// The files of the open project as last read in the background, for whoever lists or searches them
/// without walking the disk. Main thread only.
struct AssetList {
  /// Sorted virtual paths, as ProjectManager::Files gives them; null while nothing keeps the list.
  std::shared_ptr<const std::vector<std::string>> paths{};
  /// Virtual paths that changed on disk, as of the last change; `change_count` tells a new batch.
  std::vector<std::string> changed{};
  u64 change_count = 0u;
};

} // namespace mosaic::editor
