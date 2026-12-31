#pragma once

#include <mosaic/modules/module.hpp>

namespace mosaic::editor {

/// The module "editor.rendering": the Renderer and Environment panels and the ViewSettings that the
/// viewport draws with, kept per project.
[[nodiscard]] ModuleDesc EditorRenderingModule();

} // namespace mosaic::editor
