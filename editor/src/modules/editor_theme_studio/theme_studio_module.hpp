#pragma once

#include <mosaic/modules/module.hpp>

namespace mosaic::editor {

/// Module "editor.theme_studio": the window to choose and change themes, and the command
/// theme.studio that opens it. Needs "editor.core" and the host's services on the App.
[[nodiscard]] ModuleDesc EditorThemeStudioModule();

} // namespace mosaic::editor
