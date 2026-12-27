#pragma once

#include <mosaic/modules/module.hpp>

namespace mosaic::editor {

/// Runtime log viewer panel displaying captured engine and editor log lines.
[[nodiscard]] ModuleDesc EditorConsoleModule();

} // namespace mosaic::editor
