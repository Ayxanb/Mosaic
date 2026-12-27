#pragma once

#include <mosaic/modules/module.hpp>

namespace mosaic::editor {

/// Module "editor.code": Project & Code Settings window (asset directories inside assets/,
/// external code editor executable, C++ source directory, and modular C++ module manager),
/// plus New Module and New C++ File dialogs.
[[nodiscard]] ModuleDesc EditorCodeModule();

} // namespace mosaic::editor
