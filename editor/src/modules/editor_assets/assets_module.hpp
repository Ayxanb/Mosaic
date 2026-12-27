#pragma once

#include <mosaic/modules/module.hpp>

namespace mosaic::editor {

/// Module "editor.assets": the panel "assets" with the files of the project, the card that follows
/// AssetPreview, the compilation of the project's shaders when they change, and the commands
/// asset.refresh and asset.preview. Needs editor.core and the services of the editor host.
[[nodiscard]] ModuleDesc EditorAssetsModule();

} // namespace mosaic::editor
