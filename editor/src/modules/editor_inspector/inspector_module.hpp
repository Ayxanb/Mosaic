#pragma once

#include <mosaic/modules/module.hpp>

namespace mosaic::editor {

/// Module "editor.inspector", after editor.core: the panel "inspector" and the command
/// entity.add_component. UiRegistry must already be on the App, and ThemeService by the first draw.
[[nodiscard]] ModuleDesc EditorInspectorModule();

} // namespace mosaic::editor
