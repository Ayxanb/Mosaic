#pragma once

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>

#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_shell/hit_test.hpp"
#include "modules/editor_shell/shell_widgets.hpp"
#include "modules/editor_shell/workspace.hpp"

namespace mosaic::editor {

/// Heights at a UI scale of 1.
inline constexpr f32 kTitleBarHeight = 34.0f;
inline constexpr f32 kResizeBorder = 6.0f;

struct TitleBarModel {
  std::string_view project{}; ///< Empty without an open project.
  std::string_view scene{};
  bool dirty = false;
  bool maximized = false;
  bool sidebar_expanded = false;
  PlayMode play = PlayMode::Editing;
  std::span<const Workspace> workspaces{};
  std::string_view active_workspace{};
  std::function<bool(std::string_view)> is_panel_visible{};
};

struct TitleBarActions {
  bool toggle_sidebar = false;
  bool open_palette = false;
  bool minimize = false;
  bool toggle_maximize = false;
  bool close = false;
  std::string run_command{};
  std::string toggle_panel{};
};

/// Draws the title bar over the full width, with the menus, the pill that opens the palette and the
/// buttons that play the scene, and appends the rectangles of all of them to `client`.
[[nodiscard]] TitleBarActions DrawTitleBar(const ShellContext &context, const TitleBarModel &model,
                                           std::vector<PixelRect> &client);

} // namespace mosaic::editor
