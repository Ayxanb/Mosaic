#pragma once

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/base/path_arg.hpp>

namespace mosaic::editor {

/// Tells whether a file still holds the same bytes; 0 for one that cannot be read. Equals Fnv1a64
/// of its text.
[[nodiscard]] u64 HashFile(PathArg path);

/// Fails when another program has changed the file since `known` was taken, so that a save does not
/// silently undo its work. `known` is then what the file holds now: the user has been told, and the
/// next call lets them replace it. A file that is gone is no obstacle.
[[nodiscard]] VoidResult CheckUnchanged(PathArg path, u64 &known);

} // namespace mosaic::editor
