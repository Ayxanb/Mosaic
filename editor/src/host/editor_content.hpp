#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic::editor {

/// UTF-8 path of a file or directory next to the executable.
[[nodiscard]] std::string PathNextToExecutable(std::string_view relative);

/// Mounts the engine pack, mosaic.editor.base and every directory or .zip in `mod_directory` that
/// fits with them, replacing what `assets` had mounted. A mod that does not load is skipped and
/// described in the returned list; a missing directory holds no mods. Fails when the editor's own
/// packs do not mount, and then leaves `assets` empty.
[[nodiscard]] Result<std::vector<std::string>> MountEditorContent(Assets &assets,
                                                                  std::string_view mod_directory);

} // namespace mosaic::editor
