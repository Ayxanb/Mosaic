#pragma once

#include <span>

#include <mosaic/modules/module.hpp>

namespace mosaic::editor {

/// Runs the editor until its window closes and returns the process exit code. `modules` are
/// activated once the window, the device, the UI and the theme exist, and deactivated before any of
/// them goes away.
///
/// Options besides those of mosaic::RuntimeHost: --project <dir>, --theme <id>, --ui-scale
/// <factor>,
/// --no-vsync, --gpu-validation, --screenshot <path> and --screenshot-frame <n>.
[[nodiscard]] int RunEditor(int argc, const char *const *argv, std::span<const ModuleDesc> modules);

} // namespace mosaic::editor
