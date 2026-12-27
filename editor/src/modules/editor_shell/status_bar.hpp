#pragma once

#include <string_view>

#include <mosaic/base/defines.hpp>

#include "modules/editor_shell/shell_widgets.hpp"

namespace mosaic::editor {

class LogStore;
class SceneDocument;
class SelectionService;
struct GraphicsServices;

/// Height at a UI scale of 1.
inline constexpr f32 kStatusBarHeight = 24.0f;

struct StatusBarActions {
  bool toggle_console = false;
};

/// Draws the bottom status bar across the full window width.
[[nodiscard]] StatusBarActions DrawStatusBar(const ShellContext &context,
                                             const SceneDocument &scene,
                                             const SelectionService &selection,
                                             std::string_view workspace_name, const LogStore *logs,
                                             const GraphicsServices *graphics);

} // namespace mosaic::editor
