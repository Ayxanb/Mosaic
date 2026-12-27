#pragma once

#include <memory>
#include <string>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/inplace_function.hpp>
#include <mosaic/base/path_arg.hpp>

namespace mosaic::platform {

using FileChangedFn = InplaceFunction<void(std::vector<std::string> changed_names)>;

/// Watches a directory on a background thread and calls the callback there with changed file names:
/// basenames for a flat watch, root-relative paths with native separators when recursive. A name of
/// "*" means notifications overflowed, so rescan everything. Do not destroy the watcher from its
/// callback.
struct MOSAIC_PLATFORM_API FileWatcher {
  /// Returns nullptr on failure.
  static std::unique_ptr<FileWatcher> Create(PathArg dir, FileChangedFn callback,
                                             bool recursive = false);

  /// Stops the thread and releases OS resources; no callback runs after it returns, except when
  /// called from the callback itself. Also done by the destructor.
  virtual void Stop() = 0;

  virtual ~FileWatcher() = default;
};

} // namespace mosaic::platform
