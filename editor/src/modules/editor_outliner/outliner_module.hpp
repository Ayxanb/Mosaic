#pragma once

#include <mosaic/modules/module.hpp>

namespace mosaic::editor {

/// Module "editor.outliner", after editor.core: the panel "outliner" and the commands
/// entity.create, entity.create_child and entity.rename. UiRegistry must already be on the App.
[[nodiscard]] ModuleDesc EditorOutlinerModule();

} // namespace mosaic::editor
