#pragma once

#include <map>
#include <string>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_shell/panel_layout.hpp"
#include "modules/editor_shell/status_metrics.hpp"
#include "modules/editor_shell/workspace.hpp"

namespace mosaic::editor {

/// How a workspace was left.
struct WorkspaceState {
  SidebarMode sidebar = SidebarMode::Expanded;
  /// ImGui's ini text; empty for a workspace whose layout was never drawn.
  std::string layout{};
  /// What the layout was made from. A layout with another key is outdated.
  std::string layout_key{};
  PanelLayout panels{};
  /// Sizes of the sidebar and of the other two drawers at a UI scale of 1; 0 is the default.
  f32 compact_left_px = 0.0f;
  f32 compact_right_px = 0.0f;
  f32 compact_bottom_px = 0.0f;
  f32 sidebar_lower_px = 0.0f; ///< Height of the lower one of two panels in the sidebar.
  bool operator==(const WorkspaceState &) const = default;
};

struct UserState {
  std::string active{};
  bool status_bar = true;
  StatusItems status_items{};
  bool reduce_motion = false; ///< Nothing in the interface moves by itself.
  std::map<std::string, WorkspaceState, std::less<>> workspaces{};
  bool operator==(const UserState &) const = default;
};

/// Reads the state file. A missing file is an empty state. Fails on a file that cannot be read, is
/// not JSON or has another schema_version. A workspace with a value of the wrong type is left out,
/// so that it costs only its own layout.
[[nodiscard]] Result<UserState> LoadUserState(std::string_view file);
/// Replaces the file atomically, creating its directory.
[[nodiscard]] VoidResult SaveUserState(std::string_view file, const UserState &state);

} // namespace mosaic::editor
