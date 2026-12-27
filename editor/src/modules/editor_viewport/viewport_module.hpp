#pragma once

#include <mosaic/modules/module.hpp>

namespace mosaic::editor {

/// Module "editor.viewport". Registers the panel "viewport", the components "light" and "camera",
/// the cvar viewport.icons, the create.* commands and the commands of the view and its gizmo, and
/// provides the Viewport on the App. The host must have put the UI registry, the theme, the content
/// and the graphics services on the App.
[[nodiscard]] ModuleDesc EditorViewportModule();

} // namespace mosaic::editor
