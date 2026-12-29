#include "modules/editor_core/disk_version.hpp"

#include <string>

#include <mosaic/base/hash.hpp>
#include <mosaic/platform/filesystem.hpp>

namespace mosaic::editor {

u64 HashFile(PathArg path) {
  std::string text;
  return platform::fs::ReadTextFile(path, &text) ? base::Fnv1a64(text) : 0u;
}

VoidResult CheckUnchanged(PathArg path, u64 &known) {
  const u64 now = HashFile(path);
  if (now == 0u || now == known) {
    return {};
  }
  known = now;
  return std::unexpected(Error{ErrorCategory::InvalidArgument,
                               "another program has changed the file since it was opened. Save "
                               "again to replace it, or open it again to take that version"});
}

} // namespace mosaic::editor
