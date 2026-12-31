#pragma once

#include <mosaic/modules/module.hpp>

namespace mosaic::editor {

/// The panels "statistics" and "memory". Needs editor.core and, on the App, UiRegistry and
/// ThemeService. They read the SceneReport that editor.viewport provides.
[[nodiscard]] ModuleDesc EditorStatisticsModule();

} // namespace mosaic::editor
