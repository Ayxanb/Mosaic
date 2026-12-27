#pragma once

#include <mosaic/modules/module.hpp>

namespace mosaic::editor {

/// Module "editor.core". Provides serialize::TypeRegistry, EntityDirectory, SelectionService,
/// UndoStack, CommandRegistry, SceneDocument, AssetList, AssetPreview, UnsavedChanges and
/// FileActions on the App, the commands of editing (edit.*), scene files (scene.*) and projects
/// (project.*), and the document's ecs::EcsRuntime, so that modules activated later register their
/// systems in it. ProjectManager must already be on the App; without FileDialogs the commands that
/// ask for a file are disabled.
[[nodiscard]] ModuleDesc EditorCoreModule();

} // namespace mosaic::editor
