#pragma once

#include <mosaic/modules/module.hpp>

namespace mosaic::editor {

/// The profiler: records the times of every frame and shows them in the panel "profiler". Commands:
/// profiler.pause, profiler.capture. Needs editor.core and, on the App, UiRegistry, ThemeService,
/// EditorFonts and GraphicsServices.
[[nodiscard]] ModuleDesc EditorProfilerModule();

} // namespace mosaic::editor
