#pragma once

#include <mosaic/base/export.hpp>
#include <mosaic/modules/module.hpp>

namespace mosaic::ui {

/// Module "mosaic.ui": adds a AppView resource, and registers the widget components when the App
/// has a serialize::TypeRegistry. Whoever shows the world calls StepAppView.
[[nodiscard]] MOSAIC_UI_API mosaic::ModuleDesc MakeUiModuleDesc();

} // namespace mosaic::ui
